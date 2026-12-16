// `tandem fmt`: a canonical source printer.
//
// The printer works from the token stream, not from the syntax tree. Tokens
// come out in source order with canonical spacing and indentation, so nothing
// the parser lowers away (object spread, `for...in`, destructuring) can be
// lost, and every literal -- string, regular expression, template -- is copied
// from the source bytes rather than from its decoded value.
//
// Comments are lexed alongside the code and printed back between the same two
// tokens they sat between. Blank lines survive, at most one at a time. Because
// a semicolon is mandatory in this language, a line break never changes what a
// program means, so the layout is free to move.
//
// Formatting is a fixed point: the output of one run is already canonical, so
// a second run changes nothing. `tandem fmt --check` relies on that.

#include "ast.h"
#include <dirent.h>

// A frame per open bracket. Its kind decides how a closing bracket is laid
// out: a block ends a line, an object literal stays inline.
enum { FR_BLOCK, FR_SWITCH, FR_OBJECT, FR_PAREN, FR_CONTROL, FR_ARRAY };

typedef struct {
    int kind;
    int indent;    // the indentation in force before the frame opened
    int ternary;   // `?`s waiting for their `:` in this frame
    bool empty;    // nothing between the brackets
    bool do_body;  // the block of a `do`, whose `while` stays on the line
    bool broken;   // a literal that did not fit the line budget: one per line
} Frame;

VEC_DECL(FrameVec, Frame);

enum { BR_NONE = 0, BR_SPACE = 1, BR_NEWLINE = 2 };

typedef struct {
    const char *src;
    Buf *out;
    FrameVec frames;
    int indent;
    int pending;    // the break owed before the next token
    int prev_line;  // the source line the last emitted token ended on
    int type_angle; // depth inside `<...>` of a generic type argument list
    bool at_line_start;
    bool expect_expr;  // the next token would begin an operand
    bool prev_unary;   // the last token was a prefix operator, so an operand hugs it
    bool type_close;   // the last token closed a type argument list
    bool in_case;      // between `case`/`default` and its `:`
    int case_body;     // indentation of the statements under the current case
    bool switch_brace; // the next `{` opens a switch body
    bool do_brace;     // the next `{` opens a `do` body
    bool measuring;    // printing a literal to measure it; never break one
} Fmt;

// ---- small token helpers -------------------------------------------------

static bool is_punc(const Token *t, const char *s) {
    return t && t->type == TOK_PUNC && strcmp(t->text, s) == 0;
}

static bool is_op(const Token *t, const char *s) {
    return t && t->type == TOK_OP && strcmp(t->text, s) == 0;
}

static bool is_kw(const Token *t, const char *s) {
    return t && t->type == TOK_KW && strcmp(t->text, s) == 0;
}

static bool kw_in(const Token *t, const char *const *set) {
    if (!t || t->type != TOK_KW) return false;
    for (int i = 0; set[i]; i++)
        if (strcmp(t->text, set[i]) == 0) return true;
    return false;
}

static const Token *next_code(const TokenVec *toks, int i) {
    for (int j = i + 1; j < toks->len; j++)
        if (toks->data[j].type != TOK_COMMENT) return &toks->data[j];
    return NULL;
}

static const Token *code_prev(const TokenVec *toks, int i) {
    for (int j = i - 1; j >= 0; j--)
        if (toks->data[j].type != TOK_COMMENT) return &toks->data[j];
    return NULL;
}

// `)` closes a condition or a header, after which a statement follows.
static bool is_control_kw(const Token *t) {
    static const char *const set[] = {"if", "while", "for", "switch", "catch", NULL};
    return kw_in(t, set);
}

// The token ends an operand: a name, a literal, or a closing bracket.
static bool ends_operand(const Token *t) {
    if (!t) return false;
    switch (t->type) {
    case TOK_NUM:
    case TOK_STR:
    case TOK_NAME:
    case TOK_REGEX:
    case TOK_TPL_END:
        return true;
    case TOK_PUNC:
        return t->text[0] == ')' || t->text[0] == ']' || t->text[0] == '}';
    case TOK_KW: {
        static const char *const set[] = {"this", "super", "true", "false", "null",
                                          "undefined", NULL};
        return kw_in(t, set);
    }
    default:
        return false;
    }
}

// The token begins a word that would fuse with what precedes it if printed
// without a space (`} from`, `) return`, `yield x`).
static bool starts_word(const Token *t) {
    if (!t) return false;
    switch (t->type) {
    case TOK_NUM:
    case TOK_STR:
    case TOK_NAME:
    case TOK_REGEX:
    case TOK_TPL_START:
        return true;
    case TOK_KW:
        return true; // every keyword begins a word
    default:
        return false;
    }
}

// Whether a `{` after `prev` opens a block (its contents go on their own
// lines) or an object literal (inline). Destructuring and object literals
// always follow an operator, an opening bracket, a comma or a `return`.
static bool brace_is_block_kind(const Token *prev, bool after_type);

static bool brace_is_block(Fmt *f, const Token *prev) {
    return brace_is_block_kind(prev, f->type_close);
}

static bool brace_is_block_kind(const Token *prev, bool after_type) {
    if (after_type) return true; // `class C<T> {`
    if (!prev) return true;
    switch (prev->type) {
    case TOK_PUNC:
        return prev->text[0] == ')' || prev->text[0] == '}' ||
               prev->text[0] == ';' || prev->text[0] == '{';
    case TOK_OP:
        return strcmp(prev->text, "=>") == 0;
    case TOK_KW: {
        static const char *const object[] = {"return", "throw",  "case", "yield",
                                             "import", "export", "let",  "const",
                                             "typeof", "await",  "in",   "of",
                                             "instanceof", "delete", NULL};
        return !kw_in(prev, object);
    }
    default:
        return true; // a name: `class C {`, `interface I {`
    }
}

// `f<T>(`, `new Box<number>()`, `let x: Pair<string, number>;`: a `<` that
// looks like the start of a type argument list. Scans ahead to the matching
// `>` and requires a token after it that can follow a type.
static bool looks_like_type_args(const TokenVec *toks, int i) {
    int depth = 0;
    int j = i;
    for (; j < toks->len; j++) {
        const Token *u = &toks->data[j];
        if (u->type == TOK_COMMENT) continue;
        if (u->type == TOK_NAME) continue;
        if (is_punc(u, ".") || is_punc(u, ",") || is_punc(u, "[") || is_punc(u, "]") ||
            is_punc(u, "?"))
            continue;
        if (is_op(u, "|") || is_op(u, "&")) continue;
        if (is_op(u, "<")) {
            depth++;
            continue;
        }
        if (is_op(u, ">")) {
            depth--;
            if (depth == 0) break;
            continue;
        }
        if (is_op(u, ">>")) {
            depth -= 2;
            if (depth <= 0) break;
            continue;
        }
        return false;
    }
    if (depth > 0) return false;
    const Token *after = next_code(toks, j);
    if (!after || after->type == TOK_EOF) return true; // end of file: a type list
    if (after->type == TOK_PUNC) {
        char c = after->text[0];
        return c == '(' || c == ')' || c == '{' || c == '[' || c == ']' || c == ',' ||
               c == ';' || c == ':' || c == '?';
    }
    if (after->type == TOK_OP) {
        const char *o = after->text;
        return strcmp(o, "=") == 0 || strcmp(o, ">") == 0 || strcmp(o, ">>") == 0 ||
               strcmp(o, ".") == 0;
    }
    return false;
}

// ---- output ------------------------------------------------------------

static void put(Fmt *f, const char *s, size_t n) {
    if (f->at_line_start && n) {
        for (int i = 0; i < f->indent; i++) buf_str(f->out, "  ");
        f->at_line_start = false;
    }
    buf_add(f->out, s, n);
}

static void put_c(Fmt *f, char c) { put(f, &c, 1); }
static void newline(Fmt *f) {
    buf_char(f->out, '\n');
    f->at_line_start = true;
}

static int count_newlines(const char *s, size_t n) {
    int lines = 0;
    for (size_t i = 0; i < n; i++)
        if (s[i] == '\n') lines++;
    return lines;
}

static void flush_break(Fmt *f, const Token *t) {
    if (f->pending == BR_SPACE) {
        if (!f->at_line_start) put_c(f, ' ');
    } else if (f->pending >= BR_NEWLINE) {
        if (!f->at_line_start) newline(f);
        // A blank line between two statements survives; runs collapse to one.
        if (f->prev_line > 0 && t->line - f->prev_line >= 2) newline(f);
    }
    f->pending = BR_NONE;
}

static Frame *top(Fmt *f) {
    return f->frames.len ? &f->frames.data[f->frames.len - 1] : NULL;
}

// The nearest enclosing switch, for `case` indentation.
static Frame *enclosing_switch(Fmt *f) {
    for (int i = f->frames.len - 1; i >= 0; i--) {
        if (f->frames.data[i].kind == FR_SWITCH) return &f->frames.data[i];
    }
    return NULL;
}

// The column budget for one line. A literal that fits on one line at its own
// indentation is printed inline; one that does not is printed one element per
// line. See `docs/tooling.md`.
#define FMT_BUDGET 100

// The index of the bracket that closes the one at `open_i`, or -1.
static int match_close(const TokenVec *toks, int open_i) {
    int depth = 0;
    for (int i = open_i; i < toks->len; i++) {
        const Token *t = &toks->data[i];
        if (t->type != TOK_PUNC) continue;
        char c = t->text[0];
        if (c == '(' || c == '[' || c == '{') depth++;
        else if (c == ')' || c == ']' || c == '}') {
            if (--depth == 0) return i;
        }
    }
    return -1;
}

static void before_token(Fmt *f, const TokenVec *toks, int i);
static void after_token(Fmt *f, const TokenVec *toks, int i);
static void push_frame(Fmt *f, int kind);
static void put_token(Fmt *f, const Token *t);
static void print_template(Fmt *f, const TokenVec *toks, int *pi);
static void literal_decide(Fmt *f, const TokenVec *toks, int open_i, const Token *next);

// How wide the literal at `open_i` would be printed inline at `indent` columns.
// It is measured by printing it: the printer's own spacing rules decide the
// width, so the answer cannot drift from what the printer would actually emit.
// A comment or a block inside makes an inline form impossible, so the result is
// reported as too wide.
static size_t literal_inline_width(const Fmt *outer, const TokenVec *toks, int open_i,
                                   int close_i, int indent) {
    Buf scratch;
    buf_init(&scratch);
    Fmt g;
    memset(&g, 0, sizeof g);
    g.src = outer->src;
    g.out = &scratch;
    g.at_line_start = false;
    g.measuring = true;
    g.indent = 0;
    push_frame(&g, FR_BLOCK);
    size_t width = 0;
    for (int i = open_i; i <= close_i; i++) {
        const Token *t = &toks->data[i];
        if (t->type == TOK_COMMENT) {
            free(scratch.data);
            return (size_t)FMT_BUDGET + 1;
        }
        if (is_punc(t, ",") && i + 1 <= close_i &&
            (is_punc(&toks->data[i + 1], "]") || is_punc(&toks->data[i + 1], "}")))
            continue; // the printer drops a trailing comma; do not measure one
        before_token(&g, toks, i);
        if (t->type == TOK_TPL_START) {
            int j = i;
            print_template(&g, toks, &j);
            i = j;
        } else {
            put_token(&g, t);
            after_token(&g, toks, i);
        }
        if (g.pending >= BR_NEWLINE) {
            free(scratch.data);
            return (size_t)FMT_BUDGET + 1;
        }
    }
    width = scratch.len + (size_t)indent * 2;
    free(scratch.data);
    return width;
}

// Decides how the bracketed group opened at `open_i` is laid out: a literal or
// an argument list. Empty groups and groups that fit the budget stay on one
// line; the rest go one item per line, and everything nested inside them is
// decided the same way at its own indentation.
// Where the expression a call is applied to begins: `a.b.c(`, `f<T>(`,
// `new C(`. Counting the callee is what makes the budget apply to the whole
// call rather than to the argument list alone.
static int group_head_start(const TokenVec *toks, int open_i) {
    int i = open_i - 1;
    while (i >= 0) {
        const Token *t = &toks->data[i];
        // A comment is not part of the callee. Walking through one measured the
        // call together with the comment above it, and since a comment makes the
        // inline form impossible, every call under a comment was broken.
        if (t->type == TOK_COMMENT) break;
        if (t->type == TOK_NAME || is_punc(t, ".") || is_punc(t, ")") ||
            is_punc(t, "]")) {
            i--;
            continue;
        }
        if (is_op(t, ">")) { // `f<T>(`: skip back over the type arguments
            int depth = 0;
            for (; i >= 0; i--) {
                const Token *u = &toks->data[i];
                if (is_op(u, ">")) depth++;
                else if (is_op(u, "<") && --depth == 0) {
                    i--;
                    break;
                }
            }
            continue;
        }
        if (t->type == TOK_KW && strcmp(t->text, "new") == 0) return i;
        break;
    }
    return i + 1;
}

static void literal_decide(Fmt *f, const TokenVec *toks, int open_i, const Token *next) {
    Frame *fr = top(f);
    if (!fr || f->measuring) return;
    if (next && (is_punc(next, "]") || is_punc(next, "}"))) return; // `[]`, `{}`
    int close = match_close(toks, open_i);
    if (close < 0) return;
    int head = fr->kind == FR_PAREN ? group_head_start(toks, open_i) : open_i;
    if (literal_inline_width(f, toks, head, close, f->indent) <= FMT_BUDGET) return;
    fr->broken = true;
    f->indent++;
    f->pending = BR_NEWLINE;
}

static void push_frame(Fmt *f, int kind) {
    Frame fr;
    memset(&fr, 0, sizeof fr);
    fr.kind = kind;
    fr.indent = f->indent;
    vec_push(f->frames, fr);
}

// What follows a closing block brace: `} else`, `} catch`, `} while` (a `do`
// body), a continuation of the enclosing expression, or a new line.
static int brace_tail(const TokenVec *toks, int i, bool do_body) {
    const Token *n = next_code(toks, i);
    if (!n) return BR_NEWLINE;
    if (is_punc(n, ")") || is_punc(n, ",") || is_punc(n, ";") || is_punc(n, "]"))
        return BR_NONE;
    if (is_op(n, ".")) return BR_NONE;
    if (is_kw(n, "else") || is_kw(n, "catch") || is_kw(n, "finally")) return BR_SPACE;
    if (do_body && is_kw(n, "while")) return BR_SPACE;
    return BR_NEWLINE;
}

static void enter_case(Fmt *f) {
    Frame *sw = enclosing_switch(f);
    if (!sw) return;
    f->in_case = true;
    f->indent = sw->indent + 1;
    f->case_body = sw->indent + 2;
}

// Whether an operator is written against the operand that follows it (`-x`,
// `!ok`, `...rest`) rather than between two of them.
static bool op_is_prefix(Fmt *f, const Token *t) {
    if (!t || t->type != TOK_OP) return false;
    const char *o = t->text;
    if (strcmp(o, "!") == 0 || strcmp(o, "~") == 0 || strcmp(o, "...") == 0)
        return true;
    if (strcmp(o, "++") == 0 || strcmp(o, "--") == 0) return f->expect_expr;
    if ((strcmp(o, "+") == 0 || strcmp(o, "-") == 0) && f->expect_expr) return true;
    return false;
}

// Since the lexer has no `<<` or `>>` token, a shift arrives as two `<` or two
// `>` tokens that were written together. Anything else keeps its spacing.
static bool adjacent_angles(const Token *prev, const Token *t) {
    if (!prev || prev->type != TOK_OP || t->type != TOK_OP) return false;
    bool prev_angle = strcmp(prev->text, "<") == 0 || strcmp(prev->text, ">") == 0;
    bool cur_angle = strcmp(t->text, "<") == 0 || strcmp(t->text, ">") == 0;
    if (!prev_angle || !cur_angle) return false;
    return prev->line == t->line &&
           prev->col + (int)strlen(prev->text) == t->col;
}

// A keyword written after a `.` is a member name, not a keyword: `Array.of(3)`
// calls a static whose name the lexer also knows from `for (x of y)`, and its
// argument list hugs it the way any other call does.
static bool kw_is_member_name(const TokenVec *toks, int i) {
    int j = i - 1;
    while (j >= 0 && toks->data[j].type == TOK_COMMENT) j--;
    if (j < 0 || toks->data[j].type != TOK_KW) return false;
    for (j = j - 1; j >= 0; j--)
        if (toks->data[j].type != TOK_COMMENT)
            return is_punc(&toks->data[j], ".");
    return false;
}

// Everything that has to happen before a token's text is written: tighten the
// break the previous token asked for, and settle a pending statement break.
static void before_token(Fmt *f, const TokenVec *toks, int i) {
    const Token *t = &toks->data[i];
    const Token *prev = code_prev(toks, i);
    // A broken literal closes on its own line, at the opening bracket's
    // indentation, so the break has to be taken before the bracket is written
    // and the "no space before a closer" rule must not cancel it.
    bool broken_close = false;
    if (is_punc(t, "]") || is_punc(t, "}") || is_punc(t, ")")) {
        Frame *fr = top(f);
        if (fr && fr->broken && !f->measuring) {
            if (f->indent > 0) f->indent--;
            f->pending = BR_NEWLINE;
            broken_close = true;
        }
    }

    if (is_punc(t, "}")) {
        Frame *fr = top(f);
        if (fr && (fr->kind == FR_BLOCK || fr->kind == FR_SWITCH)) {
            f->indent = fr->indent;
            if (!fr->empty) f->pending = BR_NEWLINE;
        } else if (fr && fr->kind == FR_OBJECT) {
            if (!fr->empty) f->pending = BR_SPACE;
        }
    } else if (t->type == TOK_PUNC) {
        char c = t->text[0];
        if (broken_close) {
            // the closer of a broken literal keeps the break above
        } else if (c == ',' || c == ';' || c == ')' || c == ']' || c == '.') {
            f->pending = BR_NONE;
        } else if (c == '?') {
            const Token *n = next_code(toks, i);
            if (is_punc(n, ":") || is_punc(n, ".") || is_punc(n, "[")) f->pending = BR_NONE;
            else if (f->pending < BR_SPACE) f->pending = BR_SPACE; // a ternary
        } else if (c == '(') {
            if (ends_operand(prev) || is_kw(prev, "fn") ||
                kw_is_member_name(toks, i))
                f->pending = BR_NONE;
        } else if (c == '[') {
            if (ends_operand(prev)) f->pending = BR_NONE;
        } else if (c == ':') {
            Frame *fr = top(f);
            if (fr && fr->ternary > 0) {
                if (f->pending < BR_SPACE) f->pending = BR_SPACE;
            } else if (f->pending == BR_SPACE) {
                f->pending = BR_NONE; // an object key or a type annotation
            }
        }
    } else if (t->type == TOK_OP) {
        if (is_op(t, ">") && f->type_angle > 0) {
            f->pending = BR_NONE; // closes `<...>`
        } else if (is_op(t, "<") && looks_like_type_args(toks, i)) {
            // `Box<number>` hugs the name; `= <T>(x) => x` keeps its space.
            if (ends_operand(prev) || is_op(prev, ">")) f->pending = BR_NONE;
            else if (f->pending < BR_SPACE) f->pending = BR_SPACE;
        } else if (adjacent_angles(prev, t)) {
            f->pending = BR_NONE; // `<<` and `>>` arrive as two adjacent tokens
        } else if (is_kw(prev, "fn") && is_op(t, "*")) {
            f->pending = BR_NONE;
        } else if (is_op(t, "++") || is_op(t, "--")) {
            if (!op_is_prefix(f, t)) f->pending = BR_NONE; // postfix hugs
        } else if (op_is_prefix(f, t)) {
            // Hugs the operand that follows; the space before it is whatever
            // the previous token asked for.
        } else if (f->pending < BR_SPACE) {
            f->pending = BR_SPACE; // a binary operator
        }
    }

    if (is_punc(t, "{") && brace_is_block(f, prev) && f->pending < BR_SPACE)
        f->pending = BR_SPACE; // `class C {`, `fn f() {`

    // Two words would fuse without a space.
    if (f->pending == BR_NONE && starts_word(t) && !f->prev_unary) {
        // Inside `<...>` a word hugs the bracket that opened the list, which is
        // what makes `Box<number>` one token run. Two words in a row are still
        // two words: a constrained type parameter is `T extends number`, and
        // hugging there produced `Textendsnumber`, which no longer parsed.
        bool hug = f->type_angle > 0 && !(prev && starts_word(prev));
        hug = hug || (prev && ((prev->type == TOK_PUNC &&
                              (prev->text[0] == '(' || prev->text[0] == '[' ||
                               prev->text[0] == '.' || prev->text[0] == '?')) ||
                             is_op(prev, "...")));
        if (!hug) f->pending = BR_SPACE;
    }

    // A case label starts a line of its own. `default` is a name in this
    // language, so both are recognised by position.
    bool label = is_kw(t, "case") ||
                 (t->type == TOK_NAME && strcmp(t->text, "default") == 0);
    if (label && f->pending >= BR_NEWLINE && enclosing_switch(f) && !f->in_case)
        enter_case(f);

    flush_break(f, t);
}

// The token's own text, which for a literal is the bytes as written.
static void put_token(Fmt *f, const Token *t) {
    if ((t->type == TOK_STR || t->type == TOK_REGEX) && t->end > t->off) {
        const char *s = f->src + t->off;
        size_t n = t->end - t->off;
        put(f, s, n);
        f->prev_line = t->line + count_newlines(s, n);
        return;
    }
    put(f, t->text, t->len);
    f->prev_line = t->line;
}

// What the next token inherits from this one.
static void after_token(Fmt *f, const TokenVec *toks, int i) {
    const Token *t = &toks->data[i];
    const Token *prev = code_prev(toks, i);
    const Token *next = next_code(toks, i);
    bool was_type_close = f->type_close;
    f->type_close = false;
    f->prev_unary = false;
    bool block = is_punc(t, "{") && brace_is_block_kind(prev, was_type_close);
    (void)was_type_close;

    switch (t->type) {
    case TOK_PUNC: {
        char c = t->text[0];
        if (c == '(') {
            bool control = is_control_kw(prev);
            push_frame(f, control ? FR_CONTROL : FR_PAREN);
            f->expect_expr = true;
            f->pending = BR_NONE;
            // A call's argument list and a function's parameter list follow the
            // line budget too; `if (…)`, `while (…)` and grouping parentheses
            // are out of scope (docs/tooling.md).
            if (!control && (ends_operand(prev) || is_kw(prev, "fn")))
                literal_decide(f, toks, i, next);
        } else if (c == '[') {
            bool literal = !ends_operand(prev);
            push_frame(f, FR_ARRAY);
            f->expect_expr = true;
            f->pending = BR_NONE;
            if (literal) literal_decide(f, toks, i, next);
        } else if (c == ')' || c == ']') {
            bool was_measuring_line = f->measuring;
            Frame fr = top(f) ? f->frames.data[--f->frames.len] : (Frame){FR_PAREN, 0, 0, false, false, false};
            f->expect_expr = false;
            f->pending = (c == ')' && fr.kind == FR_CONTROL) ? BR_SPACE : BR_NONE;
            // A broken argument list ends with `)` and the token after it keeps
            // its own rule: `;` starts a new line, `:` stays on the closer's
            // line for a wrapped parameter list, `{` opens the body.
            if (c == ']' && fr.broken && !was_measuring_line) f->pending = BR_NEWLINE;
            // An empty `[]` closes a type, not an indexing expression:
            // `fn f(): number[] {` opens a block. Nothing else can follow a
            // `[]` with a brace.
            if (c == ']' && fr.kind == FR_ARRAY && is_punc(prev, "["))
                f->type_close = true;
        } else if (c == '{') {
            Frame fr;
            memset(&fr, 0, sizeof fr);
            fr.kind = block ? (f->switch_brace ? FR_SWITCH : FR_BLOCK) : FR_OBJECT;
            fr.indent = f->indent;
            fr.empty = next && is_punc(next, "}");
            fr.do_body = f->do_brace;
            f->switch_brace = false;
            f->do_brace = false;
            vec_push(f->frames, fr);
            f->expect_expr = !block;
            if (block) {
                f->indent++;
                f->pending = fr.empty ? BR_NONE : BR_NEWLINE;
            } else {
                f->pending = fr.empty ? BR_NONE : BR_SPACE;
                literal_decide(f, toks, i, next);
            }
        } else if (c == '}') {
            Frame fr = top(f) ? f->frames.data[--f->frames.len]
                              : (Frame){FR_BLOCK, 0, 0, false, false, false};
            f->expect_expr = false;
            f->in_case = false;
            if (fr.kind == FR_OBJECT) {
                f->pending = fr.broken ? BR_NEWLINE : BR_NONE;
            } else {
                f->pending = brace_tail(toks, i, fr.do_body);
            }
        } else if (c == ';') {
            Frame *fr = top(f);
            bool in_header = fr && (fr->kind == FR_PAREN || fr->kind == FR_CONTROL ||
                                    fr->kind == FR_ARRAY);
            f->pending = in_header ? BR_SPACE : BR_NEWLINE;
            f->expect_expr = true;
            f->in_case = false;
        } else if (c == ',') {
            Frame *fr = top(f);
            f->pending = fr && fr->broken ? BR_NEWLINE : BR_SPACE;
            f->expect_expr = true;
        } else if (c == '.') {
            f->pending = BR_NONE;
            f->expect_expr = false;
        } else if (c == ':') {
            Frame *fr = top(f);
            if (fr && fr->ternary > 0) {
                fr->ternary--;
                f->pending = BR_SPACE;
            } else if (f->in_case) {
                f->in_case = false;
                f->indent = f->case_body;
                f->pending = BR_NEWLINE;
            } else {
                f->pending = BR_SPACE; // an object key or a type annotation
            }
            f->expect_expr = true;
        } else if (c == '?') {
            if (next && (is_punc(next, ":") || is_punc(next, ".") || is_punc(next, "["))) {
                f->pending = BR_NONE; // `x?:` or `?.`
            } else {
                Frame *fr = top(f);
                if (fr) fr->ternary++;
                f->pending = BR_SPACE;
            }
            f->expect_expr = true;
        }
        break;
    }
    case TOK_OP: {
        const char *o = t->text;
        if (strcmp(o, "=>") == 0) {
            f->pending = BR_SPACE;
            f->expect_expr = true;
        } else if (o[strlen(o) - 1] == '=' && strcmp(o, "==") != 0 &&
                   strcmp(o, "===") != 0 && strcmp(o, "!=") != 0 &&
                   strcmp(o, "!==") != 0 && strcmp(o, "<=") != 0 &&
                   strcmp(o, ">=") != 0) {
            f->pending = BR_SPACE; // assignment
            f->expect_expr = true;
        } else if (strcmp(o, "...") == 0) {
            f->pending = BR_NONE;
            f->expect_expr = true;
            f->prev_unary = true;
        } else if (strcmp(o, "!") == 0 || strcmp(o, "~") == 0) {
            f->pending = BR_NONE;
            f->expect_expr = true;
            f->prev_unary = true;
        } else if (strcmp(o, "++") == 0 || strcmp(o, "--") == 0) {
            f->pending = BR_NONE;
            f->expect_expr = true;
            f->prev_unary = true;
        } else if (strcmp(o, "*") == 0 && is_kw(prev, "fn")) {
            f->pending = BR_SPACE;
            f->expect_expr = true;
        } else if (strcmp(o, "<") == 0 && looks_like_type_args(toks, i)) {
            f->type_angle++;
            f->pending = BR_NONE;
            f->expect_expr = true;
        } else if (strcmp(o, ">") == 0 && f->type_angle > 0) {
            f->type_angle--;
            f->pending = BR_NONE;
            f->expect_expr = true;
            f->type_close = true;
        } else if (strcmp(o, ">>") == 0 && f->type_angle > 0) {
            f->type_angle = f->type_angle >= 2 ? f->type_angle - 2 : 0;
            f->pending = BR_NONE;
            f->expect_expr = true;
            f->type_close = true;
        } else if ((strcmp(o, "+") == 0 || strcmp(o, "-") == 0) && f->expect_expr) {
            f->pending = BR_NONE; // unary
            f->prev_unary = true;
        } else {
            f->pending = BR_SPACE; // any other binary operator
            f->expect_expr = true;
        }
        break;
    }
    case TOK_KW: {
        static const char *const value[] = {"this", "super", "true", "false", "null",
                                            "undefined", NULL};
        if (kw_in(t, value)) {
            f->expect_expr = false;
        } else if (is_kw(t, "fn")) {
            f->pending = (next && (is_op(next, "*") || next->type == TOK_NAME)) ? BR_SPACE
                                                                               : BR_NONE;
            f->expect_expr = true;
        } else if (is_kw(t, "switch")) {
            f->switch_brace = true;
            f->pending = BR_SPACE;
            f->expect_expr = true;
        } else if (is_kw(t, "do")) {
            f->do_brace = true;
            f->pending = BR_SPACE;
            f->expect_expr = true;
        } else if (is_kw(t, "case")) {
            f->pending = BR_SPACE;
            f->expect_expr = true;
        } else {
            f->pending = BR_SPACE; // class, let, const, return, else, ...
            f->expect_expr = true;
        }
        break;
    }
    case TOK_NAME:
        f->expect_expr = false;
        break;
    default:
        f->expect_expr = false;
        break;
    }
}

static void print_comment(Fmt *f, const TokenVec *toks, int i) {
    const Token *t = &toks->data[i];
    const char *text = f->src + t->off;
    size_t n = t->end - t->off;
    while (n > 0 && (text[n - 1] == ' ' || text[n - 1] == '\t' || text[n - 1] == '\r'))
        n--;
    bool line_comment = n >= 2 && text[0] == '/' && text[1] == '/';
    bool single_line = memchr(text, '\n', n) == NULL;
    bool trailing = !f->at_line_start && t->line == f->prev_line;

    if (trailing) {
        f->pending = BR_NONE;
        flush_break(f, t);
        put_c(f, ' ');
    } else {
        if (f->pending < BR_NEWLINE) f->pending = BR_NEWLINE;
        flush_break(f, t);
    }
    put(f, text, n);
    f->prev_line = t->line + count_newlines(text, n);

    const Token *next = next_code(toks, i);
    if (line_comment || !single_line || !next || next->line > f->prev_line)
        f->pending = BR_NEWLINE;
    else
        f->pending = BR_SPACE;
}

// A template literal is copied whole, interpolations included: its text is
// significant, escape sequences and all.
static void print_template(Fmt *f, const TokenVec *toks, int *pi) {
    int start = *pi;
    int depth = 0;
    int j = start;
    for (; j < toks->len; j++) {
        if (toks->data[j].type == TOK_TPL_START) depth++;
        else if (toks->data[j].type == TOK_TPL_END && --depth == 0) break;
    }
    if (j >= toks->len) j = toks->len - 1;
    const Token *a = &toks->data[start];
    const Token *b = &toks->data[j];
    if (b->end > a->off) {
        const char *s = f->src + a->off;
        size_t n = b->end - a->off;
        put(f, s, n);
        f->prev_line = a->line + count_newlines(s, n);
    }
    f->expect_expr = false;
    f->pending = BR_NONE;
    *pi = j;
}

// Formats one module's source into `out`. Callers wrap it in ERR_TRY: a
// syntax error inside the file unwinds the same way it does for a build.
void format_source(const char *source, Buf *out) {
    TokenVec toks;
    memset(&toks, 0, sizeof toks);
    lex_format(source, "<format>", &toks);

    Fmt f;
    memset(&f, 0, sizeof f);
    f.src = source;
    f.out = out;
    f.at_line_start = true;
    f.expect_expr = true;
    push_frame(&f, FR_BLOCK); // the program body, for `?`/`:` pairing

    for (int i = 0; i < toks.len; i++) {
        const Token *t = &toks.data[i];
        if (t->type == TOK_EOF) break;
        if (t->type == TOK_COMMENT) {
            print_comment(&f, &toks, i);
            continue;
        }
        // A literal never keeps its trailing comma: `[a, b,]` prints `[a, b]`,
        // and the broken form does not end an element with one either.
        if (is_punc(t, ",") && i + 1 < toks.len &&
            (is_punc(&toks.data[i + 1], "]") || is_punc(&toks.data[i + 1], "}"))) {
            Frame *fr = top(&f);
            if (fr && (fr->kind == FR_ARRAY || fr->kind == FR_OBJECT ||
                       (fr->kind == FR_PAREN && fr->broken)))
                continue;
        }
        before_token(&f, &toks, i);
        if (t->type == TOK_TPL_START) {
            print_template(&f, &toks, &i);
            continue;
        }
        put_token(&f, t);
        after_token(&f, &toks, i);
    }

    // Exactly one newline at the end, never a run of them.
    while (out->len > 0 && out->data[out->len - 1] == '\n') out->len--;
    buf_char(out, '\n');

}

// ---- the `fmt` command ---------------------------------------------------

static char *read_text(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long size = ftell(f);
    if (size < 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *buf = (char *)arena_alloc((size_t)size + 1);
    size_t got = fread(buf, 1, (size_t)size, f);
    buf[got] = 0;
    fclose(f);
    if (out_len) *out_len = got;
    return buf;
}

// Formats one file. Returns 0 when it is already canonical (or was rewritten),
// 1 when --check found work to do, 2 on a read or write error.
static int format_file(const char *path, bool check, bool strict) {
    size_t len = 0;
    char *source = read_text(path, &len);
    if (!source) {
        fprintf(stderr, "tandem fmt: cannot read %s: %s\n", path, strerror(errno));
        return 2;
    }
    Buf out;
    buf_init(&out);
    ErrFrame frame;
    if (ERR_TRY(frame)) {
        ERR_END(frame);
        // The formatter owns Tandem sources. A file that does not lex is not
        // one -- the tree keeps cases that are *about* parse errors, and a
        // package manifest is key/value, not Tandem -- so it is named and
        // skipped rather than counted as badly formatted. `--strict` makes it
        // an error for callers that know every file should parse.
        if (strict) {
            if (g_err_line > 0)
                fprintf(stderr, "%s:%d:%d: %s\n", path, g_err_line, g_err_col,
                        g_err_msg);
            else
                fprintf(stderr, "%s: %s\n", path, g_err_msg);
            free(out.data);
            return 2;
        }
        if (g_err_line > 0)
            fprintf(stderr, "%s:%d:%d: %s (skipped: not a Tandem source)\n", path,
                    g_err_line, g_err_col, g_err_msg);
        else
            fprintf(stderr, "%s: %s (skipped: not a Tandem source)\n", path,
                    g_err_msg);
        free(out.data);
        return 0;
    }
    g_err_file = path;
    format_source(source, &out);
    ERR_END(frame);

    bool same = out.len == len && memcmp(out.data, source, len) == 0;
    if (same) {
        free(out.data);
        return 0;
    }
    if (check) {
        fprintf(stderr, "%s: not formatted\n", path);
        free(out.data);
        return 1;
    }
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "tandem fmt: cannot write %s: %s\n", path, strerror(errno));
        free(out.data);
        return 2;
    }
    fwrite(out.data, 1, out.len, f);
    fclose(f);
    free(out.data);
    return 0;
}

static bool has_tdm_extension(const char *path) {
    size_t n = strlen(path);
    return n > 4 && strcmp(path + n - 4, ".tdm") == 0;
}

// `package.tdm` is a package manifest -- `name = "geometry"` and friends, read
// by `tandem pkg` -- rather than a Tandem source, so the formatter, `lint` and
// `check` all leave it alone. The name is the manifest's, so a Tandem source
// cannot use it.
static bool is_package_manifest(const char *path) {
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    return strcmp(base, "package.tdm") == 0;
}

static int compare_names(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

// Expands a directory into the .tdm files under it, sorted so that a run over
// a tree reports in the same order every time.
static int collect(const char *path, StrVec *files, int depth);

// Expands a path into the .tdm sources under it: the formatter's walk, also
// used by `lint` and `check`.
int collect_sources(const char *path, StrVec *files) {
    return collect(path, files, 0);
}

static int collect(const char *path, StrVec *files, int depth) {
    if (depth > 32) return 0;
    struct stat st;
    if (stat(path, &st) != 0) {
        fprintf(stderr, "tandem fmt: cannot read %s: %s\n", path, strerror(errno));
        return 2;
    }
    if (!S_ISDIR(st.st_mode)) {
        vec_push(*files, arena_strdup(path));
        return 0;
    }
    DIR *dir = opendir(path);
    if (!dir) {
        fprintf(stderr, "tandem fmt: cannot read %s: %s\n", path, strerror(errno));
        return 2;
    }
    StrVec names;
    memset(&names, 0, sizeof names);
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        vec_push(names, arena_strdup(ent->d_name));
    }
    closedir(dir);
    qsort(names.data, (size_t)names.len, sizeof(char *), compare_names);
    int status = 0;
    for (int i = 0; i < names.len; i++) {
        char *child = str_fmt("%s/%s", path, names.data[i]);
        struct stat cs;
        if (stat(child, &cs) != 0) continue;
        if (S_ISDIR(cs.st_mode)) {
            int rc = collect(child, files, depth + 1);
            if (rc == 2) status = 2;
        } else if (has_tdm_extension(child) && !is_package_manifest(child)) {
            vec_push(*files, child);
        }
    }
    return status;
}

static const char *FMT_USAGE =
    "Usage: tandem fmt [--check] <file-or-directory>...\n"
    "\n"
    "Rewrites Tandem sources into the canonical layout: two-space indents,\n"
    "one statement per line, canonical spacing. Comments, blank lines and the\n"
    "text of every literal are kept. Directories are searched for .tdm files.\n"
    "\n"
    "Options\n"
    "  --check       write nothing; exit 1 if any file is not formatted\n"
    "  --strict      a file that does not parse is an error, not a skip\n"
    "  -h, --help    show this message\n"
    "\n"
    "A file that does not parse is reported and skipped: the formatter owns\n"
    "Tandem sources, and the tree keeps cases that are about parse errors.\n"
    "`package.tdm` is a package manifest rather than a source and is always\n"
    "skipped.\n";

int fmt_command(int argc, char **argv) {
    bool check = false, strict = false;
    StrVec files;
    memset(&files, 0, sizeof files);
    int status = 0;
    for (int i = 0; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--check") == 0) {
            check = true;
        } else if (strcmp(arg, "--strict") == 0) {
            strict = true;
        } else if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            fputs(FMT_USAGE, stdout);
            return 0;
        } else if (arg[0] == '-' && arg[1] != 0) {
            fprintf(stderr, "tandem fmt: unknown option %s\n\n%s", arg, FMT_USAGE);
            return 2;
        } else if (collect_sources(arg, &files) == 2) {
            status = 2;
        }
    }
    if (files.len == 0) {
        if (status == 0) fputs(FMT_USAGE, stdout);
        return status ? status : 2;
    }
    bool dirty = false;
    for (int i = 0; i < files.len; i++) {
        int rc = format_file(files.data[i], check, strict);
        if (rc == 1) dirty = true;
        if (rc == 2 && status == 0) status = 2;
    }
    if (status) return status;
    return dirty ? 1 : 0;
}
