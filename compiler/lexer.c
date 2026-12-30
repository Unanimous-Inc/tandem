// Tokenizer: source text in, flat token array out. No regular expressions in
// the hot path; classification is by character code.

#include "ast.h"

static const char *const KEYWORDS[] = {
    "let", "const", "fn", "return", "if", "else", "while", "do", "for", "of",
    "in", "switch", "case",
    "break", "continue", "true", "false", "null", "undefined", "async", "await",
    "yield", "class", "new", "super", "import",
    "export", "throw", "try", "catch", "finally", NULL,
};

// Longest first, so "===" wins over "==" and "=>" over "=".
static const char *const OPERATORS[] = {
    "===", "!==", "==", "!=", "<=", ">=", "&&", "||", "=>", "++", "--", "...",
    "+=", "-=", "*=", "/=", "%=", ">>>=", "<<=", ">>=", "^=", "&=", "|=",
    "??", ">>>", "+", "-", "*", "/", "%", "=", "<", ">", "!", "|", "&", "^", "~",
    NULL,
};

static const char PUNCTUATION[] = "(){}[];,.:?";

// The keyword table, for a reader that enumerates the language's words rather
// than parsing them: the REPL completes them.
const char *const *lexer_keywords(void) { return KEYWORDS; }

static bool is_digit(int c) { return c >= '0' && c <= '9'; }
static bool is_ident_start(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
static bool is_ident_part(int c) { return is_ident_start(c) || is_digit(c); }
static bool is_space(int c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' ||
           c == '\f';
}

// The first byte decides which spellings a run of identifier bytes could be:
// `while` cannot be `for` however the rest of the bytes compare. Asking that
// before the length matters because this is the question the front end asks
// most often -- once per identifier and once per operator -- and a strlen and a
// memcmp against every entry cost more than the scan that produced the bytes.
static bool is_keyword(const char *s, size_t len) {
    char first = s[0];
    for (int i = 0; KEYWORDS[i]; i++) {
        const char *k = KEYWORDS[i];
        if (k[0] != first) continue;
        if (strlen(k) == len && memcmp(k, s, len) == 0) return true;
    }
    return false;
}

typedef struct {
    const char *src;
    size_t len;
    size_t pos;
    int line;
    int col;
    bool keep_comments;
} Lexer;

static void advance(Lexer *lx, int count) {
    for (int k = 0; k < count && lx->pos < lx->len; k++) {
        if (lx->src[lx->pos] == '\n') {
            lx->line++;
            lx->col = 1;
        } else {
            lx->col++;
        }
        lx->pos++;
    }
}

static int peek(const Lexer *lx, size_t offset) {
    size_t at = lx->pos + offset;
    return at < lx->len ? (unsigned char)lx->src[at] : 0;
}

static void push(TokenVec *out, TokType type, char *text, size_t len, double num,
                 int line, int col) {
    Token t;
    t.type = type;
    t.num = num;
    t.uval = 0;
    t.isWord = false;
    t.text = text;
    t.len = len;
    t.line = line;
    t.col = col;
    t.off = 0;
    t.end = 0;
    vec_push(*out, t);
}

static void lex_template(Lexer *lx, TokenVec *out);

static int hex_digit(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void buf_utf8(Buf *b, uint32_t cp) {
    if (cp < 0x80) {
        buf_char(b, (char)cp);
    } else if (cp < 0x800) {
        buf_char(b, (char)(0xC0 | (cp >> 6)));
        buf_char(b, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        buf_char(b, (char)(0xE0 | (cp >> 12)));
        buf_char(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
        buf_char(b, (char)(0x80 | (cp & 0x3F)));
    } else {
        buf_char(b, (char)(0xF0 | (cp >> 18)));
        buf_char(b, (char)(0x80 | ((cp >> 12) & 0x3F)));
        buf_char(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
        buf_char(b, (char)(0x80 | (cp & 0x3F)));
    }
}

// Reads four hex digits at the current position (without consuming them when
// `consume` is false).
static bool peek_hex4(Lexer *lx, int skip, uint32_t *out) {
    uint32_t v = 0;
    for (int k = 0; k < 4; k++) {
        int d = hex_digit(peek(lx, (size_t)(skip + k)));
        if (d < 0) return false;
        v = v * 16 + (uint32_t)d;
    }
    *out = v;
    return true;
}

// What the lexer is looking at, for a message that names the character it saw
// rather than only what it wanted. `buf` is the caller's, so the answer lives
// as long as the compile_error call that reads it.
static const char *seen_char(Lexer *lx, char *buf, size_t cap) {
    if (lx->pos >= lx->len) {
        snprintf(buf, cap, "the end of the file");
        return buf;
    }
    unsigned char c = (unsigned char)lx->src[lx->pos];
    if (c >= 32 && c < 127) snprintf(buf, cap, "'%c'", c);
    else snprintf(buf, cap, "0x%02X", c);
    return buf;
}

// Lexes one escape sequence; lx is positioned just after the backslash.
static void lex_escape(Lexer *lx, Buf *b) {
    // The backslash's own position, for a message about the escape as a whole
    // (the code point it names) rather than about one byte inside it.
    int esc_line = lx->line, esc_col = lx->col > 1 ? lx->col - 1 : 1;
    char esc = lx->src[lx->pos];
    advance(lx, 1);
    switch (esc) {
        case 'n': buf_char(b, '\n'); return;
        case 't': buf_char(b, '\t'); return;
        case 'r': buf_char(b, '\r'); return;
        // The three control escapes JavaScript has and this table did not. An
        // unknown escape keeps its character (which is right: `"\q"` is `q` in
        // JavaScript), so before these were named, `"\b"` was the letter `b`
        // and `"\f"` the letter `f` -- a backspace that every program written
        // in another language would disagree about.
        case 'b': buf_char(b, '\b'); return;
        case 'f': buf_char(b, '\f'); return;
        case 'v': buf_char(b, '\v'); return;
        case '0': buf_char(b, '\0'); return;
        case 'e': buf_char(b, '\x1b'); return;
        case 'x': {
            int hi = hex_digit(peek(lx, 0)), lo = hex_digit(peek(lx, 1));
            if (hi < 0 || lo < 0) {
                // Point at the character that is not a hex digit, not at the
                // escape: `"\xz"` fails at the `z`.
                char seen[24];
                if (hi >= 0) advance(lx, 1);
                free(b->data);
                compile_error(lx->line, lx->col,
                              "\\x needs two hex digits, but %s is not one; write two hex digits, as in \\x41",
                              seen_char(lx, seen, sizeof seen));
            }
            advance(lx, 2);
            buf_char(b, (char)(hi * 16 + lo));
            return;
        }
        case 'u': {
            uint32_t cp = 0;
            if (peek(lx, 0) == '{') {
                advance(lx, 1);
                int digits = 0;
                while (hex_digit(peek(lx, 0)) >= 0) {
                    cp = cp * 16 + (uint32_t)hex_digit(peek(lx, 0));
                    advance(lx, 1);
                    digits++;
                }
                if (digits == 0 || digits > 6 || peek(lx, 0) != '}') {
                    free(b->data);
                    compile_error(lx->line, lx->col,
                                  "\\u{...} needs one to six hex digits and a closing '}'; write a code point like \\u{41}");
                }
                advance(lx, 1);
            } else {
                int bad = -1;
                for (int k = 0; k < 4; k++)
                    if (hex_digit(peek(lx, k)) < 0) { bad = k; break; }
                if (bad >= 0) {
                    // The first slot that is not a hex digit is the fault, so
                    // `"\u12"` fails at its closing quote and `"\u12g4"` at the
                    // `g`, rather than both at the start of the digits.
                    char seen[24];
                    advance(lx, bad);
                    free(b->data);
                    compile_error(lx->line, lx->col,
                                  "\\u needs four hex digits, but %s is not one; write four hex digits, as in \\u0041",
                                  seen_char(lx, seen, sizeof seen));
                }
                peek_hex4(lx, 0, &cp);
                advance(lx, 4);
                // A UTF-16 surrogate pair written as two escapes.
                if (cp >= 0xD800 && cp <= 0xDBFF && peek(lx, 0) == '\\' &&
                    peek(lx, 1) == 'u') {
                    uint32_t low;
                    if (peek_hex4(lx, 2, &low) && low >= 0xDC00 && low <= 0xDFFF) {
                        advance(lx, 6);
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    }
                }
            }
            if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
                free(b->data);
                compile_error(esc_line, esc_col,
                              cp > 0x10FFFF
                                  ? "Invalid code point U+%04X in a \\u escape; write a code point up to U+10FFFF"
                                  : "U+%04X is half a surrogate pair in a \\u escape; write the full pair as two \\u escapes, or one code point with \\u{...}",
                              (unsigned)cp);
            }
            buf_utf8(b, cp);
            return;
        }
        default: buf_char(b, esc); return;
    }
}


// A '/' starts a regular expression only where an expression can start.
// After a value, ')' ']' '}' or a postfix operator it is division.
static bool regex_allowed(const TokenVec *out) {
    if (out->len == 0) return true;
    const Token *t = &out->data[out->len - 1];
    switch (t->type) {
        case TOK_NUM:
        case TOK_STR:
        case TOK_NAME:
            return false;
        case TOK_KW:
            if (!strcmp(t->text, "true") || !strcmp(t->text, "false") ||
                !strcmp(t->text, "null") || !strcmp(t->text, "undefined") ||
                !strcmp(t->text, "this") || !strcmp(t->text, "super"))
                return false;
            return true;
        case TOK_OP:
            return strcmp(t->text, "++") != 0 && strcmp(t->text, "--") != 0;
        case TOK_PUNC:
            return !(t->text[0] == ')' || t->text[0] == ']' ||
                     t->text[0] == '}');
        case TOK_TPL_EXPR_START:
            return true;
        case TOK_TPL_END:
            return false;
        default:
            return true;
    }
}

// Whether an expression could have started where the last token sits, asked by
// forgetting that token -- the test for a `*` that nothing could have been
// multiplied by.
static bool before_last_token_an_expression_could_start(const TokenVec *out) {
    TokenVec shorter = *out;
    shorter.len = out->len - 1;
    return regex_allowed(&shorter);
}

// Lexes /pattern/flags. The text holds pattern then flags, and `len` is the
// pattern's length so the parser can split them.
static void lex_regex(Lexer *lx, TokenVec *out) {
    int start_line = lx->line, start_col = lx->col;
    size_t start_off = lx->pos;
    advance(lx, 1); // opening '/'
    Buf b;
    buf_init(&b);
    bool in_class = false;
    for (;;) {
        int ch = peek(lx, 0);
        if (lx->pos >= lx->len || ch == '\n' || ch == '\r') {
            free(b.data);
            compile_error(start_line, start_col,
                          "Unterminated regular expression literal; add the closing \'/\'");
        }
        if (ch == '\\') {
            buf_char(&b, '\\');
            advance(lx, 1);
            if (lx->pos >= lx->len) {
                free(b.data);
                compile_error(start_line, start_col,
                              "Unterminated regular expression literal; add the closing \'/\'");
            }
            buf_char(&b, (char)peek(lx, 0));
            advance(lx, 1);
            continue;
        }
        if (ch == '[') in_class = true;
        else if (ch == ']') in_class = false;
        else if (ch == '/' && !in_class) {
            advance(lx, 1);
            break;
        }
        buf_char(&b, (char)ch);
        advance(lx, 1);
    }
    size_t pattern_len = b.len;
    while (is_ident_part(peek(lx, 0)) && !is_digit(peek(lx, 0))) {
        buf_char(&b, (char)peek(lx, 0));
        advance(lx, 1);
    }
    char *text = arena_strndup(b.data ? b.data : "", b.len);
    free(b.data);
    push(out, TOK_REGEX, text, pattern_len, 0, start_line, start_col);
    out->data[out->len - 1].off = start_off;
    out->data[out->len - 1].end = lx->pos;
}

// A `_` inside a number must sit between two digits: `_1`, `1_` and `1__0`
// are all rejected, and the position of the offending separator is reported.
static void lex_separator(Lexer *lx, int digits, int base) {
    int line = lx->line, col = lx->col;
    int next = hex_digit(peek(lx, 1));
    if (digits == 0 || lx->src[lx->pos - 1] == '_' || next < 0 || next >= base)
        compile_error(line, col, "A numeric separator must sit between two digits; put the \'_\' between two digits, as in 1_000");
    advance(lx, 1);
}

// The token's text with the separators removed, for strtod and for the text
// the parser sees.
static char *number_text(const char *src, size_t len) {
    char *out = arena_alloc(len + 1);
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        if (src[i] == '_') continue;
        out[n++] = src[i];
    }
    out[n] = '\0';
    return out;
}

// Lexes ordinary code. With brace_depth > 0 it stops, without consuming it,
// at the '}' that closes a template interpolation, so a template can lex its
// embedded expressions with the normal tokenizer (nested templates, strings,
// comments and braces included). With brace_depth == 0 it runs to end of input.
static void lex_code(Lexer *lx, TokenVec *out, int brace_depth) {
    for (;;) {
        // whitespace and comments
        for (;;) {
            while (lx->pos < lx->len && is_space((unsigned char)lx->src[lx->pos]))
                advance(lx, 1);
            if (peek(lx, 0) == '/' && peek(lx, 1) == '/') {
                size_t start = lx->pos;
                int start_line = lx->line, start_col = lx->col;
                while (lx->pos < lx->len && lx->src[lx->pos] != '\n') advance(lx, 1);
                if (lx->keep_comments) {
                    push(out, TOK_COMMENT, arena_strndup(lx->src + start, lx->pos - start),
                         lx->pos - start, 0, start_line, start_col);
                    out->data[out->len - 1].off = start;
                    out->data[out->len - 1].end = lx->pos;
                }
                continue;
            }
            if (peek(lx, 0) == '/' && peek(lx, 1) == '*') {
                size_t start = lx->pos;
                int start_line = lx->line, start_col = lx->col;
                advance(lx, 2);
                for (;;) {
                    if (lx->pos >= lx->len)
                        compile_error(start_line, start_col,
                                      "Unterminated block comment: expected '*/' before the end of the file; add '*/' to close the comment");
                    if (peek(lx, 0) == '*' && peek(lx, 1) == '/') {
                        advance(lx, 2);
                        break;
                    }
                    advance(lx, 1);
                }
                if (lx->keep_comments) {
                    push(out, TOK_COMMENT, arena_strndup(lx->src + start, lx->pos - start),
                         lx->pos - start, 0, start_line, start_col);
                    out->data[out->len - 1].off = start;
                    out->data[out->len - 1].end = lx->pos;
                }
                continue;
            }
            break;
        }

        if (lx->pos >= lx->len) return;
        int start_line = lx->line, start_col = lx->col;
        int c = (unsigned char)lx->src[lx->pos];

        // Inside an interpolation, braces balance: the closing '}' at depth 0
        // belongs to the template, one at depth > 0 to a block or object.
        if (brace_depth > 0 && c == '}') {
            if (brace_depth == 1) return;
            char *text = arena_strndup(lx->src + lx->pos, 1);
            advance(lx, 1);
            push(out, TOK_PUNC, text, 1, 0, start_line, start_col);
            brace_depth--;
            continue;
        }
        if (brace_depth > 0 && c == '{') {
            char *text = arena_strndup(lx->src + lx->pos, 1);
            advance(lx, 1);
            push(out, TOK_PUNC, text, 1, 0, start_line, start_col);
            brace_depth++;
            continue;
        }

        if (c == '`') {
            lex_template(lx, out);
            continue;
        }

        if (is_digit(c)) {
            size_t start = lx->pos;
            uint64_t v = 0;
            // 0x / 0b / 0o prefixed integers. `_` may separate digits.
            if (c == '0' && (peek(lx, 1) == 'x' || peek(lx, 1) == 'X' ||
                             peek(lx, 1) == 'b' || peek(lx, 1) == 'B' ||
                             peek(lx, 1) == 'o' || peek(lx, 1) == 'O')) {
                int kind = (char)tolower(peek(lx, 1));
                int base = kind == 'x' ? 16 : kind == 'b' ? 2 : 8;
                advance(lx, 2);
                int digits = 0;
                for (;;) {
                    int d = hex_digit(peek(lx, 0));
                    if (d >= 0 && d < base) {
                        v = v * (uint64_t)base + (uint64_t)d;
                        advance(lx, 1);
                        digits++;
                        continue;
                    }
                    if (peek(lx, 0) != '_') break;
                    lex_separator(lx, digits, base);
                }
                if (digits == 0)
                    compile_error(start_line, start_col,
                                  "Expected digits after the base prefix; write at least one digit after the prefix, as in 0xFF");
                bool is_word = false;
                if (peek(lx, 0) == 'w' || peek(lx, 0) == 'W') {
                    advance(lx, 1);
                    is_word = true;
                }
                char *text = number_text(lx->src + start, lx->pos - start);
                push(out, TOK_NUM, text, strlen(text), (double)v, start_line,
                     start_col);
                if (is_word) out->data[out->len - 1].isWord = true;
                continue;
            }
            while (lx->pos < lx->len &&
                   (is_digit((unsigned char)lx->src[lx->pos]) || lx->src[lx->pos] == '_')) {
                if (lx->src[lx->pos] == '_')
                    lex_separator(lx, 1, 10);
                else
                    advance(lx, 1);
            }
            if (peek(lx, 0) == 'w' || peek(lx, 0) == 'W') {
                advance(lx, 1);
                char *text = number_text(lx->src + start, lx->pos - start);
                push(out, TOK_NUM, text, strlen(text), 0, start_line, start_col);
                out->data[out->len - 1].isWord = true;
                continue;
            }
            if (peek(lx, 0) == '.' && is_digit(peek(lx, 1))) {
                advance(lx, 1);
                while (lx->pos < lx->len &&
                       (is_digit((unsigned char)lx->src[lx->pos]) ||
                        lx->src[lx->pos] == '_')) {
                    if (lx->src[lx->pos] == '_')
                        lex_separator(lx, 1, 10);
                    else
                        advance(lx, 1);
                }
            }
            // An exponent continues the literal: `1e6`, `1e-12`, `1E+3`, and
            // `1_000e3` with separators between digits. A bare `e` after a
            // number with no digits behind it is left to the identifier rule,
            // so `1e` stays a number and a name rather than lexing as a broken
            // double.
            if (peek(lx, 0) == 'e' || peek(lx, 0) == 'E') {
                bool signed_exp = (peek(lx, 1) == '+' || peek(lx, 1) == '-') &&
                                  is_digit(peek(lx, 2));
                if (is_digit(peek(lx, 1)) || signed_exp) {
                    advance(lx, 1);
                    if (signed_exp) advance(lx, 1);
                    int digits = 0;
                    for (;;) {
                        if (is_digit(peek(lx, 0))) {
                            advance(lx, 1);
                            digits++;
                            continue;
                        }
                        if (peek(lx, 0) != '_') break;
                        lex_separator(lx, digits, 10);
                    }
                }
            }
            char *text = number_text(lx->src + start, lx->pos - start);
            push(out, TOK_NUM, text, strlen(text), strtod(text, NULL),
                 start_line, start_col);
            continue;
        }

        if (c == '"' || c == '\'') {
            int quote = c;
            size_t start = lx->pos;
            advance(lx, 1);
            Buf b;
            buf_init(&b);
            for (;;) {
                if (lx->pos >= lx->len) {
                    free(b.data);
                    compile_error(start_line, start_col,
                                  quote == '"' ? "Unterminated string: expected a closing '\"' before the end of the file; add the closing quote"
                                               : "Unterminated string: expected a closing \"'\" before the end of the file; add the closing quote");
                }
                int ch = (unsigned char)lx->src[lx->pos];
                if (ch == quote) {
                    advance(lx, 1);
                    break;
                }
                if (ch == '\\') {
                    advance(lx, 1);
                    if (lx->pos >= lx->len) {
                        free(b.data);
                        compile_error(start_line, start_col,
                                      "Unterminated string: the backslash at the end of the file escapes nothing; remove the trailing backslash, or escape the character after it");
                    }
                    lex_escape(lx, &b);
                    continue;
                }
                buf_char(&b, (char)ch);
                advance(lx, 1);
            }
            char *text = arena_strndup(b.data ? b.data : "", b.len);
            push(out, TOK_STR, text, b.len, 0, start_line, start_col);
            out->data[out->len - 1].off = start;
            out->data[out->len - 1].end = lx->pos;
            free(b.data);
            continue;
        }

        if (is_ident_start(c)) {
            size_t start = lx->pos;
            while (lx->pos < lx->len && is_ident_part((unsigned char)lx->src[lx->pos]))
                advance(lx, 1);
            size_t len = lx->pos - start;
            char *text = arena_strndup(lx->src + start, len);
            push(out, is_keyword(text, len) ? TOK_KW : TOK_NAME, text, len, 0,
                 start_line, start_col);
            continue;
        }

        // A regular expression literal, where an expression can start.
        if (c == '/' && peek(lx, 1) != '=' && regex_allowed(out)) {
            // `*/` with no comment open is a stray close, and the honest
            // sentence is about the comment: the `*` was lexed as an operator
            // only because nothing could have been multiplied there, so the
            // reader meant to end a comment rather than to divide. Without
            // this the pattern ran to the end of the line and the reader was
            // told their regular expression was unterminated.
            if (lx->pos > 0 && lx->src[lx->pos - 1] == '*' && out->len > 0) {
                const Token *prev = &out->data[out->len - 1];
                bool star_where_an_operand_belongs =
                    prev->type == TOK_OP && !strcmp(prev->text, "*") &&
                    (out->len == 1 || before_last_token_an_expression_could_start(out));
                if (star_where_an_operand_belongs)
                    compile_error(prev->line, prev->col,
                                  "Unexpected '*/': no block comment is open; remove the stray '*/', or add an opening '/*'");
            }
            lex_regex(lx, out);
            continue;
        }

        // Operators first: "..." starts with '.', which is also punctuation.
        bool matched = false;
        for (int i = 0; OPERATORS[i]; i++) {
            // Same rule as the keywords: an operator that does not start with
            // this byte cannot match, and checking that is one load instead of a
            // strlen and a memcmp. Still longest-first, so "===" wins over "==".
            if (OPERATORS[i][0] != c) continue;
            size_t oplen = strlen(OPERATORS[i]);
            if (lx->pos + oplen <= lx->len &&
                memcmp(lx->src + lx->pos, OPERATORS[i], oplen) == 0) {
                char *text = arena_strdup(OPERATORS[i]);
                advance(lx, (int)oplen);
                push(out, TOK_OP, text, oplen, 0, start_line, start_col);
                matched = true;
                break;
            }
        }
        if (matched) continue;

        if (c && strchr(PUNCTUATION, c) && c != 0) {
            char *text = arena_strndup(lx->src + lx->pos, 1);
            advance(lx, 1);
            push(out, TOK_PUNC, text, 1, 0, start_line, start_col);
            continue;
        }

        if (c >= 32 && c < 127)
            compile_error(start_line, start_col, "Unexpected character '%c'; remove it, or write it inside a string", c);
        compile_error(start_line, start_col, "Unexpected character 0x%02X; remove it, or write it inside a string", c);
    }
}

// Lexes a template literal, starting at the opening backtick. Literal text
// becomes TOK_STR chunks; each `${ ... }` is lexed as ordinary code between
// TOK_TPL_EXPR_START and TOK_TPL_EXPR_END. Multiline text is allowed.
static void lex_template(Lexer *lx, TokenVec *out) {
    int start_line = lx->line, start_col = lx->col;
    size_t start_off = lx->pos;
    advance(lx, 1);
    push(out, TOK_TPL_START, (char *)"`", 1, 0, start_line, start_col);
    out->data[out->len - 1].off = start_off;
    Buf b;
    buf_init(&b);
    int chunk_line = lx->line, chunk_col = lx->col;
    for (;;) {
        if (lx->pos >= lx->len) {
            free(b.data);
            compile_error(start_line, start_col,
                          "Unterminated template literal: expected a closing '`' before the end of the file; add the closing backtick");
        }
        int ch = (unsigned char)lx->src[lx->pos];
        if (ch == '`') {
            char *text = arena_strndup(b.data ? b.data : "", b.len);
            push(out, TOK_STR, text, b.len, 0, chunk_line, chunk_col);
            advance(lx, 1);
            push(out, TOK_TPL_END, (char *)"`", 1, 0, lx->line, lx->col);
            out->data[out->len - 1].end = lx->pos;
            free(b.data);
            return;
        }
        if (ch == '$' && peek(lx, 1) == '{') {
            char *text = arena_strndup(b.data ? b.data : "", b.len);
            push(out, TOK_STR, text, b.len, 0, chunk_line, chunk_col);
            free(b.data);
            buf_init(&b);
            int eline = lx->line, ecol = lx->col;
            advance(lx, 2);
            push(out, TOK_TPL_EXPR_START, (char *)"${", 2, 0, eline, ecol);
            lex_code(lx, out, 1);
            if (lx->pos >= lx->len || lx->src[lx->pos] != '}')
                compile_error(start_line, start_col,
                              "Unterminated template literal: expected a closing '`' before the end of the file; add the closing backtick");
            advance(lx, 1);
            push(out, TOK_TPL_EXPR_END, (char *)"}", 1, 0, lx->line, lx->col);
            chunk_line = lx->line;
            chunk_col = lx->col;
            continue;
        }
        if (ch == '\\') {
            advance(lx, 1);
            if (lx->pos >= lx->len) {
                free(b.data);
                compile_error(start_line, start_col,
                              "Unterminated template literal: expected a closing '`' before the end of the file; add the closing backtick");
            }
            lex_escape(lx, &b);
            continue;
        }
        buf_char(&b, (char)ch);
        advance(lx, 1);
    }
}

void lex(const char *source, const char *file, TokenVec *out) {
    Lexer lx = {source, strlen(source), 0, 1, 1, false};
    g_err_file = file;
    lex_code(&lx, out, 0);
    push(out, TOK_EOF, (char *)"", 0, 0, lx.line, lx.col);
}

// The formatter's entry point: identical tokenization, but comments survive as
// tokens and literals carry their byte range.
void lex_format(const char *source, const char *file, TokenVec *out) {
    Lexer lx = {source, strlen(source), 0, 1, 1, true};
    g_err_file = file;
    lex_code(&lx, out, 0);
    push(out, TOK_EOF, (char *)"", 0, 0, lx.line, lx.col);
}
