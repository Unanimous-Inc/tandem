// Parser: tokens in, AST out. Recursive descent.
//
// Statements end with ';'. Expression precedence, loosest first:
//   assignment (right) < ternary < || < && < equality < relational
//   < shift < additive < multiplicative < unary < postfix < primary

#include "ast.h"
#include <ctype.h>

typedef struct {
    const Token *toks;
    int ntoks;
    int i;
    Module *mod;
    int tmpCount; // fresh names for desugared destructuring
    StrVec labels; // labelled loops currently being parsed, innermost last
} Parser;

static Node *parse_statement(Parser *p);
static Node *parse_expression(Parser *p);
static Node *parse_assign(Parser *p);
static Node *parse_ternary(Parser *p);
static Node *parse_binary(Parser *p, int min_prec);
static Node *parse_unary(Parser *p);
static Node *parse_postfix(Parser *p);
static Node *parse_primary(Parser *p);
static TypeAnn *parse_type(Parser *p);
static TypeAnn *ann_node(Parser *p, AnnKind kind, const Token *t);
static Node *parse_block(Parser *p);
static Node *parse_import_expr(Parser *p);
static Node *parse_statement(Parser *p);
static FnNode *parse_fn_expr(Parser *p, bool is_async);
static Node *parse_class_decl(Parser *p, bool exported, bool is_default);
static void parse_generic_params(Parser *p, TypeParamVec *out);
static void parse_type_args(Parser *p, TypeAnnVec *out);
static bool type_args_ahead(Parser *p);

// The words that name a primitive type, and the primitive each names. `number`
// is not one of them any more: the numeric types are the integer widths, the
// double and `char`.
static const struct {
    const char *word;
    PrimName prim;
} PRIMITIVE_TYPES[] = {
    {"i8", PRIM_I8},       {"u8", PRIM_U8},       {"i16", PRIM_I16},
    {"u16", PRIM_U16},     {"i32", PRIM_I32},     {"u32", PRIM_U32},
    {"i64", PRIM_I64},     {"u64", PRIM_U64},     {"f64", PRIM_F64},
    {"char", PRIM_CHAR},   {"string", PRIM_STRING}, {"boolean", PRIM_BOOLEAN},
    {"bool", PRIM_BOOLEAN}, {"any", PRIM_ANY},    {"void", PRIM_VOID},
    {"null", PRIM_NULL},   {"undefined", PRIM_UNDEFINED},
    {"unknown", PRIM_UNKNOWN}, {"cstring", PRIM_CSTRING}, {"ptr", PRIM_PTR},
    {"word", PRIM_WORD}, {"buffer", PRIM_BUFFER},
    {NULL, PRIM_ANY},
};

// Reads a word literal's exact value. The lexer has already stripped the
// digits' underscores and kept the trailing `w`; nothing here rounds through a
// double, and anything below zero or past 2^64-1 is refused.
static bool parse_word_literal(const char *text, uint64_t *out) {
    size_t len = text ? strlen(text) : 0;
    if (len && (text[len - 1] == 'w' || text[len - 1] == 'W')) len--;
    int base = 10;
    size_t i = 0;
    if (len > 2 && text[0] == '0' &&
        (text[1] == 'x' || text[1] == 'X' || text[1] == 'b' || text[1] == 'B' ||
         text[1] == 'o' || text[1] == 'O')) {
        char k = (char)tolower((unsigned char)text[1]);
        base = k == 'x' ? 16 : k == 'b' ? 2 : 8;
        i = 2;
    }
    if (i >= len) return false;
    uint64_t v = 0;
    for (; i < len; i++) {
        unsigned char c = (unsigned char)text[i];
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return false;
        if (d >= base) return false;
        if (v > (UINT64_MAX - (uint64_t)d) / (uint64_t)base) return false;
        v = v * (uint64_t)base + (uint64_t)d;
    }
    *out = v;
    return true;
}

// ---- token helpers -------------------------------------------------------

static const Token *cur(Parser *p, int k) {
    int at = p->i + k;
    if (at >= p->ntoks) at = p->ntoks - 1;
    return &p->toks[at];
}

static bool tok_is(const Token *t, TokType type, const char *text) {
    return t->type == type && (text == NULL || strcmp(t->text, text) == 0);
}

static bool is_at(Parser *p, int k, TokType type, const char *text) {
    return tok_is(cur(p, k), type, text);
}

static bool at(Parser *p, TokType type, const char *text) {
    return is_at(p, 0, type, text);
}
static bool at_kw(Parser *p, const char *kw) { return at(p, TOK_KW, kw); }
static bool at_punc(Parser *p, const char *ch) { return at(p, TOK_PUNC, ch); }
static bool at_op(Parser *p, const char *op) { return at(p, TOK_OP, op); }
static bool at_name(Parser *p, const char *name) { return at(p, TOK_NAME, name); }

static void parse_error(const Token *t, const char *fmt, ...)
    __attribute__((noreturn, format(printf, 2, 3)));

static void parse_error(const Token *t, const char *fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    compile_error(t->line, t->col, "%s", msg);
}

static char *tok_desc(const Token *t) {
    if (t->type == TOK_EOF) return arena_strdup("end of input");
    if (t->type == TOK_STR) return str_fmt("string \"%.*s\"", (int)t->len, t->text);
    if (t->type == TOK_NUM) return str_fmt("number %s", t->text);
    return str_fmt("'%s'", t->text);
}

static const Token *expect(Parser *p, TokType type, const char *text,
                           const char *what) {
    const Token *t = cur(p, 0);
    if (!tok_is(t, type, text))
        parse_error(t, "Expected %s but found %s; write %s", what, tok_desc(t), what);
    p->i++;
    return t;
}

static const Token *accept(Parser *p, TokType type, const char *text) {
    if (!at(p, type, text)) return NULL;
    return &p->toks[p->i++];
}

// A property or member name may be a keyword: obj.in, { case: 1 }, class C { new() {} }.
static const Token *expect_prop_name(Parser *p) {
    const Token *t = cur(p, 0);
    if (t->type != TOK_NAME && t->type != TOK_KW)
        parse_error(t, "Expected a property name but found %s; write a property name", tok_desc(t));
    p->i++;
    return t;
}

static void expect_semi(Parser *p, const char *what) {
    const Token *t = cur(p, 0);
    if (!tok_is(t, TOK_PUNC, ";"))
        parse_error(t, "Expected ';' after %s but found %s; add ';' after the %s",
                    what, tok_desc(t), what);
    p->i++;
}

static Node *node(Parser *p, NodeKind kind, const Token *t) {
    Node *n = (Node *)arena_alloc(sizeof(Node));
    memset(n, 0, sizeof *n);
    n->kind = kind;
    n->line = t->line;
    n->col = t->col;
    n->mod = p->mod;
    return n;
}

static FnNode *fn_node(Parser *p, const Token *t, const char *name, bool is_async,
                       bool is_gen, bool is_decl, bool is_arrow) {
    FnNode *fn = (FnNode *)arena_alloc(sizeof(FnNode));
    memset(fn, 0, sizeof *fn);
    fn->name = name ? arena_strdup(name) : NULL;
    fn->isAsync = is_async;
    fn->isGenerator = is_gen;
    fn->isDecl = is_decl;
    fn->isArrow = is_arrow;
    fn->line = t->line;
    fn->col = t->col;
    fn->mod = p->mod;
    return fn;
}

// ---- statements ----------------------------------------------------------

static bool is_fn_decl_start(Parser *p) {
    if (at_kw(p, "fn")) return cur(p, 1)->type == TOK_NAME || is_at(p, 1, TOK_OP, "*");
    if (at_kw(p, "async") && is_at(p, 1, TOK_KW, "fn"))
        return cur(p, 2)->type == TOK_NAME || is_at(p, 2, TOK_OP, "*");
    return false;
}

static bool is_class_decl_start(Parser *p) {
    if (at_kw(p, "class")) return true;
    return at_name(p, "abstract") && is_at(p, 1, TOK_KW, "class");
}

static bool is_iface_decl_start(Parser *p) {
    return at_name(p, "interface") && cur(p, 1)->type == TOK_NAME &&
           (is_at(p, 2, TOK_PUNC, "{") || is_at(p, 2, TOK_OP, "<"));
}

static Node *parse_block(Parser *p) {
    const Token *t = expect(p, TOK_PUNC, "{", "'{'");
    Node *n = node(p, N_BLOCK, t);
    while (!at_punc(p, "}")) {
        if (cur(p, 0)->type == TOK_EOF)
            parse_error(t, "Expected '}' to close this block; add '}' before the end of the block");
        vec_push(n->as.block.items, parse_statement(p));
    }
    expect(p, TOK_PUNC, "}", "'}'");
    return n;
}

// ---- destructuring -------------------------------------------------------
//
// `const { a, b: c = 1, ...rest } = value` is desugared here into a sequence of
// ordinary declarations reading members of a hidden temporary. The hidden
// names contain '$', which the lexer can never produce, so they cannot clash
// with a user identifier. N_DESTRUCTURE keeps the sequence together while the
// declarations stay in the enclosing scope.

typedef struct Pat Pat;
typedef struct {
    char *key;   // object key; NULL for an array entry
    Pat *target; // NULL for an elided array slot
    Node *def;   // default value, or NULL
    bool rest;
} PatEntry;
VEC_DECL(PatEntryVec, PatEntry);

struct Pat {
    bool isName;
    char *name;
    bool object; // braces rather than brackets
    PatEntryVec entries;
};

static char *fresh_tmp(Parser *p) { return str_fmt("$d%d", p->tmpCount++); }

static Node *node_at(Parser *p, NodeKind kind, int line, int col) {
    Token t;
    memset(&t, 0, sizeof t);
    t.line = line;
    t.col = col;
    return node(p, kind, &t);
}

static Node *mk_name(Parser *p, const char *name, int line, int col) {
    Node *n = node_at(p, N_NAME, line, col);
    n->as.name.value = arena_strdup(name);
    return n;
}

static Node *mk_decl(Parser *p, const char *name, Node *init, bool isConst, int line,
                     int col) {
    Node *n = node_at(p, N_DECL, line, col);
    n->as.decl.isConst = isConst;
    n->as.decl.name = arena_strdup(name);
    n->as.decl.init = init;
    return n;
}

static Node *mk_member(Parser *p, Node *base, const char *key, int line, int col) {
    Node *n = node_at(p, N_MEMBER, line, col);
    n->as.member.object = base;
    n->as.member.prop = arena_strdup(key);
    return n;
}

static Node *mk_index(Parser *p, Node *base, int index, int line, int col) {
    Node *n = node_at(p, N_INDEX, line, col);
    n->as.index.object = base;
    Node *idx = node_at(p, N_NUM, line, col);
    idx->as.num.value = index;
    n->as.index.index = idx;
    return n;
}

static Node *clone_name(Parser *p, Node *base) {
    if (base->kind != N_NAME) return base;
    return mk_name(p, base->as.name.value, base->line, base->col);
}

// One slot of a pattern over an iterable: the next element of `iter`, tagged
// with the source and the position the checker types it by.
static Node *mk_slot(Parser *p, Node *iter, Node *source, int index, int line,
                     int col) {
    Node *n = node_at(p, N_PAT_SLOT, line, col);
    n->as.patSlot.iter = clone_name(p, iter);
    n->as.patSlot.source = clone_name(p, source);
    Node *at = node_at(p, N_NUM, line, col);
    at->as.num.value = index;
    n->as.patSlot.index = at;
    return n;
}

static Pat *pat_new(Parser *p, bool object, int line, int col) {
    Pat *pat = (Pat *)arena_alloc(sizeof(Pat));
    memset(pat, 0, sizeof *pat);
    pat->object = object;
    (void)p;
    (void)line;
    (void)col;
    return pat;
}

static Pat *pat_name(Parser *p) {
    const Token *t = expect(p, TOK_NAME, NULL, "a binding name");
    Pat *pat = pat_new(p, false, t->line, t->col);
    pat->isName = true;
    pat->name = arena_strdup(t->text);
    return pat;
}

// A binding target: a name, or a nested `{...}` / `[...]` pattern.
static Pat *parse_pattern(Parser *p) {
    if (at_punc(p, "{")) {
        const Token *t = &p->toks[p->i++];
        Pat *pat = pat_new(p, true, t->line, t->col);
        while (!at_punc(p, "}")) {
            PatEntry entry;
            memset(&entry, 0, sizeof entry);
            if (at_op(p, "...")) {
                p->i++;
                entry.rest = true;
                entry.target = pat_name(p);
                if (at_op(p, "="))
                    parse_error(cur(p, 0), "A rest element cannot have a default; remove the '=' default after the rest element");
            } else {
                const Token *kt = cur(p, 0);
                if (kt->type != TOK_NAME && kt->type != TOK_STR &&
                    kt->type != TOK_KW && kt->type != TOK_NUM)
                    parse_error(kt, "Expected a property name but found %s; write a property name",
                                tok_desc(kt));
                entry.key = kt->type == TOK_STR ? arena_strndup(kt->text, kt->len)
                                                : arena_strdup(kt->text);
                p->i++;
                if (at_punc(p, ":")) {
                    p->i++;
                    entry.target = parse_pattern(p);
                } else {
                    if (kt->type != TOK_NAME)
                        parse_error(kt, "A shorthand binding must be a name; write 'key: value' instead");
                    Pat *name = pat_new(p, false, kt->line, kt->col);
                    name->isName = true;
                    name->name = arena_strdup(kt->text);
                    entry.target = name;
                }
                if (accept(p, TOK_OP, "=")) entry.def = parse_assign(p);
            }
            vec_push(pat->entries, entry);
            if (at_punc(p, ",")) {
                if (entry.rest)
                    parse_error(cur(p, 0),
                                "A rest element must be last in a pattern; move '...rest' to the end of the pattern");
                p->i++;
                continue;
            }
            break;
        }
        expect(p, TOK_PUNC, "}", "'}'");
        return pat;
    }
    if (at_punc(p, "[")) {
        const Token *t = &p->toks[p->i++];
        Pat *pat = pat_new(p, false, t->line, t->col);
        while (!at_punc(p, "]")) {
            PatEntry entry;
            memset(&entry, 0, sizeof entry);
            if (at_punc(p, ",")) { // an elided slot: [a, , b]
                p->i++;
                vec_push(pat->entries, entry);
                continue;
            }
            if (at_op(p, "...")) {
                p->i++;
                entry.rest = true;
                entry.target = pat_name(p);
                // A rest element is the remaining elements, so it is not a slot
                // that can be missing -- a default on it reads as if it were.
                if (at_op(p, "="))
                    parse_error(cur(p, 0), "A rest element cannot have a default; remove the '=' default after the rest element");
            } else {
                entry.target = parse_pattern(p);
                if (accept(p, TOK_OP, "=")) entry.def = parse_assign(p);
            }
            vec_push(pat->entries, entry);
            if (at_punc(p, ",")) {
                // Anything after the rest has nowhere to read from: it used to
                // be dropped here, which lost the binding without a word.
                if (entry.rest)
                    parse_error(cur(p, 0),
                                "A rest element must be last in a pattern; move '...rest' to the end of the pattern");
                p->i++;
                continue;
            }
            break;
        }
        expect(p, TOK_PUNC, "]", "']'");
        return pat;
    }
    return pat_name(p);
}

static void emit_pattern(Parser *p, NodeVec *items, Pat *pat, Node *base,
                         bool isConst, int line, int col);

// One binding: the value at `access`, checked against its default, then
// declared or destructured further.
static void emit_binding(Parser *p, NodeVec *items, Pat *target, Node *access,
                         Node *def, bool isConst, int line, int col) {
    if (def) {
        // A default covers a key that is not there: read it the tolerant way
        // instead of letting the type checker reject it. An array slot needs
        // nothing here -- the iterator answers `undefined` past the end, and the
        // default is what happens next.
        if (access->kind == N_MEMBER) access->as.member.optional = true;
        char *vt = fresh_tmp(p);
        vec_push(*items, mk_decl(p, vt, access, true, line, col));
        Node *cond = node_at(p, N_BINARY, line, col);
        cond->as.binary.op = OP_SEQ;
        cond->as.binary.left = mk_name(p, vt, line, col);
        cond->as.binary.right = node_at(p, N_UNDEF, line, col);
        Node *tern = node_at(p, N_TERNARY, line, col);
        tern->as.ternary.cond = cond;
        tern->as.ternary.then = def;
        tern->as.ternary.els = mk_name(p, vt, line, col);
        access = tern;
    }
    if (target->isName) {
        vec_push(*items, mk_decl(p, target->name, access, isConst, line, col));
        return;
    }
    char *tmp = fresh_tmp(p);
    vec_push(*items, mk_decl(p, tmp, access, true, line, col));
    emit_pattern(p, items, target, mk_name(p, tmp, line, col), isConst, line, col);
}

static void emit_pattern(Parser *p, NodeVec *items, Pat *pat, Node *base,
                         bool isConst, int line, int col) {
    StrVec taken = {NULL, 0, 0};
    int index = 0;
    // An array pattern reads its source the way `for..of` does, one element at a
    // time: a `[...]` destructures any iterable, not only an array, and the
    // reference pulls exactly the elements the pattern names. One iterator is
    // made per pattern, so a nested pattern iterates its own element and the
    // source is never read twice. `source` keeps the value for the slot's static
    // type, which the checker still reads as an index.
    Node *source = base;
    if (!pat->object) {
        char *it = fresh_tmp(p);
        Node *begin = node_at(p, N_PAT_ITER, line, col);
        begin->as.patIter.source = clone_name(p, base);
        vec_push(*items, mk_decl(p, it, begin, true, line, col));
        base = mk_name(p, it, line, col);
    }
    for (int i = 0; i < pat->entries.len; i++) {
        PatEntry *en = &pat->entries.data[i];
        if (en->rest) {
            Node *rest = node_at(p, N_REST, line, col);
            rest->as.rest.source = clone_name(p, base);
            rest->as.rest.object = pat->object;
            rest->as.rest.iter = !pat->object;
            rest->as.rest.from = index;
            rest->as.rest.keys = taken;
            if (!en->target->isName)
                parse_error(cur(p, 0), "A rest binding must be a name; write a name after '...'");
            vec_push(*items, mk_decl(p, en->target->name, rest, isConst, line, col));
            return;
        }
        if (pat->object) {
            if (!en->key) continue;
            Node *access = mk_member(p, clone_name(p, base), en->key, line, col);
            emit_binding(p, items, en->target, access, en->def, isConst, line, col);
            vec_push(taken, en->key);
        } else {
            if (!en->target) {
                // An elided slot names nothing but still steps the iterator:
                // `[a, , c]` reads the second element and throws it away, so
                // the third slot is the third element and not the second.
                char *skip = fresh_tmp(p);
                vec_push(*items,
                         mk_decl(p, skip, mk_slot(p, base, source, index, line, col),
                                 true, line, col));
                index++;
                continue;
            }
            Node *access = mk_slot(p, base, source, index, line, col);
            emit_binding(p, items, en->target, access, en->def, isConst, line, col);
            index++;
        }
    }
}

// After `let`/`const`: a name, or a destructuring pattern with its
// initialiser. Returns N_DECL or N_DESTRUCTURE.
static Node *parse_binding(Parser *p, const Token *t, bool is_const, bool with_semi) {
    if (at_punc(p, "{") || at_punc(p, "[")) {
        Pat *pat = parse_pattern(p);
        if (!accept(p, TOK_OP, "="))
            parse_error(cur(p, 0), "A destructuring declaration needs an initializer; add '= <value>' after the pattern");
        Node *init = parse_assign(p);
        if (with_semi)
            expect_semi(p, is_const ? "const declaration" : "let declaration");
        Node *n = node(p, N_DESTRUCTURE, t);
        char *tmp = fresh_tmp(p);
        vec_push(n->as.destructure.items, mk_decl(p, tmp, init, true, t->line, t->col));
        emit_pattern(p, &n->as.destructure.items, pat,
                     mk_name(p, tmp, t->line, t->col), is_const, t->line, t->col);
        return n;
    }
    const Token *name_tok = expect(p, TOK_NAME, NULL, "a variable name");
    TypeAnn *ann = NULL;
    if (at_punc(p, ":")) {
        p->i++;
        ann = parse_type(p);
    }
    Node *init = NULL;
    if (accept(p, TOK_OP, "=")) init = parse_assign(p);
    if (with_semi)
        expect_semi(p, is_const ? "const declaration" : "let declaration");
    Node *n = node(p, N_DECL, t);
    n->as.decl.isConst = is_const;
    n->as.decl.name = arena_strdup(name_tok->text);
    n->as.decl.ann = ann;
    n->as.decl.init = init;
    return n;
}

static Node *parse_decl(Parser *p, bool with_semi) {
    const Token *t = cur(p, 0);
    bool is_const = strcmp(t->text, "const") == 0;
    p->i++;
    return parse_binding(p, t, is_const, with_semi);
}

static Node *parse_if(Parser *p) {
    const Token *t = expect(p, TOK_KW, "if", "'if'");
    expect(p, TOK_PUNC, "(", "'(' after 'if'");
    Node *cond = parse_expression(p);
    expect(p, TOK_PUNC, ")", "')' after the if condition");
    Node *then = parse_statement(p);
    Node *els = NULL;
    if (at_kw(p, "else")) {
        p->i++;
        els = parse_statement(p);
    }
    Node *n = node(p, N_IF, t);
    n->as.ifs.cond = cond;
    n->as.ifs.then = then;
    n->as.ifs.els = els;
    return n;
}

static Node *parse_while(Parser *p) {
    const Token *t = expect(p, TOK_KW, "while", "'while'");
    expect(p, TOK_PUNC, "(", "'(' after 'while'");
    Node *cond = parse_expression(p);
    expect(p, TOK_PUNC, ")", "')' after the while condition");
    Node *body = parse_statement(p);
    Node *n = node(p, N_WHILE, t);
    n->as.whileLoop.cond = cond;
    n->as.whileLoop.body = body;
    return n;
}

static Node *parse_do_while(Parser *p) {
    const Token *t = expect(p, TOK_KW, "do", "'do'");
    Node *body = parse_statement(p);
    expect(p, TOK_KW, "while", "'while' after the do body");
    expect(p, TOK_PUNC, "(", "'(' after 'while'");
    Node *cond = parse_expression(p);
    expect(p, TOK_PUNC, ")", "')' after the while condition");
    expect_semi(p, "do-while");
    Node *n = node(p, N_DO_WHILE, t);
    n->as.doWhile.body = body;
    n->as.doWhile.cond = cond;
    return n;
}

static Node *keys_of(Parser *p, Node *object, const Token *t) {
    Node *target = mk_name(p, "Object", t->line, t->col);
    Node *member = node(p, N_MEMBER, t);
    member->as.member.object = target;
    member->as.member.prop = arena_strdup("keys");
    Node *call = node(p, N_CALL, t);
    call->as.call.callee = member;
    vec_push(call->as.call.args, object);
    return call;
}

static Node *parse_for(Parser *p) {
    const Token *t = expect(p, TOK_KW, "for", "'for'");
    bool is_await = false;
    if (at_kw(p, "await")) {
        is_await = true;
        p->i++;
    }
    expect(p, TOK_PUNC, "(", "'(' after 'for'");

    if (at_kw(p, "let") || at_kw(p, "const")) {
        int save = p->i;
        bool is_const = strcmp(cur(p, 0)->text, "const") == 0;
        p->i++;
        if (at_punc(p, "{") || at_punc(p, "[")) {
            Pat *pat = parse_pattern(p);
            if (!at_kw(p, "of")) {
                p->i = save;
            } else {
                p->i++;
                Node *iter = parse_expression(p);
                expect(p, TOK_PUNC, ")", "')' after the for-of iterable");
                Node *body = parse_statement(p);
                char *tmp = fresh_tmp(p);
                Node *n = node(p, N_FOR_OF, t);
                n->as.forOf.isConst = is_const;
                n->as.forOf.isAwait = is_await;
                n->as.forOf.name = arena_strdup(tmp);
                n->as.forOf.iter = iter;
                // The loop variable is a hidden name; the pattern is bound
                // from it at the top of each iteration.
                Node *dest = node(p, N_DESTRUCTURE, t);
                emit_pattern(p, &dest->as.destructure.items, pat,
                             mk_name(p, tmp, t->line, t->col), is_const, t->line,
                             t->col);
                Node *block = node(p, N_BLOCK, t);
                vec_push(block->as.block.items, dest);
                vec_push(block->as.block.items, body);
                n->as.forOf.body = block;
                return n;
            }
        } else {
            const Token *name_tok = expect(p, TOK_NAME, NULL, "a variable name");
            TypeAnn *ann = NULL;
            if (at_punc(p, ":")) {
                p->i++;
                ann = parse_type(p);
            }
            if (at_kw(p, "of") || at_kw(p, "in")) {
                // `for (k in o)` walks the object's own keys, which is what
                // Object.keys gives: it is the for-of over that array.
                bool is_in = at_kw(p, "in");
                p->i++;
                Node *iter = parse_expression(p);
                if (is_in) iter = keys_of(p, iter, t);
                expect(p, TOK_PUNC, ")", "')' after the for-of iterable");
                Node *body = parse_statement(p);
                Node *n = node(p, N_FOR_OF, t);
                n->as.forOf.isConst = is_const;
                n->as.forOf.isAwait = is_await;
                n->as.forOf.name = arena_strdup(name_tok->text);
                n->as.forOf.ann = ann;
                n->as.forOf.iter = iter;
                n->as.forOf.body = body;
                return n;
            }
            p->i = save;
        }
    }
    if (is_await) parse_error(t, "'for await' requires the for-of form; write 'for await (x of iterable)'");

    Node *init = NULL;
    if (at_punc(p, ";")) {
        p->i++;
    } else if (at_kw(p, "let") || at_kw(p, "const")) {
        init = parse_decl(p, false);
        expect(p, TOK_PUNC, ";", "';' after the for initializer");
    } else {
        const Token *start = cur(p, 0);
        Node *expr = parse_expression(p);
        expect(p, TOK_PUNC, ";", "';' after the for initializer");
        init = node(p, N_EXPR_STMT, start);
        init->as.exprStmt.expr = expr;
    }

    Node *cond = at_punc(p, ";") ? NULL : parse_expression(p);
    expect(p, TOK_PUNC, ";", "';' after the for condition");
    Node *update = at_punc(p, ")") ? NULL : parse_expression(p);
    expect(p, TOK_PUNC, ")", "')' after the for update");
    Node *body = parse_statement(p);
    Node *n = node(p, N_FOR, t);
    n->as.forLoop.init = init;
    n->as.forLoop.cond = cond;
    n->as.forLoop.update = update;
    n->as.forLoop.body = body;
    return n;
}

static Node *parse_return(Parser *p) {
    const Token *t = expect(p, TOK_KW, "return", "'return'");
    Node *arg = at_punc(p, ";") ? NULL : parse_expression(p);
    expect_semi(p, "'return'");
    Node *n = node(p, N_RETURN, t);
    n->as.ret.arg = arg;
    return n;
}

static Node *parse_throw(Parser *p) {
    const Token *t = expect(p, TOK_KW, "throw", "'throw'");
    Node *n = node(p, N_THROW, t);
    n->as.throwStmt.arg = parse_expression(p);
    expect_semi(p, "'throw'");
    return n;
}

static Node *parse_try(Parser *p) {
    const Token *t = expect(p, TOK_KW, "try", "'try'");
    Node *n = node(p, N_TRY, t);
    n->as.tryStmt.body = parse_block(p);
    if (at_kw(p, "catch")) {
        p->i++;
        if (at_punc(p, "(")) {
            p->i++;
            n->as.tryStmt.param =
                arena_strdup(expect(p, TOK_NAME, NULL, "a catch parameter")->text);
            expect(p, TOK_PUNC, ")", "')'");
        }
        n->as.tryStmt.handler = parse_block(p);
    }
    if (at_kw(p, "finally")) {
        p->i++;
        n->as.tryStmt.finalizer = parse_block(p);
    }
    if (!n->as.tryStmt.handler && !n->as.tryStmt.finalizer)
        parse_error(cur(p, 0), "'try' must be followed by 'catch' or 'finally'; add a 'catch' or 'finally' block");
    return n;
}

// `defer { ... }` or `defer expr;`: the statement runs when its block exits.
// `defer` is contextual, like the class modifiers: it is a statement only at
// the start of a statement.
static Node *parse_defer(Parser *p) {
    const Token *t = cur(p, 0);
    p->i++;
    Node *n = node(p, N_DEFER, t);
    if (at_punc(p, "{")) {
        n->as.deferStmt.body = parse_block(p);
    } else {
        Node *expr = parse_expression(p);
        expect_semi(p, "'defer'");
        Node *st = node(p, N_EXPR_STMT, t);
        st->as.exprStmt.expr = expr;
        n->as.deferStmt.body = st;
    }
    return n;
}

// ---- parameter patterns --------------------------------------------------
//
// A parameter written as a pattern -- `fn f({ x, y }: Point)`,
// `rows.map(({ id }) => id)` -- is desugared into what every other binding
// position already does: the parameter keeps a hidden name, and the pattern
// becomes the declarations `parse_binding` emits for `const { x } = value`,
// prepended to the body once it has been parsed. An arrow whose body is an
// expression is already wrapped into a block by `parse_arrow_body`, so both
// forms take one path, and neither the checker nor the emitter sees a node it
// did not already handle.
//
// The hidden name comes from the same `$d` counter as a declaration's temporary,
// and `$` cannot appear in a user identifier, so it cannot shadow or collide.

typedef struct {
    Pat *pat;
    char *name; // the hidden parameter the pattern reads
    int line;
    int col;
} PendingPat;
VEC_DECL(PendingPatVec, PendingPat);

static Param *new_param(void) {
    Param *param = (Param *)arena_alloc(sizeof(Param));
    memset(param, 0, sizeof *param);
    return param;
}

// One parameter: a name, or a pattern, each with the optional marker, the
// annotation and the default that the position allows.
static Param *parse_param(Parser *p, FnNode *fn, PendingPatVec *pending) {
    const Token *pt = cur(p, 0);
    Param *param = new_param();
    param->rest = accept(p, TOK_OP, "...") != NULL;
    bool pattern = at_punc(p, "{") || at_punc(p, "[");
    if (param->rest && pattern)
        parse_error(pt, "A rest parameter must be a name, not a pattern; write a name, as in '...args'");
    if (pattern) {
        Pat *pat = parse_pattern(p);
        if (at_punc(p, "?"))
            parse_error(
                cur(p, 0),
                "A destructuring parameter is not optional: give the pattern a default instead");
        if (at_punc(p, ":")) {
            p->i++;
            param->ann = parse_type(p);
        }
        if (accept(p, TOK_OP, "=")) param->def = parse_assign(p);
        param->name = fresh_tmp(p);
        param->display = pat->object ? "{...}" : "[...]";
        param->line = pt->line;
        param->col = pt->col;
        vec_push(fn->params, param);
        PendingPat pp = {pat, param->name, pt->line, pt->col};
        vec_push(*pending, pp);
        return param;
    }
    param->name = arena_strdup(expect(p, TOK_NAME, NULL, "a parameter name")->text);
    param->optional = accept(p, TOK_PUNC, "?") != NULL;
    if (at_punc(p, ":")) {
        p->i++;
        param->ann = parse_type(p);
    }
    if (accept(p, TOK_OP, "=")) param->def = parse_assign(p);
    param->line = pt->line;
    param->col = pt->col;
    vec_push(fn->params, param);
    return param;
}

// The bindings a pattern parameter makes, at the top of the body, in the order
// they were written. A pattern is bound with `let` semantics, not `const`: a
// parameter can be reassigned, and so can a name destructured out of one.
static void bind_param_patterns(Parser *p, FnNode *fn, PendingPatVec *pending) {
    if (!pending->len) return;
    if (!fn->body) {
        Token at;
        memset(&at, 0, sizeof at);
        at.line = pending->data[0].line;
        at.col = pending->data[0].col;
        parse_error(&at, "A parameter pattern needs a body to bind in; add a block body to the function");
    }
    NodeVec *items = &fn->body->as.block.items;
    int n = pending->len;
    // A derived constructor must reach `super(...)` before it touches the
    // instance, and the resolver refuses a `super(...)` that is not the first
    // statement. The bindings read only the parameters, so they are safe after
    // it, and there they go when the body already starts with the call.
    int at = 0;
    if (items->len && items->data[0]->kind == N_EXPR_STMT &&
        items->data[0]->as.exprStmt.expr &&
        items->data[0]->as.exprStmt.expr->kind == N_SUPER_CALL)
        at = 1;
    for (int k = 0; k < n; k++) vec_push(*items, NULL);
    memmove(items->data + at + n, items->data + at,
            (size_t)(items->len - n - at) * sizeof(Node *));
    for (int k = 0; k < n; k++) {
        PendingPat *pp = &pending->data[k];
        Node *d = node_at(p, N_DESTRUCTURE, pp->line, pp->col);
        emit_pattern(p, &d->as.destructure.items, pp->pat,
                     mk_name(p, pp->name, pp->line, pp->col), false, pp->line, pp->col);
        items->data[at + k] = d;
    }
}

// ---- the extern surface --------------------------------------------------
//
// `extern "m" fn cos(x: f64): f64;` declares a C function this program calls.
// The string is the library the linker is given as `-l<name>`; "c" is the C
// library itself and is already linked. `extern load "libdave.so.1"` instead
// binds the symbol on the first call through dlopen, so a machine that never
// calls it never needs the library.
//
// The signature is written in C types, not Tandem ones: i8..u64, f32, f64,
// bool, cstring, ptr and void. They describe the machine representation, and
// the call site converts a Tandem value into it (see docs/ffi.md).

static bool at_c_type_keyword(Parser *p) {
    const Token *t = cur(p, 0);
    if (t->type != TOK_NAME && t->type != TOK_KW) return false;
    static const char *const NAMES[] = {
        "void", "bool", "i8", "u8", "i16", "u16", "i32", "u32",
        "i64", "u64", "f32", "f64", "cstring", "ptr", NULL,
    };
    for (int i = 0; NAMES[i]; i++)
        if (strcmp(t->text, NAMES[i]) == 0) return true;
    return false;
}

static CType *parse_c_type(Parser *p) {
    const Token *t = cur(p, 0);
    if (!at_c_type_keyword(p))
        parse_error(t,
                    "Expected a C type but found %s; an extern signature is "
                    "written in C types: void, bool, i8 u8 i16 u16 i32 u32 i64 "
                    "u64, f32 f64, cstring, ptr",
                    tok_desc(t));
    CTypeKind k = CT_VOID;
    if (strcmp(t->text, "void") == 0) k = CT_VOID;
    else if (strcmp(t->text, "bool") == 0) k = CT_BOOL;
    else if (strcmp(t->text, "i8") == 0) k = CT_I8;
    else if (strcmp(t->text, "u8") == 0) k = CT_U8;
    else if (strcmp(t->text, "i16") == 0) k = CT_I16;
    else if (strcmp(t->text, "u16") == 0) k = CT_U16;
    else if (strcmp(t->text, "i32") == 0) k = CT_I32;
    else if (strcmp(t->text, "u32") == 0) k = CT_U32;
    else if (strcmp(t->text, "i64") == 0) k = CT_I64;
    else if (strcmp(t->text, "u64") == 0) k = CT_U64;
    else if (strcmp(t->text, "f32") == 0) k = CT_F32;
    else if (strcmp(t->text, "f64") == 0) k = CT_F64;
    else if (strcmp(t->text, "cstring") == 0) k = CT_CSTRING;
    else if (strcmp(t->text, "ptr") == 0) k = CT_PTR;
    p->i++;
    CType *ct = (CType *)arena_alloc(sizeof(CType));
    ct->k = k;
    return ct;
}

// The Tandem annotation a call site checks against, for one C type.
static TypeAnn *c_type_ann(Parser *p, CType *ct, const Token *t) {
    TypeAnn *ann = ann_node(p, ANN_PRIM, t);
    switch (ct->k) {
        case CT_VOID: ann->as.prim = PRIM_VOID; break;
        case CT_BOOL: ann->as.prim = PRIM_BOOLEAN; break;
        case CT_CSTRING: ann->as.prim = PRIM_CSTRING; break;
        case CT_PTR: ann->as.prim = PRIM_PTR; break;
        case CT_I8: ann->as.prim = PRIM_I8; break;
        case CT_U8: ann->as.prim = PRIM_U8; break;
        case CT_I16: ann->as.prim = PRIM_I16; break;
        case CT_U16: ann->as.prim = PRIM_U16; break;
        case CT_I32: ann->as.prim = PRIM_I32; break;
        case CT_U32: ann->as.prim = PRIM_U32; break;
        case CT_I64: ann->as.prim = PRIM_I64; break;
        case CT_U64: ann->as.prim = PRIM_U64; break;
        default: ann->as.prim = PRIM_F64; break;
    }
    return ann;
}

static bool is_extern_decl_start(Parser *p) {
    if (!at_name(p, "extern")) return false;
    if (is_at(p, 1, TOK_STR, NULL)) return true;
    if (is_at(p, 1, TOK_NAME, "module")) return true;
    return is_at(p, 1, TOK_NAME, "load") && is_at(p, 2, TOK_STR, NULL);
}

// `extern module greet from "./libgreet.so" { fn add(a: i32, b: i32): i32; }`
//
// A C-ABI module's declared interface (docs/c-abi-modules.md). The functions
// are written in Tandem annotations and lowered to body-less extern FnNodes
// that remember the module, so calls are statically typed and go through the
// C-ABI loader rather than a plain `extern` symbol.
static Node *parse_extern_module(Parser *p, bool exported) {
    const Token *t = cur(p, 0);
    p->i++; // `extern`
    p->i++; // `module`
    const Token *name = expect(p, TOK_NAME, NULL, "a module name");
    if (!at_name(p, "from"))
        parse_error(cur(p, 0), "Expected 'from' after the module name, then the library path");
    p->i++;
    const Token *path = expect(p, TOK_STR, NULL, "a library path string");
    ExternModule *m = (ExternModule *)arena_alloc(sizeof(ExternModule));
    memset(m, 0, sizeof *m);
    m->name = arena_strdup(name->text);
    m->path = arena_strdup(path->text);
    m->line = t->line;
    m->col = t->col;
    m->isCAbi = true;
    expect(p, TOK_PUNC, "{", "'{'");
    int cap = 0;
    while (!at_punc(p, "}")) {
        if (at_punc(p, ";")) {
            p->i++;
            continue;
        }
        const Token *ft = cur(p, 0);
        expect(p, TOK_KW, "fn", "'fn' inside an extern module block");
        const Token *fname = expect(p, TOK_NAME, NULL, "a function name");
        FnNode *fn = fn_node(p, ft, arena_strdup(fname->text), false, false, true, false);
        fn->isExtern = true;
        fn->externLazy = true;
        fn->cabi = m;
        fn->line = ft->line;
        fn->col = ft->col;
        expect(p, TOK_PUNC, "(", "'('");
        while (!at_punc(p, ")")) {
            const Token *pn = expect(p, TOK_NAME, NULL, "a parameter name");
            expect(p, TOK_PUNC, ":", "':' after the parameter name");
            TypeAnn *ann = parse_type(p);
            Param *param = (Param *)arena_alloc(sizeof(Param));
            memset(param, 0, sizeof *param);
            param->name = arena_strdup(pn->text);
            param->ann = ann;
            param->line = pn->line;
            param->col = pn->col;
            vec_push(fn->params, param);
            if (at_punc(p, ",")) {
                p->i++;
                continue;
            }
            break;
        }
        expect(p, TOK_PUNC, ")", "')'");
        if (!at_punc(p, ":"))
            parse_error(cur(p, 0),
                        "Declared function '%s' needs a return type annotation: it is part "
                        "of the module's interface",
                        fn->name);
        p->i++;
        fn->ret = parse_type(p);
        expect_semi(p, "a declared function");
        if (m->nfns == cap) {
            cap = cap ? cap * 2 : 4;
            m->fns = (FnNode **)realloc(m->fns, (size_t)cap * sizeof(FnNode *));
        }
        m->fns[m->nfns++] = fn;
    }
    p->i++; // `}`
    Node *n = node(p, N_EXTERN_MODULE, t);
    n->as.externModule.mod = m;
    n->as.externModule.exported = exported;
    return n;
}

static Node *parse_extern_decl(Parser *p, bool exported) {
    const Token *t = cur(p, 0);
    if (is_at(p, 1, TOK_NAME, "module")) return parse_extern_module(p, exported);
    p->i++; // `extern`
    bool lazy = false;
    if (at_name(p, "load")) {
        lazy = true;
        p->i++;
    }
    const Token *lib = expect(p, TOK_STR, NULL, "a library name string");
    expect(p, TOK_KW, "fn", "'fn' after the library name");
    const Token *name_tok = expect(p, TOK_NAME, NULL, "a function name");
    FnNode *fn = fn_node(p, t, name_tok->text, false, false, true, false);
    fn->isExtern = true;
    fn->externLazy = lazy;
    fn->externLib = arena_strdup(lib->text);
    fn->ret = NULL;
    expect(p, TOK_PUNC, "(", "'('");
    while (!at_punc(p, ")")) {
        const Token *pname = expect(p, TOK_NAME, NULL, "a parameter name");
        expect(p, TOK_PUNC, ":", "':' after the parameter name");
        CType *ct = parse_c_type(p);
        Param *param = (Param *)arena_alloc(sizeof(Param));
        memset(param, 0, sizeof *param);
        param->name = arena_strdup(pname->text);
        param->ann = c_type_ann(p, ct, pname);
        param->line = pname->line;
        param->col = pname->col;
        if (ct->k == CT_VOID)
            parse_error(pname, "'void' is not a parameter type: leave the parameter off");
        vec_push(fn->params, param);
        vec_push(fn->cParams, ct);
        if (at_punc(p, ",")) {
            p->i++;
            continue;
        }
        break;
    }
    expect(p, TOK_PUNC, ")", "')'");
    if (at_punc(p, ":")) {
        p->i++;
        fn->cRet = parse_c_type(p);
        fn->ret = c_type_ann(p, fn->cRet, t);
    } else {
        CType *voidret = (CType *)arena_alloc(sizeof(CType));
        voidret->k = CT_VOID;
        fn->cRet = voidret;
        fn->ret = c_type_ann(p, voidret, t);
    }
    expect_semi(p, "an extern declaration");
    Node *n = node(p, N_EXTERN_DECL, t);
    n->as.externDecl.fn = fn;
    n->as.externDecl.exported = exported;
    return n;
}

// `unsafe { ... }`: the only place a C function may be called. The block is an
// ordinary block at run time; the analyser refuses an extern call outside one.
static Node *parse_unsafe(Parser *p) {
    p->i++; // `unsafe`
    if (!at_punc(p, "{"))
        parse_error(cur(p, 0), "Expected '{' after 'unsafe' but found %s; write 'unsafe { ... }'",
                    tok_desc(cur(p, 0)));
    Node *b = parse_block(p);
    b->unsafeBlock = true;
    return b;
}

static Node *parse_fn_decl(Parser *p, bool exported, bool is_default) {
    const Token *t = cur(p, 0);
    bool is_async = accept(p, TOK_KW, "async") != NULL;
    expect(p, TOK_KW, "fn", "'fn'");
    bool is_gen = accept(p, TOK_OP, "*") != NULL;
    char *name = NULL;
    if (cur(p, 0)->type == TOK_NAME) {
        name = arena_strdup(cur(p, 0)->text);
        p->i++;
    } else if (!is_default) {
        parse_error(cur(p, 0), "Expected a function name but found %s; name the function",
                    tok_desc(cur(p, 0)));
    }
    FnNode *fn = fn_node(p, t, name, is_async, is_gen, true, false);
    parse_generic_params(p, &fn->tparams);
    PendingPatVec pending = {NULL, 0, 0};
    expect(p, TOK_PUNC, "(", "'('");
    while (!at_punc(p, ")")) {
        parse_param(p, fn, &pending);
        if (at_punc(p, ",")) {
            p->i++;
            continue;
        }
        break;
    }
    expect(p, TOK_PUNC, ")", "')'");
    if (at_punc(p, ":")) {
        p->i++;
        fn->ret = parse_type(p);
    }
    fn->body = parse_block(p);
    bind_param_patterns(p, fn, &pending);
    Node *n = node(p, N_FN_DECL, t);
    n->as.fnDecl.fn = fn;
    n->as.fnDecl.exported = exported;
    n->as.fnDecl.isDefault = is_default;
    return n;
}

// ---- classes and interfaces ----------------------------------------------

static char *parse_qualified_name(Parser *p) {
    const Token *first = expect(p, TOK_NAME, NULL, "a name");
    if (!at_punc(p, ".")) return arena_strdup(first->text);
    size_t cap = first->len + 16;
    char *out = (char *)arena_alloc(cap);
    size_t len = first->len;
    memcpy(out, first->text, len);
    while (at_punc(p, ".")) {
        p->i++;
        const Token *part = expect(p, TOK_NAME, NULL, "a name");
        if (len + 1 + part->len + 1 > cap) {
            size_t next_cap = cap * 2;
            while (next_cap < len + 1 + part->len + 1) next_cap *= 2;
            char *next = (char *)arena_alloc(next_cap);
            memcpy(next, out, len);
            out = next;
            cap = next_cap;
        }
        out[len++] = '.';
        memcpy(out + len, part->text, part->len);
        len += part->len;
    }
    out[len] = 0;
    return out;
}

// `<T, U extends V>`: generic type parameters, after a function, class or
// interface name.
static void parse_generic_params(Parser *p, TypeParamVec *out) {
    if (!at_op(p, "<")) return;
    p->i++;
    for (;;) {
        const Token *t = expect(p, TOK_NAME, NULL, "a type parameter name");
        TypeParam *tp = (TypeParam *)arena_alloc(sizeof(TypeParam));
        memset(tp, 0, sizeof *tp);
        tp->name = arena_strdup(t->text);
        tp->line = t->line;
        tp->col = t->col;
        if (at_name(p, "extends")) {
            p->i++;
            tp->constraint = parse_type(p);
        }
        vec_push(*out, tp);
        if (at_punc(p, ",")) {
            p->i++;
            continue;
        }
        break;
    }
    expect(p, TOK_OP, ">", "'>'");
}

// `<number, string>`: type arguments of a generic class or interface.
static void parse_type_args(Parser *p, TypeAnnVec *out) {
    if (!at_op(p, "<")) return;
    p->i++;
    for (;;) {
        vec_push(*out, parse_type(p));
        if (at_punc(p, ",")) {
            p->i++;
            continue;
        }
        break;
    }
    expect(p, TOK_OP, ">", "'>'");
}

static bool name_is(const char *name, const char *word) {
    return name && strcmp(name, word) == 0;
}

// Can a class member start at `offset`? Modifiers are contextual: `private`
// is a modifier only when a member follows it, and `async` or `*` may come
// after another modifier (`private async m()`, `static *gen()`).
static bool member_follows(Parser *p, int offset) {
    const Token *t = cur(p, offset);
    if (t->type == TOK_NAME) return true;
    if (t->type == TOK_KW && strcmp(t->text, "async") == 0) return true;
    if (t->type == TOK_OP && strcmp(t->text, "*") == 0) return true;
    return false;
}

static void parse_class_member(Parser *p, ClassDecl *cls) {
    const Token *t = cur(p, 0);
    bool is_static = false, is_abstract = false, is_async = false, is_gen = false;
    int kind = 0; // 0 method, 1 getter, 2 setter
    Access access = ACCESS_PUBLIC;

    // `static`, `abstract`, `private`, `public`, `protected`, `get` and `set`
    // are contextual: they only act as modifiers when a member name follows.
    // They may appear in any order.
    for (;;) {
        if (at_name(p, "private") && member_follows(p, 1)) {
            access = ACCESS_PRIVATE;
            p->i++;
            continue;
        }
        if (at_name(p, "public") && member_follows(p, 1)) {
            access = ACCESS_PUBLIC;
            p->i++;
            continue;
        }
        if (at_name(p, "protected") && member_follows(p, 1)) {
            access = ACCESS_PROTECTED;
            p->i++;
            continue;
        }
        if (at_name(p, "static") && member_follows(p, 1)) {
            is_static = true;
            p->i++;
            continue;
        }
        if (at_name(p, "abstract") && member_follows(p, 1)) {
            is_abstract = true;
            p->i++;
            continue;
        }
        if (at_kw(p, "async") && member_follows(p, 1)) {
            is_async = true;
            p->i++;
            continue;
        }
        if (at_op(p, "*") && member_follows(p, 1)) {
            is_gen = true;
            p->i++;
            continue;
        }
        // `get name(...)` is a getter and `set name(...)` a setter; `get(k)`
        // and `set(k)` are ordinary methods with that name. An accessor's
        // parameter list is an ordinary one: a receiver first, then for a
        // setter the value.
        if (kind == 0 && !is_gen && (at_name(p, "get") || at_name(p, "set")) &&
            cur(p, 1)->type == TOK_NAME && is_at(p, 2, TOK_PUNC, "(")) {
            kind = at_name(p, "get") ? 1 : 2;
            p->i++;
            continue;
        }
        break;
    }

    const Token *name_tok = expect_prop_name(p);
    char *name = arena_strdup(name_tok->text);

    if (at_punc(p, "(") || at_op(p, "<")) {
        bool is_ctor = name_is(name, "constructor") && !is_static && kind == 0;
        if (is_ctor && (is_abstract || is_gen))
            parse_error(name_tok, "A constructor cannot be %s; use a regular method instead",
                        is_abstract ? "abstract" : "a generator");
        FnNode *fn = fn_node(p, t, name, is_async, is_gen, false, false);
        parse_generic_params(p, &fn->tparams);
        PendingPatVec pending = {NULL, 0, 0};
        fn->owner = cls;
        fn->isStatic = is_static;
        fn->isAbstract = is_abstract;
        fn->isCtor = is_ctor;
        fn->isGetter = kind == 1;
        fn->isSetter = kind == 2;
        fn->access = access;
        expect(p, TOK_PUNC, "(", "'('");
        while (!at_punc(p, ")")) {
            parse_param(p, fn, &pending);
            if (at_punc(p, ",")) {
                p->i++;
                continue;
            }
            break;
        }
        expect(p, TOK_PUNC, ")", "')'");
        if (at_punc(p, ":")) {
            p->i++;
            fn->ret = parse_type(p);
        }
        if (is_abstract) {
            if (at_punc(p, "{")) parse_error(cur(p, 0), "An abstract method has no body; remove the body of an abstract method");
            expect_semi(p, "an abstract method");
            fn->body = NULL;
        } else {
            fn->body = parse_block(p);
        }
        bind_param_patterns(p, fn, &pending);
        if (is_ctor) {
            if (cls->ctor) parse_error(name_tok, "Class '%s' has more than one constructor; merge the constructors into one", cls->name);
            cls->ctor = fn;
        }
        vec_push(cls->methods, fn);
        return;
    }

    if (kind != 0) parse_error(name_tok, "'%s' must be a method; add '(...)' to make it a method", name);
    if (is_abstract) parse_error(name_tok, "A field cannot be abstract; give the field a value, or make it an abstract method");
    if (is_async || is_gen) parse_error(name_tok, "A field cannot be async or a generator; make it a method, or remove 'async'/'*'");

    ClassField *field = (ClassField *)arena_alloc(sizeof(ClassField));
    memset(field, 0, sizeof *field);
    field->name = name;
    field->isStatic = is_static;
    field->access = access;
    field->line = t->line;
    field->col = t->col;
    field->optional = accept(p, TOK_PUNC, "?") != NULL;
    if (at_punc(p, ":")) {
        p->i++;
        field->ann = parse_type(p);
    }
    if (accept(p, TOK_OP, "=")) field->init = parse_assign(p);
    expect_semi(p, "a field declaration");
    if (is_static)
        vec_push(cls->statics, field);
    else
        vec_push(cls->fields, field);
}

static Node *parse_class_decl(Parser *p, bool exported, bool is_default) {
    const Token *t = cur(p, 0);
    bool is_abstract = at_name(p, "abstract");
    if (is_abstract) p->i++;
    expect(p, TOK_KW, "class", "'class'");

    ClassDecl *cls = (ClassDecl *)arena_alloc(sizeof(ClassDecl));
    memset(cls, 0, sizeof *cls);
    cls->line = t->line;
    cls->col = t->col;
    cls->mod = p->mod;
    cls->isAbstract = is_abstract;
    cls->name = cur(p, 0)->type == TOK_NAME ? arena_strdup(cur(p, 0)->text)
                                             : arena_strdup("<default>");
    if (cur(p, 0)->type == TOK_NAME || is_default) {
        if (cur(p, 0)->type == TOK_NAME) p->i++;
    } else {
        parse_error(cur(p, 0), "Expected a class name but found %s; name the class",
                    tok_desc(cur(p, 0)));
    }
    parse_generic_params(p, &cls->tparams);

    if (at_name(p, "extends")) {
        p->i++;
        cls->parentName = parse_qualified_name(p);
        parse_type_args(p, &cls->parentTargs);
    }
    if (at_name(p, "implements")) {
        p->i++;
        for (;;) {
            vec_push(cls->ifaceNames, parse_qualified_name(p));
            TypeAnnVec targs = {NULL, 0, 0};
            parse_type_args(p, &targs);
            vec_push(cls->ifaceTargs, targs);
            if (at_punc(p, ",")) {
                p->i++;
                continue;
            }
            break;
        }
    }

    const Token *open = expect(p, TOK_PUNC, "{", "'{' to open the class body");
    while (!at_punc(p, "}")) {
        if (cur(p, 0)->type == TOK_EOF)
            parse_error(open, "Expected '}' to close this class; add '}' to close the class body");
        parse_class_member(p, cls);
    }
    expect(p, TOK_PUNC, "}", "'}'");

    Node *n = node(p, N_CLASS_DECL, t);
    n->as.classDecl.cls = cls;
    n->as.classDecl.exported = exported;
    n->as.classDecl.isDefault = is_default;
    return n;
}

static bool is_enum_decl_start(Parser *p) {
    return at_name(p, "enum") && cur(p, 1)->type == TOK_NAME &&
           is_at(p, 2, TOK_PUNC, "{");
}

// `enum Color { Red, Green = 5, Blue }` declares a nominal numeric type and
// the table for it. A member without a value is one past the previous one; a
// value must be an integer literal. The table maps names to numbers and every
// number back to its name, which is what turns an enum value into its name.
static Node *parse_enum_decl(Parser *p, bool exported) {
    const Token *t = &p->toks[p->i++]; // `enum`
    const Token *name = expect(p, TOK_NAME, NULL, "an enum name");
    EnumDecl *decl = (EnumDecl *)arena_alloc(sizeof(EnumDecl));
    memset(decl, 0, sizeof *decl);
    decl->name = arena_strdup(name->text);
    decl->line = t->line;
    decl->col = t->col;
    decl->mod = p->mod;
    expect(p, TOK_PUNC, "{", "'{' to open the enum body");
    int next = 0;
    while (!at_punc(p, "}")) {
        const Token *member = expect(p, TOK_NAME, NULL, "a member name");
        if (member->type != TOK_NAME) break;
        for (int i = 0; i < decl->members.len; i++) {
            if (strcmp(decl->members.data[i], member->text) == 0)
                parse_error(member, "Enum '%s' has more than one member '%s'; rename one of them",
                            decl->name, member->text);
        }
        int value = next;
        if (at_op(p, "=")) {
            p->i++;
            bool negative = accept(p, TOK_OP, "-") != NULL;
            const Token *lit = expect(p, TOK_NUM, NULL, "an integer member value");
            double d = lit->num;
            if (!isfinite(d) || d < -2147483648.0 || d > 2147483647.0 ||
                d != (double)(long long)d)
                parse_error(lit, "Enum member values must be 32-bit integers; write a whole number in -2147483648 to 2147483647");
            value = (int)(negative ? -d : d);
        }
        vec_push(decl->members, arena_strdup(member->text));
        vec_push(decl->values, value);
        next = value + 1;
        if (at_punc(p, ",")) {
            p->i++;
            continue;
        }
        break;
    }
    expect(p, TOK_PUNC, "}", "'}'");
    accept(p, TOK_PUNC, ";");

    Node *table = node(p, N_OBJECT, t);
    for (int i = 0; i < decl->members.len; i++) {
        Node *v = node(p, N_NUM, t);
        v->as.num.value = (double)decl->values.data[i];
        v->t = T_f64;
        vec_push(table->as.objectLit.keys, decl->members.data[i]);
        vec_push(table->as.objectLit.values, v);
    }
    for (int i = 0; i < decl->members.len; i++) {
        Node *v = node(p, N_STR, t);
        v->as.str.value = decl->members.data[i];
        v->as.str.len = strlen(decl->members.data[i]);
        v->t = T_string;
        vec_push(table->as.objectLit.keys,
                 str_fmt("%d", decl->values.data[i]));
        vec_push(table->as.objectLit.values, v);
    }

    TypeAnn *ann = (TypeAnn *)arena_alloc(sizeof(TypeAnn));
    memset(ann, 0, sizeof *ann);
    ann->kind = ANN_ENUM;
    ann->line = t->line;
    ann->col = t->col;
    ann->as.en.decl = decl;

    Node *n = node(p, N_DECL, t);
    n->as.decl.isConst = true;
    n->as.decl.exported = exported;
    n->as.decl.name = decl->name;
    n->as.decl.ann = ann;
    n->as.decl.init = table;
    n->as.decl.enumTable = true;
    return n;
}

static bool is_type_alias_start(Parser *p) {
    return at_name(p, "type") && cur(p, 1)->type == TOK_NAME &&
           (is_at(p, 2, TOK_OP, "=") || is_at(p, 2, TOK_OP, "<"));
}

// `type Id = string | number;` names an annotation. The name is erased: a use
// is a use of what it names, but diagnostics keep the alias name.
static Node *parse_type_alias(Parser *p, bool exported) {
    const Token *t = &p->toks[p->i++]; // `type`
    const Token *name = expect(p, TOK_NAME, NULL, "a type alias name");
    TypeAlias *alias = (TypeAlias *)arena_alloc(sizeof(TypeAlias));
    memset(alias, 0, sizeof *alias);
    alias->name = arena_strdup(name->text);
    alias->line = t->line;
    alias->col = t->col;
    alias->mod = p->mod;
    alias->scope = p->mod->scope;
    alias->exported = exported;
    parse_generic_params(p, &alias->tparams);
    expect(p, TOK_OP, "=", "'=' in a type alias");
    alias->ann = parse_type(p);
    expect_semi(p, "a type alias");
    for (int i = 0; i < p->mod->aliases.len; i++) {
        if (strcmp(p->mod->aliases.data[i]->name, alias->name) == 0) {
            if (p->mod->aliases.data[i]->line != alias->line ||
                p->mod->aliases.data[i]->col != alias->col)
                parse_error(name, "Type alias '%s' is declared more than once; rename one of them",
                            alias->name);
        }
    }
    vec_push(p->mod->aliases, alias);
    Node *n = node(p, N_TYPE_ALIAS, t);
    n->as.typeAlias.alias = alias;
    n->as.typeAlias.exported = exported;
    return n;
}

static Node *parse_iface_decl(Parser *p, bool exported) {
    const Token *t = cur(p, 0);
    p->i++; // `interface`
    IfaceDecl *iface = (IfaceDecl *)arena_alloc(sizeof(IfaceDecl));
    memset(iface, 0, sizeof *iface);
    iface->line = t->line;
    iface->col = t->col;
    iface->mod = p->mod;
    iface->name = arena_strdup(expect(p, TOK_NAME, NULL, "an interface name")->text);
    parse_generic_params(p, &iface->tparams);

    const Token *open = expect(p, TOK_PUNC, "{", "'{' to open the interface body");
    while (!at_punc(p, "}")) {
        if (cur(p, 0)->type == TOK_EOF)
            parse_error(open, "Expected '}' to close this interface; add '}' to close the interface body");
        const Token *mt = cur(p, 0);
        IfaceMember *member = (IfaceMember *)arena_alloc(sizeof(IfaceMember));
        memset(member, 0, sizeof *member);
        member->line = mt->line;
        member->col = mt->col;
        member->name = arena_strdup(expect_prop_name(p)->text);
        member->optional = accept(p, TOK_PUNC, "?") != NULL;
        if (at_punc(p, "(")) {
            member->isMethod = true;
            p->i++;
            while (!at_punc(p, ")")) {
                const Token *pt = cur(p, 0);
                Param *param = (Param *)arena_alloc(sizeof(Param));
                memset(param, 0, sizeof *param);
                param->rest = accept(p, TOK_OP, "...") != NULL;
                param->optional = accept(p, TOK_PUNC, "?") != NULL;
                if (cur(p, 0)->type == TOK_NAME && is_at(p, 1, TOK_PUNC, ":")) {
                    param->name = arena_strdup(cur(p, 0)->text);
                    p->i += 2;
                } else {
                    param->name = arena_strdup("");
                }
                param->ann = parse_type(p);
                param->line = pt->line;
                param->col = pt->col;
                vec_push(member->params, param);
                if (at_punc(p, ",")) {
                    p->i++;
                    continue;
                }
                break;
            }
            expect(p, TOK_PUNC, ")", "')'");
            if (at_punc(p, ":")) {
                p->i++;
                member->ret = parse_type(p);
            }
        } else {
            member->isMethod = false;
            if (at_punc(p, ":")) {
                p->i++;
                member->ann = parse_type(p);
            }
        }
        expect_semi(p, "an interface member");
        vec_push(iface->members, member);
    }
    expect(p, TOK_PUNC, "}", "'}'");

    Node *n = node(p, N_IFACE_DECL, t);
    n->as.ifaceDecl.iface = iface;
    n->as.ifaceDecl.exported = exported;
    return n;
}

// ---- types ---------------------------------------------------------------

static TypeAnn *ann_node(Parser *p, AnnKind kind, const Token *t) {
    TypeAnn *ann = (TypeAnn *)arena_alloc(sizeof(TypeAnn));
    memset(ann, 0, sizeof *ann);
    ann->kind = kind;
    ann->line = t->line;
    ann->col = t->col;
    (void)p;
    return ann;
}

static bool parse_type_params(Parser *p, TypeAnn ***out_params, int *out_n) {
    // Speculative: a parenthesised list is a function type only when "=>"
    // follows it. On any failure the caller rewinds and parses a
    // parenthesised type instead.
    int save = p->i;
    ErrFrame frame;
    if (ERR_TRY(frame)) {
        ERR_END(frame);
        p->i = save;
        return false;
    }
    expect(p, TOK_PUNC, "(", "'('");
    TypeAnn **params = NULL;
    int n = 0, cap = 0;
    bool ok = true;
    while (!at_punc(p, ")")) {
        TypeAnn *param = NULL;
        if (cur(p, 0)->type == TOK_NAME && is_at(p, 1, TOK_PUNC, ":")) {
            p->i += 2;
            param = parse_type(p);
        } else {
            param = parse_type(p);
        }
        if (n == cap) {
            cap = cap ? cap * 2 : 4;
            params = (TypeAnn **)arena_realloc(params, (size_t)n * sizeof(TypeAnn *),
                                               (size_t)cap * sizeof(TypeAnn *));
        }
        params[n++] = param;
        if (at_punc(p, ",")) {
            p->i++;
            continue;
        }
        break;
    }
    if (!at_punc(p, ")")) ok = false;
    if (ok) {
        p->i++;
        ok = at_op(p, "=>");
    }
    ERR_END(frame);
    if (!ok) {
        p->i = save;
        return false;
    }
    *out_params = params;
    *out_n = n;
    return true;
}

static TypeAnn *parse_fn_type(Parser *p, const Token *t) {
    TypeAnn *ann = ann_node(p, ANN_FN, t);
    TypeAnn **params = NULL;
    int n = 0;
    if (at_punc(p, "(")) {
        expect(p, TOK_PUNC, "(", "'('");
        while (!at_punc(p, ")")) {
            TypeAnn *param = NULL;
            if (cur(p, 0)->type == TOK_NAME && is_at(p, 1, TOK_PUNC, ":")) {
                p->i += 2;
                param = parse_type(p);
            } else {
                param = parse_type(p);
            }
            if (n == 0) params = (TypeAnn **)arena_alloc(sizeof(TypeAnn *));
            else
                params = (TypeAnn **)arena_realloc(params, (size_t)n * sizeof(TypeAnn *),
                                                   (size_t)(n + 1) * sizeof(TypeAnn *));
            params[n++] = param;
            if (at_punc(p, ",")) {
                p->i++;
                continue;
            }
            break;
        }
        expect(p, TOK_PUNC, ")", "')'");
    }
    ann->as.fn.params = params;
    ann->as.fn.nparams = n;
    if (at_punc(p, ":")) {
        p->i++;
        ann->as.fn.ret = parse_type(p);
    }
    return ann;
}

static TypeAnn *parse_base_type(Parser *p) {
    const Token *t = cur(p, 0);
    if (t->type == TOK_NAME || t->type == TOK_KW) {
        const char *word = t->text;
        if (strcmp(word, "fn") == 0) {
            p->i++;
            return parse_fn_type(p, t);
        }
        for (int i = 0; PRIMITIVE_TYPES[i].word; i++) {
            if (strcmp(word, PRIMITIVE_TYPES[i].word) == 0) {
                p->i++;
                TypeAnn *ann = ann_node(p, ANN_PRIM, t);
                ann->as.prim = PRIMITIVE_TYPES[i].prim;
                return ann;
            }
        }
        if (t->type == TOK_NAME) {
            // A class or interface name, possibly through a namespace, and
            // possibly with type arguments: Box<number>.
            char *name = parse_qualified_name(p);
            TypeAnn *ann = ann_node(p, ANN_NAMED, t);
            ann->as.named.name = name;
            parse_type_args(p, &ann->as.named.targs);
            return ann;
        }
    }
    if (at_punc(p, "[")) {
        p->i++;
        TypeAnn *ann = ann_node(p, ANN_TUPLE, t);
        TypeAnnVec elems = {NULL, 0, 0};
        while (!at_punc(p, "]")) {
            vec_push(elems, parse_type(p));
            if (at_punc(p, ",")) {
                p->i++;
                continue;
            }
            break;
        }
        expect(p, TOK_PUNC, "]", "']'");
        ann->as.tuple.elems = elems.data;
        ann->as.tuple.n = elems.len;
        return ann;
    }
    if (at_punc(p, "(")) {
        TypeAnn **params = NULL;
        int n = 0;
        int save = p->i;
        if (parse_type_params(p, &params, &n)) {
            p->i++; // "=>"
            TypeAnn *ann = ann_node(p, ANN_FN, t);
            ann->as.fn.params = params;
            ann->as.fn.nparams = n;
            ann->as.fn.ret = parse_type(p);
            return ann;
        }
        p->i = save + 1;
        TypeAnn *inner = parse_type(p);
        expect(p, TOK_PUNC, ")", "')'");
        return inner;
    }
    parse_error(t, "Expected a type but found %s; write a type name", tok_desc(t));
}

static TypeAnn *parse_array_type(Parser *p) {
    const Token *t = cur(p, 0);
    TypeAnn *base = parse_base_type(p);
    while (at_punc(p, "[") && is_at(p, 1, TOK_PUNC, "]")) {
        p->i += 2;
        TypeAnn *ann = ann_node(p, ANN_ARRAY, t);
        ann->as.array.of = base;
        base = ann;
    }
    return base;
}

static TypeAnn *parse_type_inner(Parser *p) {
    const Token *t = cur(p, 0);
    TypeAnn **options = NULL;
    int n = 0, cap = 0;
    for (;;) {
        TypeAnn *option = parse_array_type(p);
        if (n == cap) {
            cap = cap ? cap * 2 : 4;
            options = (TypeAnn **)arena_realloc(options, (size_t)n * sizeof(TypeAnn *),
                                               (size_t)cap * sizeof(TypeAnn *));
        }
        options[n++] = option;
        if (at_op(p, "|")) {
            p->i++;
            continue;
        }
        break;
    }
    if (n == 1) return options[0];
    TypeAnn *ann = ann_node(p, ANN_UNION, t);
    ann->as.uni.options = options;
    ann->as.uni.n = n;
    return ann;
}

static TypeAnn *parse_type(Parser *p) {
    const Token *t = cur(p, 0);
    DEPTH_GUARD(t->line, t->col);
    TypeAnn *ann = parse_type_inner(p);
    DEPTH_LEAVE();
    return ann;
}

// ---- expressions ---------------------------------------------------------

static void check_target(Parser *p, Node *n) {
    if (n->kind == N_OPT_CHAIN)
        compile_error(n->line, n->col,
                      "Invalid assignment target: an optional chain cannot be "
                      "assigned through; assign to a plain name or property instead");
    if (n->kind == N_NAME || n->kind == N_INDEX || n->kind == N_MEMBER) return;
    compile_error(n->line, n->col, "Invalid assignment target; assign to a name, property, or index");
}

static bool at_assign_op(Parser *p) {
    const Token *t = cur(p, 0);
    if (t->type != TOK_OP) return false;
    return strcmp(t->text, "=") == 0 || strcmp(t->text, "+=") == 0 ||
           strcmp(t->text, "-=") == 0 || strcmp(t->text, "*=") == 0 ||
           strcmp(t->text, "/=") == 0 || strcmp(t->text, "%=") == 0 ||
           strcmp(t->text, "&=") == 0 || strcmp(t->text, "|=") == 0 ||
           strcmp(t->text, "^=") == 0 || strcmp(t->text, "<<=") == 0 ||
           strcmp(t->text, ">>=") == 0 || strcmp(t->text, ">>>=") == 0;
}

static BinOp assign_op(const char *text) {
    if (strcmp(text, "+=") == 0) return OP_ADD;
    if (strcmp(text, "-=") == 0) return OP_SUB;
    if (strcmp(text, "*=") == 0) return OP_MUL;
    if (strcmp(text, "/=") == 0) return OP_DIV;
    if (strcmp(text, "%=") == 0) return OP_MOD;
    if (strcmp(text, "&=") == 0) return OP_BAND;
    if (strcmp(text, "|=") == 0) return OP_BOR;
    if (strcmp(text, "^=") == 0) return OP_BXOR;
    if (strcmp(text, "<<=") == 0) return OP_SHL;
    if (strcmp(text, ">>=") == 0) return OP_SHR;
    if (strcmp(text, ">>>=") == 0) return OP_USHR;
    return OP_ASSIGN;
}

static Node *parse_expression(Parser *p) { return parse_assign(p); }

static Node *parse_assign_inner(Parser *p) {
    Node *left = parse_ternary(p);
    const Token *t = cur(p, 0);
    if (at_assign_op(p)) {
        p->i++;
        Node *value = parse_assign(p);
        check_target(p, left);
        Node *n = node(p, N_ASSIGN, t);
        n->as.assign.op = assign_op(t->text);
        n->as.assign.target = left;
        n->as.assign.value = value;
        return n;
    }
    return left;
}

static Node *parse_assign(Parser *p) {
    const Token *t = cur(p, 0);
    DEPTH_GUARD(t->line, t->col);
    Node *n = parse_assign_inner(p);
    DEPTH_LEAVE();
    return n;
}

// `kind` and `is` are the two operator words. They are not keywords: a program
// may still name a variable `kind` or `is`, and `Object.is` keeps working,
// because each reads as the operator only in the position its operand sits in.
static bool is_operator_word(const Token *t, const char *word) {
    return t->type == TOK_NAME && strcmp(t->text, word) == 0;
}

// `kind` is the operator when what follows it can only be its operand: a
// literal, a name, a keyword that cannot end a value, or `{`. A `(`, `[` or an
// operator after it is the program's own name -- `kind(x)`, `kind[0]`,
// `kind - 1` -- because two names in a row are not valid and the operator is
// the rarer reading of the two. That boundary is pinned by cases in
// tests/cases/1379, which declares a function named `kind`.
static bool kind_operand_follows(const Token *t) {
    switch (t->type) {
        case TOK_NAME: case TOK_NUM: case TOK_STR: case TOK_REGEX: case TOK_TPL_START:
            return true;
        case TOK_KW: {
            static const char *const CANNOT_END_A_VALUE[] = {
                "new", "fn", "async", "true", "false", "null", "undefined",
                "this", "super", "await", "yield", "class", "import", NULL};
            for (int i = 0; CANNOT_END_A_VALUE[i]; i++) {
                if (strcmp(t->text, CANNOT_END_A_VALUE[i]) == 0) return true;
            }
            return false;
        }
        case TOK_PUNC:
            return t->text[0] == '{';
        default:
            return false;
    }
}

static int binary_precedence(const Token *t, BinOp *op) {
    if (is_operator_word(t, "is")) {
        *op = OP_ASSIGN; // unused; `is` builds its own node
        return 7;
    }
    if (t->type == TOK_KW) {
        if (strcmp(t->text, "in") == 0) {
            *op = OP_IN;
            return 7;
        }
        return 0;
    }
    if (t->type != TOK_OP) return 0;
    const char *s = t->text;
    if (strcmp(s, "||") == 0) { *op = OP_OR; return 1; }
    if (strcmp(s, "??") == 0) { *op = OP_NULLISH; return 1; }
    if (strcmp(s, "&&") == 0) { *op = OP_AND; return 2; }
    if (strcmp(s, "|") == 0) { *op = OP_BOR; return 3; }
    if (strcmp(s, "^") == 0) { *op = OP_BXOR; return 4; }
    if (strcmp(s, "&") == 0) { *op = OP_BAND; return 5; }
    if (strcmp(s, "==") == 0) { *op = OP_EQ; return 6; }
    if (strcmp(s, "!=") == 0) { *op = OP_NE; return 6; }
    if (strcmp(s, "===") == 0) { *op = OP_SEQ; return 6; }
    if (strcmp(s, "!==") == 0) { *op = OP_SNE; return 6; }
    if (strcmp(s, "<") == 0) { *op = OP_LT; return 7; }
    if (strcmp(s, ">") == 0) { *op = OP_GT; return 7; }
    if (strcmp(s, "<=") == 0) { *op = OP_LE; return 7; }
    if (strcmp(s, ">=") == 0) { *op = OP_GE; return 7; }
    if (strcmp(s, ">>>") == 0) { *op = OP_USHR; return 8; }
    if (strcmp(s, "+") == 0) { *op = OP_ADD; return 9; }
    if (strcmp(s, "-") == 0) { *op = OP_SUB; return 9; }
    if (strcmp(s, "*") == 0) { *op = OP_MUL; return 10; }
    if (strcmp(s, "/") == 0) { *op = OP_DIV; return 10; }
    if (strcmp(s, "%") == 0) { *op = OP_MOD; return 10; }
    return 0;
}

// `a << b` / `a >> b`: the lexer has no shift token, so the parser sees two
// adjacent '<' or '>' tokens. They are 32-bit bitwise shifts, like C and JS.
static Node *parse_binary(Parser *p, int min_prec) {
    const Token *start = cur(p, 0);
    Node *left = parse_unary(p);
    for (;;) {
        const Token *t = cur(p, 0);
        // Two adjacent '<' or '>' tokens are a shift; a single one is a
        // comparison (or the start of generic arguments, handled earlier).
        if (t->type == TOK_OP && (strcmp(t->text, "<") == 0 ||
                                  strcmp(t->text, ">") == 0) &&
            is_at(p, 1, TOK_OP, t->text)) {
            const int shift_prec = 8;
            if (shift_prec <= min_prec) break;
            bool left_shift = t->text[0] == '<';
            p->i += 2;
            Node *right = parse_binary(p, shift_prec);
            Node *n = node(p, N_BINARY, t);
            n->as.binary.op = left_shift ? OP_SHL : OP_SHR;
            n->as.binary.left = left;
            n->as.binary.right = right;
            left = n;
            continue;
        }
        BinOp op = OP_ASSIGN;
        int prec = binary_precedence(t, &op);
        if (!prec || prec <= min_prec) break;
        p->i++;
        Node *right = parse_binary(p, prec);
        Node *n;
        if (is_operator_word(t, "is")) {
            n = node(p, N_INSTANCEOF, start);
            n->as.instanceOf.value = left;
            n->as.instanceOf.clsExpr = right;
        } else if (op == OP_AND || op == OP_OR || op == OP_NULLISH) {
            n = node(p, N_LOGICAL, start);
            n->as.logical.op = op;
            n->as.logical.left = left;
            n->as.logical.right = right;
        } else {
            n = node(p, N_BINARY, start);
            n->as.binary.op = op;
            n->as.binary.left = left;
            n->as.binary.right = right;
        }
        left = n;
    }
    return left;
}

static Node *parse_ternary(Parser *p) {
    Node *cond = parse_binary(p, 0);
    if (at_punc(p, "?")) {
        const Token *t = &p->toks[p->i++];
        Node *then = parse_assign(p);
        expect(p, TOK_PUNC, ":", "':' in the ternary operator");
        Node *els = parse_assign(p);
        Node *n = node(p, N_TERNARY, t);
        n->as.ternary.cond = cond;
        n->as.ternary.then = then;
        n->as.ternary.els = els;
        return n;
    }
    return cond;
}

static bool is_yield_stop(const Token *t) {
    if (t->type == TOK_EOF) return true;
    if (t->type != TOK_PUNC) return false;
    return strcmp(t->text, ";") == 0 || strcmp(t->text, ")") == 0 ||
           strcmp(t->text, "}") == 0 || strcmp(t->text, "]") == 0 ||
           strcmp(t->text, ",") == 0 || strcmp(t->text, ":") == 0;
}

static Node *parse_unary_inner(Parser *p) {
    const Token *t = cur(p, 0);
    if (at_op(p, "&")) {
        // A borrow: the value is passed on, ownership stays with the source.
        // `&mut` asks for exclusive access instead of shared.
        p->i++;
        bool mut = at_name(p, "mut");
        if (mut) p->i++;
        Node *arg = parse_unary(p);
        Node *n = node(p, N_BORROW, t);
        n->as.borrow.expr = arg;
        n->as.borrow.mutable = mut;
        return n;
    }
    if (at_name(p, "delete") &&
        (cur(p, 1)->type == TOK_NAME || is_at(p, 1, TOK_KW, "this"))) {
        // `delete obj.key` / `delete obj[key]`: contextual, like `defer`, so
        // it stays usable as an ordinary identifier where no operand follows.
        p->i++;
        Node *arg = parse_unary(p);
        if (arg->kind != N_MEMBER && arg->kind != N_INDEX)
            parse_error(t, "'delete' expects a property or an index; write 'delete obj.key' or 'delete obj[key]'");
        // Deleting something that is not there is not an error.
        if (arg->kind == N_MEMBER) arg->as.member.optional = true;
        else arg->as.index.optional = true;
        Node *n = node(p, N_UNARY, t);
        n->as.unary.op = OP_DELETE;
        n->as.unary.arg = arg;
        return n;
    }
    if (at_name(p, "kind") && kind_operand_follows(cur(p, 1))) {
        p->i++;
        Node *arg = parse_unary(p);
        Node *n = node(p, N_UNARY, t);
        n->as.unary.op = OP_TYPEOF;
        n->as.unary.arg = arg;
        return n;
    }
    if (at_op(p, "!") || at_op(p, "-") || at_op(p, "~") || at_op(p, "++") ||
        at_op(p, "--")) {
        p->i++;
        Node *arg = parse_unary(p);
        UnOp op = OP_NOT;
        if (strcmp(t->text, "-") == 0) op = OP_NEG;
        else if (strcmp(t->text, "~") == 0) op = OP_BNOT;
        else if (strcmp(t->text, "++") == 0) op = OP_INC;
        else if (strcmp(t->text, "--") == 0) op = OP_DEC;
        if (op == OP_INC || op == OP_DEC) check_target(p, arg);
        Node *n = node(p, N_UNARY, t);
        n->as.unary.op = op;
        n->as.unary.arg = arg;
        return n;
    }
    if (at_kw(p, "await")) {
        p->i++;
        Node *arg = parse_unary(p);
        Node *n = node(p, N_AWAIT, t);
        n->as.awaitExpr.arg = arg;
        return n;
    }
    if (at_kw(p, "yield")) {
        p->i++;
        bool delegate = accept(p, TOK_OP, "*") != NULL;
        const Token *stop = cur(p, 0);
        Node *arg = is_yield_stop(stop) ? NULL : parse_assign(p);
        Node *n = node(p, N_YIELD, t);
        n->as.yieldExpr.arg = arg;
        n->as.yieldExpr.delegate = delegate;
        return n;
    }
    return parse_postfix(p);
}

static NodeVec parse_args(Parser *p) {
    expect(p, TOK_PUNC, "(", "'('");
    NodeVec args = {NULL, 0, 0};
    while (!at_punc(p, ")")) {
        if (at_op(p, "...")) {
            const Token *t = &p->toks[p->i++];
            Node *n = node(p, N_SPREAD, t);
            n->as.spread.arg = parse_assign(p);
            vec_push(args, n);
        } else if (cur(p, 0)->type == TOK_NAME && is_at(p, 1, TOK_PUNC, ":")) {
            // Named argument: f(name: value).
            const Token *nt = &p->toks[p->i];
            p->i += 2;
            Node *n = node(p, N_NAMED_ARG, nt);
            n->as.namedArg.name = arena_strdup(nt->text);
            n->as.namedArg.value = parse_assign(p);
            vec_push(args, n);
        } else {
            vec_push(args, parse_assign(p));
        }
        if (at_punc(p, ",")) {
            p->i++;
            continue;
        }
        break;
    }
    expect(p, TOK_PUNC, ")", "')'");
    return args;
}

static Node *parse_array_literal(Parser *p) {
    const Token *t = expect(p, TOK_PUNC, "[", "'['");
    Node *n = node(p, N_ARRAY, t);
    while (!at_punc(p, "]")) {
        if (at_op(p, "...")) {
            const Token *s = &p->toks[p->i++];
            Node *spread = node(p, N_SPREAD, s);
            spread->as.spread.arg = parse_assign(p);
            vec_push(n->as.block.items, spread);
        } else {
            vec_push(n->as.block.items, parse_assign(p));
        }
        if (at_punc(p, ",")) {
            p->i++;
            continue;
        }
        break;
    }
    expect(p, TOK_PUNC, "]", "']'");
    return n;
}

static Node *parse_new(Parser *p) {
    const Token *t = expect(p, TOK_KW, "new", "'new'");
    if (cur(p, 0)->type != TOK_NAME)
        parse_error(cur(p, 0), "Expected a class name after 'new' but found %s; write a class name after 'new'",
                    tok_desc(cur(p, 0)));
    const Token *name_tok = &p->toks[p->i++];
    Node *callee = node(p, N_NAME, name_tok);
    callee->as.name.value = arena_strdup(name_tok->text);
    // `new Box<number>(...)`: type arguments are only taken when the matching
    // '>' is immediately followed by '(', so `new Foo < 3` still compares.
    TypeAnnVec targs = {NULL, 0, 0};
    if (at_op(p, "<") && type_args_ahead(p)) parse_type_args(p, &targs);
    for (;;) {
        if (at_punc(p, ".")) {
            p->i++;
            const Token *prop = expect_prop_name(p);
            Node *member = node(p, N_MEMBER, name_tok);
            member->as.member.object = callee;
            member->as.member.prop = arena_strdup(prop->text);
            callee = member;
            continue;
        }
        if (at_punc(p, "[")) {
            p->i++;
            Node *index = parse_expression(p);
            expect(p, TOK_PUNC, "]", "']'");
            Node *n = node(p, N_INDEX, name_tok);
            n->as.index.object = callee;
            n->as.index.index = index;
            callee = n;
            continue;
        }
        break;
    }
    Node *n = node(p, N_NEW, t);
    n->as.newExpr.callee = callee;
    n->as.newExpr.targs = targs;
    if (at_punc(p, "(")) n->as.newExpr.args = parse_args(p);
    return n;
}

// Is the '<' at the cursor the start of type arguments that end in '>(' ?
// Used to tell `id<number>(1)` from `a < b > (c)` without speculative parsing.
static bool type_args_ahead(Parser *p) {
    int depth = 0;
    for (int j = p->i; j < p->ntoks; j++) {
        const Token *tk = &p->toks[j];
        if (tk->type == TOK_EOF) return false;
        if (tk->type == TOK_OP && strcmp(tk->text, "<") == 0) depth++;
        else if (tk->type == TOK_OP && strcmp(tk->text, ">") == 0) {
            if (--depth == 0)
                return j + 1 < p->ntoks && p->toks[j + 1].type == TOK_PUNC &&
                       strcmp(p->toks[j + 1].text, "(") == 0;
        } else if (tk->type == TOK_PUNC &&
                   (strcmp(tk->text, ")") == 0 || strcmp(tk->text, "]") == 0 ||
                    strcmp(tk->text, "}") == 0 || strcmp(tk->text, ";") == 0)) {
            return false;
        }
    }
    return false;
}

static Node *parse_postfix(Parser *p) {
    const Token *start = cur(p, 0);
    Node *expr = parse_primary(p);
    bool chain = false;
    for (;;) {
        if (at_op(p, "<") && (expr->kind == N_NAME || expr->kind == N_MEMBER) &&
            type_args_ahead(p)) {
            TypeAnnVec targs = {NULL, 0, 0};
            parse_type_args(p, &targs);
            if (!at_punc(p, "("))
                parse_error(cur(p, 0), "Expected '(' after type arguments; write '(' to call the generic with arguments");
            Node *n = node(p, N_CALL, start);
            n->as.call.callee = expr;
            n->as.call.targs = targs;
            n->as.call.args = parse_args(p);
            expr = n;
        } else if (at_punc(p, "(")) {
            Node *n = node(p, N_CALL, start);
            n->as.call.callee = expr;
            n->as.call.args = parse_args(p);
            expr = n;
        } else if (at_punc(p, "[")) {
            p->i++;
            Node *index = parse_expression(p);
            expect(p, TOK_PUNC, "]", "']'");
            Node *n = node(p, N_INDEX, start);
            n->as.index.object = expr;
            n->as.index.index = index;
            expr = n;
        } else if (at_punc(p, ".")) {
            p->i++;
            const Token *prop = expect_prop_name(p);
            Node *n = node(p, N_MEMBER, start);
            n->as.member.object = expr;
            n->as.member.prop = arena_strdup(prop->text);
            expr = n;
        } else if (at_punc(p, "?") && is_at(p, 1, TOK_PUNC, ".")) {
            // Optional chaining: `a?.b`, `a?.[k]`, `a?.()`.
            p->i += 2;
            chain = true;
            if (at_punc(p, "(")) {
                Node *n = node(p, N_CALL, start);
                n->as.call.callee = expr;
                n->as.call.args = parse_args(p);
                n->as.call.optional = true;
                expr = n;
            } else if (at_punc(p, "[")) {
                p->i++;
                Node *index = parse_expression(p);
                expect(p, TOK_PUNC, "]", "']'");
                Node *n = node(p, N_INDEX, start);
                n->as.index.object = expr;
                n->as.index.index = index;
                n->as.index.optional = true;
                expr = n;
            } else {
                const Token *prop = expect_prop_name(p);
                Node *n = node(p, N_MEMBER, start);
                n->as.member.object = expr;
                n->as.member.prop = arena_strdup(prop->text);
                n->as.member.optional = true;
                expr = n;
            }
        } else if (at_op(p, "++") || at_op(p, "--")) {
            const Token *t = &p->toks[p->i++];
            check_target(p, expr);
            Node *n = node(p, N_POSTFIX, start);
            n->as.postfix.op = strcmp(t->text, "++") == 0 ? OP_INC : OP_DEC;
            n->as.postfix.arg = expr;
            expr = n;
        } else {
            break;
        }
    }
    if (chain) {
        Node *n = node(p, N_OPT_CHAIN, start);
        n->as.optChain.expr = expr;
        expr = n;
    }
    return expr;
}

// `expr as Type` asserts a type the checker cannot prove. It binds tighter
// than a binary operator and can be chained.
static Node *parse_as(Parser *p, Node *expr) {
    while (at_name(p, "as")) {
        const Token *t = &p->toks[p->i++];
        Node *n = node(p, N_AS, t);
        n->as.asExpr.expr = expr;
        n->as.asExpr.ann = parse_type(p);
        expr = n;
    }
    return expr;
}

static Node *parse_unary(Parser *p) {
    const Token *t = cur(p, 0);
    DEPTH_GUARD(t->line, t->col);
    Node *n = parse_as(p, parse_unary_inner(p));
    DEPTH_LEAVE();
    return n;
}

// Speculative: is this "(" an arrow function's parameter list?
static bool try_parse_paren_params(Parser *p, ParamVec *params, TypeAnn **ret,
                                   PendingPatVec *pending) {
    if (!at_punc(p, "(")) return false;
    int save = p->i;
    ErrFrame frame;
    if (ERR_TRY(frame)) {
        ERR_END(frame);
        p->i = save;
        params->len = 0;
        return false;
    }
    p->i++;
    // The patterns are collected against a function node built here and handed
    // back to the caller, which owns the body they are bound in; the parameters
    // themselves go through the shared parameter parser.
    FnNode scratch;
    memset(&scratch, 0, sizeof scratch);
    while (!at_punc(p, ")")) {
        Param *param = parse_param(p, &scratch, pending);
        vec_push(*params, param);
        if (at_punc(p, ",")) {
            p->i++;
            continue;
        }
        break;
    }
    bool ok = at_punc(p, ")");
    TypeAnn *ret_ann = NULL;
    if (ok) {
        p->i++;
        if (at_punc(p, ":")) {
            p->i++;
            ret_ann = parse_type(p);
        }
    }
    ERR_END(frame);
    if (!ok) {
        p->i = save;
        params->len = 0;
        pending->len = 0;
        return false;
    }
    *ret = ret_ann;
    return true;
}

static Node *parse_arrow_body(Parser *p) {
    if (at_punc(p, "{")) return parse_block(p);
    const Token *t = cur(p, 0);
    Node *arg = parse_assign(p);
    Node *block = node(p, N_BLOCK, t);
    Node *ret = node(p, N_RETURN, t);
    ret->as.ret.arg = arg;
    vec_push(block->as.block.items, ret);
    return block;
}

static FnNode *parse_fn_expr(Parser *p, bool is_async) {
    const Token *t = expect(p, TOK_KW, "fn", "'fn'");
    bool is_gen = accept(p, TOK_OP, "*") != NULL;
    char *name = NULL;
    if (cur(p, 0)->type == TOK_NAME) {
        name = arena_strdup(cur(p, 0)->text);
        p->i++;
    }
    FnNode *fn = fn_node(p, t, name, is_async, is_gen, false, false);
    parse_generic_params(p, &fn->tparams);
    PendingPatVec pending = {NULL, 0, 0};
    expect(p, TOK_PUNC, "(", "'('");
    while (!at_punc(p, ")")) {
        parse_param(p, fn, &pending);
        if (at_punc(p, ",")) {
            p->i++;
            continue;
        }
        break;
    }
    expect(p, TOK_PUNC, ")", "')'");
    if (at_punc(p, ":")) {
        p->i++;
        fn->ret = parse_type(p);
    }
    fn->body = parse_block(p);
    bind_param_patterns(p, fn, &pending);
    return fn;
}

static Node *parse_object_literal(Parser *p) {
    const Token *t = expect(p, TOK_PUNC, "{", "'{'");
    Node *n = node(p, N_OBJECT, t);
    while (!at_punc(p, "}")) {
        if (at_op(p, "...")) {
            // `{ ...base, extra: 1 }`: a spread entry has no key of its own.
            const Token *st = &p->toks[p->i++];
            Node *spread = node(p, N_SPREAD, st);
            spread->as.spread.arg = parse_assign(p);
            vec_push(n->as.objectLit.keys, NULL);
            vec_push(n->as.objectLit.values, spread);
        } else {
            const Token *kt = cur(p, 0);
            if (kt->type != TOK_NAME && kt->type != TOK_STR && kt->type != TOK_NUM &&
                kt->type != TOK_KW)
                parse_error(kt, "Expected a property name but found %s; write a property name", tok_desc(kt));
            char *key = kt->type == TOK_STR ? arena_strndup(kt->text, kt->len)
                                          : arena_strdup(kt->text);
            p->i++;
            Node *value;
            if (at_punc(p, ":")) {
                p->i++;
                value = parse_assign(p);
            } else if (kt->type == TOK_NAME &&
                       (at_punc(p, ",") || at_punc(p, "}"))) {
                // Shorthand: { x } means { x: x }.
                value = node(p, N_NAME, kt);
                value->as.name.value = key;
            } else {
                parse_error(cur(p, 0), "Expected ':' after property '%s'; write ':' between the property and its value", key);
            }
            vec_push(n->as.objectLit.keys, key);
            vec_push(n->as.objectLit.values, value);
        }
        if (at_punc(p, ",")) {
            p->i++;
            continue;
        }
        break;
    }
    expect(p, TOK_PUNC, "}", "'}'");
    return n;
}

static Node *parse_primary(Parser *p) {
    const Token *t = cur(p, 0);

    if (t->type == TOK_NUM) {
        p->i++;
        Node *n = node(p, N_NUM, t);
        if (t->isWord) {
            uint64_t uv = 0;
            if (!parse_word_literal(t->text, &uv))
                parse_error(t,
                            "the word literal %s does not fit in 64 bits; write a "
                            "value from 0 to 18446744073709551615w",
                            t->text);
            n->as.num.isWord = true;
            n->as.num.uval = uv;
            n->as.num.value = (double)uv;
            n->as.num.frac = false;
            n->as.num.text = arena_strndup(t->text, t->len);
            return n;
        }
        n->as.num.value = t->num;
        n->as.num.frac = memchr(t->text, '.', t->len) != NULL ||
                         memchr(t->text, 'e', t->len) != NULL ||
                         memchr(t->text, 'E', t->len) != NULL;
        n->as.num.text = arena_strndup(t->text, t->len);
        return n;
    }
    if (t->type == TOK_STR) {
        p->i++;
        Node *n = node(p, N_STR, t);
        n->as.str.value = t->text;
        n->as.str.len = t->len;
        return n;
    }
    if (t->type == TOK_REGEX) {
        p->i++;
        Node *n = node(p, N_REGEX, t);
        n->as.regex.pattern = arena_strndup(t->text, t->len);
        n->as.regex.flags = arena_strdup(t->text + t->len);
        return n;
    }
    if (t->type == TOK_TPL_START) {
        p->i++;
        Node *n = node(p, N_TEMPLATE, t);
        for (;;) {
            const Token *s = expect(p, TOK_STR, NULL, "template text");
            Node *str = node(p, N_STR, s);
            str->as.str.value = s->text;
            str->as.str.len = s->len;
            vec_push(n->as.templateLit.parts, str);
            if (at(p, TOK_TPL_EXPR_START, NULL)) {
                p->i++;
                vec_push(n->as.templateLit.parts, parse_expression(p));
                expect(p, TOK_TPL_EXPR_END, NULL, "'}' closing the interpolation");
                continue;
            }
            expect(p, TOK_TPL_END, NULL, "'`' closing the template");
            break;
        }
        return n;
    }
    if (at_kw(p, "true") || at_kw(p, "false")) {
        p->i++;
        Node *n = node(p, N_BOOL, t);
        n->as.boolean.value = strcmp(t->text, "true") == 0;
        return n;
    }
    if (at_kw(p, "null")) {
        p->i++;
        return node(p, N_NULL, t);
    }
    if (at_kw(p, "undefined")) {
        p->i++;
        return node(p, N_UNDEF, t);
    }
    if (at_kw(p, "new")) return parse_new(p);
    if (at_kw(p, "import") && is_at(p, 1, TOK_PUNC, "(")) return parse_import_expr(p);

    if (at_kw(p, "super")) {
        p->i++;
        if (at_punc(p, "(")) {
            Node *n = node(p, N_SUPER_CALL, t);
            n->as.superCall.args = parse_args(p);
            return n;
        }
        if (at_punc(p, ".")) {
            p->i++;
            const Token *prop = expect_prop_name(p);
            Node *base = node(p, N_THIS, t);
            base->as.thisExpr.isSuper = true;
            Node *member = node(p, N_MEMBER, t);
            member->as.member.object = base;
            member->as.member.prop = arena_strdup(prop->text);
            return member;
        }
        parse_error(t, "Expected '(' or '.' after 'super'; write 'super(...)' or 'super.member'");
    }

    if (at_kw(p, "fn")) {
        Node *n = node(p, N_FN, t);
        n->as.fnExpr.fn = parse_fn_expr(p, false);
        return n;
    }

    if (at_kw(p, "async")) {
        if (is_at(p, 1, TOK_KW, "fn")) {
            p->i++;
            Node *n = node(p, N_FN, t);
            n->as.fnExpr.fn = parse_fn_expr(p, true);
            return n;
        }
        if (cur(p, 1)->type == TOK_NAME && is_at(p, 2, TOK_OP, "=>")) {
            const Token *pt = cur(p, 1);
            p->i += 3;
            FnNode *fn = fn_node(p, t, NULL, true, false, false, true);
            Param *param = (Param *)arena_alloc(sizeof(Param));
            memset(param, 0, sizeof *param);
            param->name = arena_strdup(pt->text);
            param->line = pt->line;
            param->col = pt->col;
            vec_push(fn->params, param);
            fn->body = parse_arrow_body(p);
            Node *n = node(p, N_FN, t);
            n->as.fnExpr.fn = fn;
            return n;
        }
        int save = p->i;
        p->i++;
        ParamVec params = {NULL, 0, 0};
        PendingPatVec pending = {NULL, 0, 0};
        TypeAnn *ret = NULL;
        if (try_parse_paren_params(p, &params, &ret, &pending) && at_op(p, "=>")) {
            p->i++;
            FnNode *fn = fn_node(p, t, NULL, true, false, false, true);
            fn->params = params;
            fn->ret = ret;
            fn->body = parse_arrow_body(p);
            bind_param_patterns(p, fn, &pending);
            Node *n = node(p, N_FN, t);
            n->as.fnExpr.fn = fn;
            return n;
        }
        p->i = save;
        parse_error(t, "'async' must be followed by 'fn' or an arrow function; write 'async fn' or 'async (...) => ...'");
    }

    if (at_op(p, "<")) {
        // Generic arrow function: <T>(x: T): T => x. A '<' where an operand
        // starts is never a comparison, so this is unambiguous.
        TypeParamVec tparams = {NULL, 0, 0};
        parse_generic_params(p, &tparams);
        expect(p, TOK_PUNC, "(", "'('");
        ParamVec params = {NULL, 0, 0};
        FnNode scratch;
        memset(&scratch, 0, sizeof scratch);
        PendingPatVec pending = {NULL, 0, 0};
        while (!at_punc(p, ")")) {
            Param *param = parse_param(p, &scratch, &pending);
            vec_push(params, param);
            if (at_punc(p, ",")) {
                p->i++;
                continue;
            }
            break;
        }
        expect(p, TOK_PUNC, ")", "')'");
        TypeAnn *ret = NULL;
        if (at_punc(p, ":")) {
            p->i++;
            ret = parse_type(p);
        }
        expect(p, TOK_OP, "=>", "'=>'");
        FnNode *fn = fn_node(p, t, NULL, false, false, false, true);
        fn->tparams = tparams;
        fn->params = params;
        fn->ret = ret;
        fn->body = parse_arrow_body(p);
        bind_param_patterns(p, fn, &pending);
        Node *n = node(p, N_FN, t);
        n->as.fnExpr.fn = fn;
        return n;
    }

    if (at_punc(p, "(")) {
        int save = p->i;
        ParamVec params = {NULL, 0, 0};
        PendingPatVec pending = {NULL, 0, 0};
        TypeAnn *ret = NULL;
        if (try_parse_paren_params(p, &params, &ret, &pending) && at_op(p, "=>")) {
            p->i++;
            FnNode *fn = fn_node(p, t, NULL, false, false, false, true);
            fn->params = params;
            fn->ret = ret;
            fn->body = parse_arrow_body(p);
            bind_param_patterns(p, fn, &pending);
            Node *n = node(p, N_FN, t);
            n->as.fnExpr.fn = fn;
            return n;
        }
        p->i = save + 1;
        Node *expr = parse_expression(p);
        expect(p, TOK_PUNC, ")", "')'");
        return expr;
    }

    if (t->type == TOK_NAME) {
        if (is_at(p, 1, TOK_OP, "=>")) {
            p->i += 2;
            FnNode *fn = fn_node(p, t, NULL, false, false, false, true);
            Param *param = (Param *)arena_alloc(sizeof(Param));
            memset(param, 0, sizeof *param);
            param->name = arena_strdup(t->text);
            param->line = t->line;
            param->col = t->col;
            vec_push(fn->params, param);
            fn->body = parse_arrow_body(p);
            Node *n = node(p, N_FN, t);
            n->as.fnExpr.fn = fn;
            return n;
        }
        p->i++;
        Node *n = node(p, N_NAME, t);
        n->as.name.value = arena_strdup(t->text);
        return n;
    }

    if (at_punc(p, "[")) return parse_array_literal(p);
    if (at_punc(p, "{")) return parse_object_literal(p);

    parse_error(t, "Unexpected %s; remove the token, or check what comes before it", tok_desc(t));
}

static Node *parse_switch(Parser *p) {
    const Token *t = &p->toks[p->i++];
    expect(p, TOK_PUNC, "(", "'('");
    Node *disc = parse_expression(p);
    expect(p, TOK_PUNC, ")", "')'");
    expect(p, TOK_PUNC, "{", "'{'");
    Node *n = node(p, N_SWITCH, t);
    n->as.switchStmt.disc = disc;
    bool seen_default = false;
    while (!at_punc(p, "}")) {
        const Token *ct = cur(p, 0);
        Node *clause = node(p, N_CASE, ct);
        if (at_kw(p, "case")) {
            p->i++;
            clause->as.caseClause.test = parse_expression(p);
            expect(p, TOK_PUNC, ":", "':' after the case value");
        } else if (at_name(p, "default")) {
            p->i++;
            if (seen_default)
                parse_error(ct, "A switch has more than one default clause; keep one 'default' clause");
            seen_default = true;
            expect(p, TOK_PUNC, ":", "':' after 'default'");
        } else {
            parse_error(ct, "Expected 'case' or 'default' but found %s; write 'case <value>:' or 'default:'",
                        tok_desc(ct));
        }
        while (!at_kw(p, "case") && !at_name(p, "default") && !at_punc(p, "}"))
            vec_push(clause->as.caseClause.body, parse_statement(p));
        vec_push(n->as.switchStmt.cases, clause);
    }
    p->i++; // '}'
    return n;
}

static Node *parse_statement_inner(Parser *p) {
    const Token *t = cur(p, 0);
    if (t->type == TOK_NAME && is_at(p, 1, TOK_PUNC, ":")) {
        const Token *name = &p->toks[p->i];
        p->i += 2; // the name and the ':'
        bool loop = at_kw(p, "for") || at_kw(p, "while") || at_kw(p, "do");
        if (!loop)
            parse_error(name,
                        "Only a loop can be labelled: '%s:' is followed by %s; label a 'for', 'while' or 'do' loop",
                        name->text, at_kw(p, "switch") ? "'switch'"
                                                       : tok_desc(cur(p, 0)));
        vec_push(p->labels, arena_strdup(name->text));
        Node *stmt = parse_statement(p);
        p->labels.len--;
        Node *n = node(p, N_LABEL, name);
        n->as.label.name = arena_strdup(name->text);
        n->as.label.stmt = stmt;
        return n;
    }
    if (at_punc(p, "{")) return parse_block(p);
    if (at_punc(p, ";")) {
        p->i++;
        return node(p, N_EMPTY, t);
    }
    if (at_kw(p, "let") || at_kw(p, "const")) return parse_decl(p, true);
    if (at_kw(p, "if")) return parse_if(p);
    if (at_kw(p, "while")) return parse_while(p);
    if (at_kw(p, "switch")) return parse_switch(p);
    if (at_kw(p, "do")) return parse_do_while(p);
    if (at_kw(p, "for")) return parse_for(p);
    if (at_kw(p, "return")) return parse_return(p);
    if (at_kw(p, "throw")) return parse_throw(p);
    if (at_kw(p, "try")) return parse_try(p);
    if (at_name(p, "defer")) return parse_defer(p);
    if (at_kw(p, "break") || at_kw(p, "continue")) {
        bool is_break = at_kw(p, "break");
        p->i++;
        char *label = NULL;
        if (cur(p, 0)->type == TOK_NAME) {
            label = expect(p, TOK_NAME, NULL, "a label name")->text;
            bool found = false;
            for (int i = p->labels.len - 1; i >= 0; i--) {
                if (strcmp(p->labels.data[i], label) == 0) {
                    found = true;
                    break;
                }
            }
            if (!found)
                parse_error(t, is_break ? "Unknown label '%s' for 'break'; declare the label on the enclosing loop, or remove it"
                                        : "Unknown label '%s' for 'continue'; declare the label on the enclosing loop, or remove it",
                            label);
        }
        expect_semi(p, is_break ? "'break'" : "'continue'");
        Node *n = node(p, is_break ? N_BREAK : N_CONTINUE, t);
        n->as.jump.label = label ? arena_strdup(label) : NULL;
        return n;
    }
    if (is_extern_decl_start(p)) return parse_extern_decl(p, false);
    if (at_name(p, "unsafe") && is_at(p, 1, TOK_PUNC, "{")) return parse_unsafe(p);
    if (is_fn_decl_start(p)) return parse_fn_decl(p, false, false);
    if (is_class_decl_start(p)) return parse_class_decl(p, false, false);
    if (is_iface_decl_start(p)) return parse_iface_decl(p, false);
    if (is_enum_decl_start(p)) return parse_enum_decl(p, false);
    if (is_type_alias_start(p)) return parse_type_alias(p, false);
    Node *expr = parse_expression(p);
    expect_semi(p, "expression");
    Node *n = node(p, N_EXPR_STMT, t);
    n->as.exprStmt.expr = expr;
    return n;
}

static Node *parse_statement(Parser *p) {
    const Token *t = cur(p, 0);
    DEPTH_GUARD(t->line, t->col);
    Node *n = parse_statement_inner(p);
    DEPTH_LEAVE();
    return n;
}

// ---- imports and exports -------------------------------------------------

static const char *expect_from(Parser *p) {
    const Token *t = cur(p, 0);
    if (!at_name(p, "from"))
        parse_error(t, "Expected 'from' but found %s; write 'from \"./module.tdm\"'", tok_desc(t));
    p->i++;
    return expect(p, TOK_STR, NULL, "a module path string")->text;
}

static void add_side_effect_import(Module *mod, Module *target, const char *path,
                                   int line, int col) {
    ImportSpec *spec = (ImportSpec *)arena_alloc(sizeof(ImportSpec));
    memset(spec, 0, sizeof *spec);
    spec->kind = IMPORT_SIDE_EFFECT;
    spec->path = arena_strdup(path);
    spec->target = target;
    spec->line = line;
    spec->col = col;
    vec_push(mod->imports, spec);
}

// `import(expr)`: the specifier is an expression. A string literal is
// resolved now, like a static import, so the module is part of the program;
// any other expression is looked up at run time among the modules that were
// compiled in.
static Node *parse_import_expr(Parser *p) {
    const Token *t = expect(p, TOK_KW, "import", "'import'");
    expect(p, TOK_PUNC, "(", "'('");
    Node *spec = parse_expression(p);
    expect(p, TOK_PUNC, ")", "')'");
    Node *n = node(p, N_IMPORT_EXPR, t);
    n->as.importExpr.spec = spec;
    if (spec->kind == N_STR) {
        Module *target = module_load_optional(p->mod->prog, spec->as.str.value,
                                              p->mod->path, t->line, t->col);
        n->as.importExpr.target = target;
        if (target)
            add_side_effect_import(p->mod, target, spec->as.str.value, t->line, t->col);
    }
    return n;
}

static void parse_import(Parser *p) {
    const Token *t = expect(p, TOK_KW, "import", "'import'");
    ImportSpec *spec = (ImportSpec *)arena_alloc(sizeof(ImportSpec));
    memset(spec, 0, sizeof *spec);
    spec->line = t->line;
    spec->col = t->col;

    if (at_punc(p, "{")) {
        spec->kind = IMPORT_NAMED;
        p->i++;
        while (!at_punc(p, "}")) {
            const Token *name_tok = cur(p, 0);
            if (name_tok->type != TOK_NAME && !(name_tok->type == TOK_KW &&
                                                strcmp(name_tok->text, "default") == 0))
                parse_error(name_tok, "Expected an imported name but found %s; write a name, or close the braces",
                            tok_desc(name_tok));
            p->i++;
            ImportName entry = {arena_strdup(name_tok->text), NULL, NULL};
            if (at_name(p, "as")) {
                p->i++;
                entry.alias =
                    arena_strdup(expect(p, TOK_NAME, NULL, "a name")->text);
            }
            vec_push(spec->names, entry);
            if (at_punc(p, ",")) {
                p->i++;
                continue;
            }
            break;
        }
        expect(p, TOK_PUNC, "}", "'}'");
        spec->path = arena_strdup(expect_from(p));
    } else if (at_op(p, "*")) {
        spec->kind = IMPORT_NAMESPACE;
        p->i++;
        if (!at_name(p, "as"))
            parse_error(cur(p, 0), "Expected 'as' after '*' but found %s; write 'import * as name from ...'",
                        tok_desc(cur(p, 0)));
        p->i++;
        spec->nsName = arena_strdup(expect(p, TOK_NAME, NULL, "a name")->text);
        spec->path = arena_strdup(expect_from(p));
    } else if (cur(p, 0)->type == TOK_NAME) {
        spec->kind = IMPORT_DEFAULT;
        spec->nsName = arena_strdup(cur(p, 0)->text);
        p->i++;
        spec->path = arena_strdup(expect_from(p));
    } else if (cur(p, 0)->type == TOK_STR) {
        spec->kind = IMPORT_SIDE_EFFECT;
        spec->path = arena_strdup(cur(p, 0)->text);
        p->i++;
    } else {
        parse_error(cur(p, 0), "Expected an import clause but found %s; write 'import { name } from \"./module.tdm\"'",
                    tok_desc(cur(p, 0)));
    }
    expect_semi(p, "an import");
    // Load the target now so that the whole import graph is parsed before
    // any name is resolved.
    spec->target = module_load(p->mod->prog, spec->path, p->mod->path, t->line, t->col);
    vec_push(p->mod->imports, spec);
}

static ExportSpec *add_export(Module *mod, const char *name, const char *local,
                              Module *from, const Token *t) {
    ExportSpec *spec = (ExportSpec *)arena_alloc(sizeof(ExportSpec));
    memset(spec, 0, sizeof *spec);
    spec->name = arena_strdup(name);
    spec->local = local ? arena_strdup(local) : NULL;
    spec->from = from;
    spec->line = t->line;
    spec->col = t->col;
    vec_push(mod->exports, spec);
    return spec;
}

static void parse_export(Parser *p) {
    const Token *t = expect(p, TOK_KW, "export", "'export'");

    if (at_name(p, "default")) {
        p->i++;
        Node *st = NULL;
        if (at_kw(p, "fn") || (at_kw(p, "async") && is_at(p, 1, TOK_KW, "fn"))) {
            st = parse_fn_decl(p, true, true);
        } else if (is_class_decl_start(p)) {
            st = parse_class_decl(p, true, true);
        } else if (is_iface_decl_start(p)) {
            st = parse_iface_decl(p, true);
        } else {
            Node *expr = parse_expression(p);
            expect_semi(p, "an export default value");
            st = node(p, N_DECL, t);
            st->as.decl.isConst = true;
            st->as.decl.exported = true;
            st->as.decl.isDefault = true;
            st->as.decl.name = arena_strdup("<default>");
            st->as.decl.init = expr;
        }
        vec_push(p->mod->body, st);
        return;
    }

    if (at_op(p, "*")) {
        p->i++;
        const char *nsName = NULL;
        if (at_name(p, "as")) {
            p->i++;
            nsName = expect(p, TOK_NAME, NULL, "a name")->text;
        }
        const char *path = expect_from(p);
        Module *from = module_load(p->mod->prog, path, p->mod->path, t->line, t->col);
        expect_semi(p, "an export");
        ExportSpec *spec = add_export(p->mod, nsName ? nsName : "*", NULL, from, t);
        spec->wildcard = nsName == NULL;
        spec->namespace = nsName != NULL;
        add_side_effect_import(p->mod, from, path, t->line, t->col);
        return;
    }

    if (at_punc(p, "{")) {
        p->i++;
        StrVec names = {NULL, 0, 0};
        StrVec aliases = {NULL, 0, 0};
        while (!at_punc(p, "}")) {
            const Token *name_tok = expect(p, TOK_NAME, NULL, "an exported name");
            const char *alias = name_tok->text;
            if (at_name(p, "as")) {
                p->i++;
                alias = expect(p, TOK_NAME, NULL, "a name")->text;
            }
            vec_push(names, arena_strdup(name_tok->text));
            vec_push(aliases, arena_strdup(alias));
            if (at_punc(p, ",")) {
                p->i++;
                continue;
            }
            break;
        }
        expect(p, TOK_PUNC, "}", "'}'");
        Module *from = NULL;
        if (at_name(p, "from")) {
            const char *path = expect_from(p);
            from = module_load(p->mod->prog, path, p->mod->path, t->line, t->col);
        }
        expect_semi(p, "an export");
        for (int i = 0; i < names.len; i++)
            add_export(p->mod, aliases.data[i], names.data[i], from, t);
        if (from) {
            // A re-export makes the source module part of this module's
            // graph, so it has to be initialised even if nothing imports it
            // directly.
            add_side_effect_import(p->mod, from, "re-export", t->line, t->col);
        }
        return;
    }

    Node *st = parse_statement(p);
    switch (st->kind) {
        case N_FN_DECL: st->as.fnDecl.exported = true; break;
        case N_CLASS_DECL: st->as.classDecl.exported = true; break;
        case N_IFACE_DECL: st->as.ifaceDecl.exported = true; break;
        case N_TYPE_ALIAS: st->as.typeAlias.exported = true; break;
        case N_DECL: st->as.decl.exported = true; break;
        default:
            parse_error(t, "Only declarations can be exported; export a 'let', 'const', 'fn', 'class', 'interface' or 'type'");
    }
    vec_push(p->mod->body, st);
}

// ---- entry point ---------------------------------------------------------

// Skips to the end of a broken top-level statement: the next ';' or the '}'
// that closes the enclosing block. Always makes progress.
static void recover_to_statement_end(Parser *p) {
    int start = p->i;
    int depth = 0;
    while (cur(p, 0)->type != TOK_EOF) {
        const Token *t = cur(p, 0);
        if (t->type == TOK_PUNC && strcmp(t->text, "{") == 0) {
            depth++;
        } else if (t->type == TOK_PUNC && strcmp(t->text, "}") == 0) {
            if (depth == 0) break;
            depth--;
        } else if (t->type == TOK_PUNC && strcmp(t->text, ";") == 0 && depth == 0) {
            p->i++;
            break;
        }
        p->i++;
    }
    if (p->i == start && cur(p, 0)->type != TOK_EOF) p->i++;
}

// Each top-level statement is parsed inside an error frame: a broken one is
// reported, skipped to the next statement boundary, and parsing continues, so
// one file produces all of its syntax errors in one go. Compilation stops
// after the module is parsed (see g_parse_errors).
void parse_module(Module *mod, const TokenVec *tokens) {
    Parser p = {tokens->data, tokens->len, 0, mod, 0, {NULL, 0, 0}};
    g_err_file = mod->path;
    while (cur(&p, 0)->type != TOK_EOF) {
        ErrFrame frame;
        if (ERR_TRY(frame)) {
            ERR_END(frame);
            fprintf(stderr, "%s:%d:%d: %s\n", g_err_file ? g_err_file : "tandem",
                    g_err_line, g_err_col, g_err_msg);
            g_parse_errors++;
            recover_to_statement_end(&p);
            continue;
        }
        if (at_kw(&p, "import") && !is_at(&p, 1, TOK_PUNC, "(")) {
            parse_import(&p);
            ERR_END(frame);
            continue;
        }
        if (at_kw(&p, "export")) {
            parse_export(&p);
            ERR_END(frame);
            continue;
        }
        vec_push(mod->body, parse_statement(&p));
        ERR_END(frame);
    }
}
