// `tandem lint`: warnings for code that is legal but almost certainly not
// what the author meant.
//
// Five rules, each of them a mistake that survives a type check:
//
//   unused-binding    a binding nothing ever reads
//   unreachable-code  a statement after a return, throw, break or continue
//   self-assignment   `x = x`
//   empty-catch       a catch block that swallows its error
//   shadowed-name     a local that hides a parameter or a module-level name
//
// Warnings only: the exit status stays 0 unless --deny is passed, so `lint`
// can be run over a tree that is not clean yet.
//
// One walk does both jobs. Uses are already counted by the analyser (Sym.refs),
// which runs first, so the walk only has to reach each declaration and compare
// its symbol against the count; scopes are tracked as the walk enters and
// leaves blocks, which is what the shadowing rule needs.

#include "ast.h"

enum { LN_UNUSED, LN_UNREACHABLE, LN_SELF_ASSIGN, LN_EMPTY_CATCH, LN_SHADOW };

static const char *const CODE_NAMES[] = {
    "unused-binding", "unreachable-code", "self-assignment", "empty-catch",
    "shadowed-name",
};

typedef struct Warning {
    const char *file;
    int line;
    int col;
    int code;
    char *msg;
    struct Warning *next;
} Warning;

enum { SC_MODULE, SC_FUNCTION, SC_BLOCK };

// A name in an open scope. `ast.h` has a Binding for the analyser's scopes;
// this one exists to answer a different question (does this declaration hide
// a live name?), so it is a separate type with a separate name.
typedef struct LintBinding {
    const char *name;
    int scope;
    bool parameter;
} LintBinding;

VEC_DECL(LintBindingVec, LintBinding);

typedef struct {
    const char *file;
    IntVec marks; // one entry per open scope: where its bindings start
    LintBindingVec bindings;
    Warning *first;
    Warning *last;
    int count;
    int depth; // 1 at module level
} Linter;

int g_lint_warnings = 0;

static bool block_is_empty(const Node *n);

static void add_warning(Linter *l, int line, int col, int code, const char *fmt, ...)
    __attribute__((format(printf, 5, 6)));

static void add_warning(Linter *l, int line, int col, int code, const char *fmt, ...) {
    Warning *w = (Warning *)arena_alloc(sizeof *w);
    memset(w, 0, sizeof *w);
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    w->file = l->file;
    w->line = line;
    w->col = col;
    w->code = code;
    w->msg = arena_strdup(msg);
    if (l->last) l->last->next = w;
    else l->first = w;
    l->last = w;
    l->count++;
}

// ---- scopes --------------------------------------------------------------

static void scope_begin(Linter *l) {
    vec_push(l->marks, l->bindings.len);
    l->depth++;
}

static void scope_end(Linter *l) {
    if (l->marks.len) l->bindings.len = l->marks.data[--l->marks.len];
    l->depth--;
}

// Declares a name in the innermost scope, warning when it hides a live
// binding: a parameter of the function being walked, or a module-level name.
// Those two are the cases where the reader almost certainly did not mean it.
// Reusing a name in a sibling scope, or in a function nested elsewhere, is
// ordinary code and is not reported.
static void declare(Linter *l, const char *name, int line, int col, bool parameter) {
    if (!name || !name[0]) return;
    int own_start = l->marks.len ? l->marks.data[l->marks.len - 1] : 0;
    for (int i = own_start - 1; i >= 0; i--) {
        const LintBinding *b = &l->bindings.data[i];
        if (strcmp(b->name, name) != 0) continue;
        if (b->parameter)
            add_warning(l, line, col, LN_SHADOW,
                        "'%s' shadows the parameter '%s' declared at the head of "
                        "this function",
                        name, name);
        else if (b->scope == SC_MODULE)
            add_warning(l, line, col, LN_SHADOW,
                        "'%s' shadows the module-level '%s' declared earlier", name,
                        name);
        break;
    }
    LintBinding b;
    b.name = name;
    b.scope = l->depth <= 1 ? SC_MODULE : (l->depth == 2 ? SC_FUNCTION : SC_BLOCK);
    b.parameter = parameter;
    vec_push(l->bindings, b);
}

static void unused(Linter *l, Sym *sym, const char *name, int line, int col) {
    if (!sym || sym->refs > 0) return;
    if (!name || !name[0] || name[0] == '_') return;
    add_warning(l, line, col, LN_UNUSED, "'%s' is never used", name);
}

// A second, much narrower walk for the one rule that needs the analyser's
// answer: whether anything reads a name. It runs after analysis, so it does
// not need scopes -- only the declarations and their symbols.
static void unused_walk(Linter *l, Node *n);

static void unused_walk_body(Linter *l, NodeVec *body) {
    for (int i = 0; i < body->len; i++) unused_walk(l, body->data[i]);
}

static void unused_walk_fn(Linter *l, FnNode *fn) {
    if (!fn) return;
    for (int i = 0; i < fn->params.len; i++) {
        Param *p = fn->params.data[i];
        unused(l, p->sym, p->name, p->line, p->col);
    }
    unused_walk(l, fn->body);
}

static void unused_walk_expr(Linter *l, Node *n) {
    if (!n) return;
    // Only function expressions and arrow bodies can hide a declaration the
    // statement walk does not reach.
    switch (n->kind) {
    case N_FN:
        unused_walk_fn(l, n->as.fnExpr.fn);
        return;
    case N_ASSIGN:
        unused_walk_expr(l, n->as.assign.value);
        return;
    case N_CALL:
        for (int i = 0; i < n->as.call.args.len; i++)
            unused_walk_expr(l, n->as.call.args.data[i]);
        return;
    case N_OBJECT:
        for (int i = 0; i < n->as.objectLit.values.len; i++)
            unused_walk_expr(l, n->as.objectLit.values.data[i]);
        return;
    case N_ARRAY:
        for (int i = 0; i < n->as.block.items.len; i++)
            unused_walk_expr(l, n->as.block.items.data[i]);
        return;
    case N_BLOCK:
        unused_walk(l, n);
        return;
    default:
        return;
    }
}

static void unused_walk(Linter *l, Node *n) {
    if (!n) return;
    switch (n->kind) {
    case N_BLOCK:
        unused_walk_body(l, &n->as.block.items);
        return;
    case N_DECL:
        unused(l, n->as.decl.sym, n->as.decl.name, n->line, n->col);
        unused_walk_expr(l, n->as.decl.init);
        return;
    case N_DESTRUCTURE:
        unused_walk_body(l, &n->as.destructure.items);
        return;
    case N_FOR_OF:
        unused(l, n->as.forOf.sym, n->as.forOf.name, n->line, n->col);
        unused_walk(l, n->as.forOf.body);
        return;
    case N_FOR:
        unused_walk(l, n->as.forLoop.init);
        unused_walk(l, n->as.forLoop.body);
        return;
    case N_IF:
        unused_walk(l, n->as.ifs.then);
        unused_walk(l, n->as.ifs.els);
        return;
    case N_WHILE:
        unused_walk(l, n->as.whileLoop.body);
        return;
    case N_DO_WHILE:
        unused_walk(l, n->as.doWhile.body);
        return;
    case N_TRY:
        unused_walk(l, n->as.tryStmt.body);
        if (n->as.tryStmt.handler) {
            if (n->as.tryStmt.param && !block_is_empty(n->as.tryStmt.handler))
                unused(l, n->as.tryStmt.sym, n->as.tryStmt.param, n->line, n->col);
            unused_walk(l, n->as.tryStmt.handler);
        }
        unused_walk(l, n->as.tryStmt.finalizer);
        return;
    case N_SWITCH:
        for (int i = 0; i < n->as.switchStmt.cases.len; i++)
            unused_walk(l, n->as.switchStmt.cases.data[i]);
        return;
    case N_CASE:
        unused_walk_body(l, &n->as.caseClause.body);
        return;
    case N_EXPR_STMT:
        unused_walk_expr(l, n->as.exprStmt.expr);
        return;
    case N_FN_DECL:
        if (!n->as.fnDecl.exported)
            unused(l, n->as.fnDecl.fn->sym, n->as.fnDecl.fn->name,
                   n->as.fnDecl.fn->line, n->as.fnDecl.fn->col);
        unused_walk_fn(l, n->as.fnDecl.fn);
        return;
    case N_CLASS_DECL:
        for (int i = 0; i < n->as.classDecl.cls->methods.len; i++)
            unused_walk_fn(l, n->as.classDecl.cls->methods.data[i]);
        return;
    case N_DEFER:
        unused_walk(l, n->as.deferStmt.body);
        return;
    case N_RETURN:
        unused_walk_expr(l, n->as.ret.arg);
        return;
    default:
        unused_walk_expr(l, n);
        return;
    }
}

// ---- structural checks ---------------------------------------------------

static bool node_terminates(const Node *n) {
    if (!n) return false;
    switch (n->kind) {
    case N_RETURN:
    case N_THROW:
    case N_BREAK:
    case N_CONTINUE:
        return true;
    case N_BLOCK:
        for (int i = 0; i < n->as.block.items.len; i++)
            if (node_terminates(n->as.block.items.data[i])) return true;
        return false;
    case N_IF:
        return n->as.ifs.els && node_terminates(n->as.ifs.then) &&
               node_terminates(n->as.ifs.els);
    default:
        return false;
    }
}

static bool is_hoisted(const Node *n) {
    return n && (n->kind == N_FN_DECL || n->kind == N_CLASS_DECL ||
                 n->kind == N_IFACE_DECL || n->kind == N_EMPTY);
}

// Statements after a terminator in the same block never run. Function and
// class declarations are hoisted, so they are not reported.
static void check_reachability(Linter *l, const Node *block) {
    bool dead = false;
    for (int i = 0; i < block->as.block.items.len; i++) {
        const Node *n = block->as.block.items.data[i];
        if (dead && !is_hoisted(n)) {
            add_warning(l, n->line, n->col, LN_UNREACHABLE,
                        "unreachable: this statement follows a return, throw, "
                        "break or continue");
            return; // one warning per block is enough
        }
        if (node_terminates(n)) dead = true;
    }
}

static bool same_target(const Node *a, const Node *b) {
    if (!a || !b || a->kind != b->kind) return false;
    if (a->kind == N_NAME) {
        const Sym *sa = a->as.name.sym;
        const Sym *sb = b->as.name.sym;
        if (sa && sb) return sa == sb;
        return a->as.name.value && b->as.name.value &&
               strcmp(a->as.name.value, b->as.name.value) == 0;
    }
    if (a->kind == N_MEMBER)
        return a->as.member.prop && b->as.member.prop &&
               strcmp(a->as.member.prop, b->as.member.prop) == 0 &&
               same_target(a->as.member.object, b->as.member.object);
    if (a->kind == N_THIS) return true;
    return false;
}

static bool block_is_empty(const Node *n) {
    if (!n || n->kind != N_BLOCK) return false;
    for (int i = 0; i < n->as.block.items.len; i++)
        if (n->as.block.items.data[i]->kind != N_EMPTY) return false;
    return true;
}

// ---- the walk ------------------------------------------------------------

static void visit_expr(Linter *l, Node *n);

static void visit_function(Linter *l, FnNode *fn) {
    if (!fn) return;
    scope_begin(l);
    // The function's own name is not re-declared here: it is already a
    // binding in the scope the function was declared in, and declaring it
    // twice would report every function as shadowing itself.
    for (int i = 0; i < fn->params.len; i++) {
        Param *p = fn->params.data[i];
        declare(l, p->name, p->line, p->col, true);
        visit_expr(l, p->def);
    }
    if (fn->body) visit_expr(l, fn->body);
    scope_end(l);
}

static void visit_stmt(Linter *l, Node *n) {
    if (!n) return;
    switch (n->kind) {
    case N_BLOCK:
        scope_begin(l);
        check_reachability(l, n); // before analysis prunes the dead statements
        for (int i = 0; i < n->as.block.items.len; i++)
            visit_stmt(l, n->as.block.items.data[i]);
        scope_end(l);
        break;
    case N_EXPR_STMT:
        visit_expr(l, n->as.exprStmt.expr);
        break;
    case N_DECL:
        visit_expr(l, n->as.decl.init); // the initialiser runs outside the binding
        declare(l, n->as.decl.name, n->line, n->col, false);
        break;
    case N_FN_DECL: {
        FnNode *fn = n->as.fnDecl.fn;
        declare(l, fn->name, fn->line, fn->col, false);
        visit_function(l, fn);
        break;
    }
    case N_CLASS_DECL: {
        ClassDecl *cls = n->as.classDecl.cls;
        declare(l, cls->name, cls->line, cls->col, false);
        for (int i = 0; i < cls->fields.len; i++)
            visit_expr(l, cls->fields.data[i]->init);
        for (int i = 0; i < cls->statics.len; i++)
            visit_expr(l, cls->statics.data[i]->init);
        for (int i = 0; i < cls->methods.len; i++) visit_function(l, cls->methods.data[i]);
        break;
    }
    case N_IFACE_DECL:
        declare(l, n->as.ifaceDecl.iface->name, n->line, n->col, false);
        break;
    case N_IF:
        visit_expr(l, n->as.ifs.cond);
        visit_stmt(l, n->as.ifs.then);
        visit_stmt(l, n->as.ifs.els);
        break;
    case N_WHILE:
        visit_expr(l, n->as.whileLoop.cond);
        visit_stmt(l, n->as.whileLoop.body);
        break;
    case N_DO_WHILE:
        visit_stmt(l, n->as.doWhile.body);
        visit_expr(l, n->as.doWhile.cond);
        break;
    case N_FOR:
        scope_begin(l);
        visit_stmt(l, n->as.forLoop.init);
        visit_expr(l, n->as.forLoop.cond);
        visit_expr(l, n->as.forLoop.update);
        visit_stmt(l, n->as.forLoop.body);
        scope_end(l);
        break;
    case N_FOR_OF:
        visit_expr(l, n->as.forOf.iter);
        scope_begin(l);
        declare(l, n->as.forOf.name, n->line, n->col, false);
        visit_stmt(l, n->as.forOf.body);
        scope_end(l);
        break;
    case N_SWITCH:
        visit_expr(l, n->as.switchStmt.disc);
        scope_begin(l);
        for (int i = 0; i < n->as.switchStmt.cases.len; i++)
            visit_stmt(l, n->as.switchStmt.cases.data[i]);
        scope_end(l);
        break;
    case N_CASE:
        visit_expr(l, n->as.caseClause.test);
        scope_begin(l);
        for (int i = 0; i < n->as.caseClause.body.len; i++)
            visit_stmt(l, n->as.caseClause.body.data[i]);
        scope_end(l);
        break;
    case N_DESTRUCTURE:
        for (int i = 0; i < n->as.destructure.items.len; i++)
            visit_stmt(l, n->as.destructure.items.data[i]);
        break;
    case N_RETURN:
        visit_expr(l, n->as.ret.arg);
        break;
    case N_THROW:
        visit_expr(l, n->as.throwStmt.arg);
        break;
    case N_TRY: {
        visit_stmt(l, n->as.tryStmt.body);
        Node *handler = n->as.tryStmt.handler;
        if (handler) {
            bool empty = block_is_empty(handler);
            if (empty)
                add_warning(l, n->line, n->col, LN_EMPTY_CATCH,
                            "empty catch: the error is swallowed and nothing is "
                            "recorded");
            scope_begin(l);
            if (n->as.tryStmt.param)
                declare(l, n->as.tryStmt.param, n->line, n->col, false);
            visit_stmt(l, handler);
            scope_end(l);
        }
        visit_stmt(l, n->as.tryStmt.finalizer);
        break;
    }
    case N_DEFER:
        visit_stmt(l, n->as.deferStmt.body);
        break;
    default:
        visit_expr(l, n);
        break;
    }
}

static void visit_expr(Linter *l, Node *n) {
    if (!n) return;
    switch (n->kind) {
    case N_ASSIGN:
        if (!n->as.assign.compound &&
            same_target(n->as.assign.target, n->as.assign.value))
            add_warning(l, n->line, n->col, LN_SELF_ASSIGN,
                        "self-assignment: this statement assigns a value to itself");
        visit_expr(l, n->as.assign.target);
        visit_expr(l, n->as.assign.value);
        break;
    case N_BINARY:
    case N_LOGICAL:
        visit_expr(l, n->as.binary.left);
        visit_expr(l, n->as.binary.right);
        break;
    case N_UNARY:
        visit_expr(l, n->as.unary.arg);
        break;
    case N_POSTFIX:
        visit_expr(l, n->as.postfix.arg);
        break;
    case N_TERNARY:
        visit_expr(l, n->as.ternary.cond);
        visit_expr(l, n->as.ternary.then);
        visit_expr(l, n->as.ternary.els);
        break;
    case N_CALL:
        visit_expr(l, n->as.call.callee);
        for (int i = 0; i < n->as.call.args.len; i++)
            visit_expr(l, n->as.call.args.data[i]);
        break;
    case N_NEW:
        visit_expr(l, n->as.newExpr.callee);
        for (int i = 0; i < n->as.newExpr.args.len; i++)
            visit_expr(l, n->as.newExpr.args.data[i]);
        break;
    case N_MEMBER:
        visit_expr(l, n->as.member.object);
        break;
    case N_INDEX:
        visit_expr(l, n->as.index.object);
        visit_expr(l, n->as.index.index);
        break;
    case N_ARRAY:
        for (int i = 0; i < n->as.block.items.len; i++)
            visit_expr(l, n->as.block.items.data[i]);
        break;
    case N_OBJECT:
        for (int i = 0; i < n->as.objectLit.values.len; i++)
            visit_expr(l, n->as.objectLit.values.data[i]);
        break;
    case N_SPREAD:
        visit_expr(l, n->as.spread.arg);
        break;
    case N_TEMPLATE:
        for (int i = 0; i < n->as.templateLit.parts.len; i++)
            visit_expr(l, n->as.templateLit.parts.data[i]);
        break;
    case N_FN:
        visit_function(l, n->as.fnExpr.fn);
        break;
    case N_BLOCK:
    case N_IF:
        visit_stmt(l, n);
        break;
    case N_AWAIT:
        visit_expr(l, n->as.awaitExpr.arg);
        break;
    case N_YIELD:
        visit_expr(l, n->as.yieldExpr.arg);
        break;
    case N_CHECK:
        visit_expr(l, n->as.check.expr);
        break;
    case N_INSTANCEOF:
        visit_expr(l, n->as.instanceOf.value);
        break;
    case N_BORROW:
        visit_expr(l, n->as.borrow.expr);
        break;
    case N_OPT_CHAIN:
        visit_expr(l, n->as.optChain.expr);
        break;
    case N_SUPER_CALL:
        for (int i = 0; i < n->as.superCall.args.len; i++)
            visit_expr(l, n->as.superCall.args.data[i]);
        break;
    case N_REST:
        visit_expr(l, n->as.rest.source);
        break;
    case N_NAMED_ARG:
        visit_expr(l, n->as.namedArg.value);
        break;
    case N_IMPORT_EXPR:
        visit_expr(l, n->as.importExpr.spec);
        break;
    default:
        break;
    }
}

// ---- driver --------------------------------------------------------------

int collect_sources(const char *path, StrVec *files);

static void lint_program(const char *path) {
    Program prog;
    memset(&prog, 0, sizeof prog);
    g_err_file = path;
    Module *m = module_load(&prog, path, NULL, 0, 0);
    prog.mainModule = m;
    if (g_parse_errors > 0) return;

    Linter l;
    memset(&l, 0, sizeof l);
    l.file = path;

    // The structural rules run on the tree as written: analysis deletes
    // unreachable statements and rewrites assignments, so after it there is
    // nothing left to warn about.
    scope_begin(&l);
    for (int i = 0; i < m->body.len; i++) visit_stmt(&l, m->body.data[i]);
    scope_end(&l);

    Analyzed analyzed;
    memset(&analyzed, 0, sizeof analyzed);
    analyze(&prog, &analyzed);
    for (int i = 0; i < m->body.len; i++) unused_walk(&l, m->body.data[i]);

    // Report top to bottom: the structural walk and the unused walk each walk
    // the file in their own order.
    Warning **sorted = (Warning **)arena_alloc(sizeof(Warning *) * (size_t)(l.count + 1));
    int n = 0;
    for (Warning *w = l.first; w; w = w->next) sorted[n++] = w;
    for (int i = 1; i < n; i++) {
        Warning *key = sorted[i];
        int j = i - 1;
        while (j >= 0 && (sorted[j]->line > key->line ||
                          (sorted[j]->line == key->line && sorted[j]->col > key->col))) {
            sorted[j + 1] = sorted[j];
            j--;
        }
        sorted[j + 1] = key;
    }
    for (int i = 0; i < n; i++)
        fprintf(stderr, "%s:%d:%d: warning: %s [%s]\n", sorted[i]->file, sorted[i]->line,
                sorted[i]->col, sorted[i]->msg, CODE_NAMES[sorted[i]->code]);
    g_lint_warnings += l.count;
}

// One file, with its own error frame: a diagnostic unwinds to here and the
// next file still gets linted.
static int lint_one(const char *path) {
    ErrFrame frame;
    if (ERR_TRY(frame)) {
        ERR_END(frame);
        if (g_err_line > 0)
            fprintf(stderr, "%s:%d:%d: %s\n", g_err_file ? g_err_file : path, g_err_line,
                    g_err_col, g_err_msg);
        else
            fprintf(stderr, "%s: %s\n", path, g_err_msg);
        return 2;
    }
    lint_program(path);
    ERR_END(frame);
    return 0;
}

static const char *LINT_USAGE =
    "Usage: tandem lint [--deny] <file-or-directory>...\n"
    "\n"
    "Reports warnings for code that is legal but probably not intended: an\n"
    "unused binding, unreachable code, self-assignment, an empty catch that\n"
    "swallows its error, and a local that shadows a parameter or a module-level\n"
    "name. Warnings do not change the exit status unless --deny is given.\n"
    "\n"
    "Options\n"
    "  --deny        exit 1 when there is at least one warning\n"
    "  -h, --help    show this message\n";

int lint_command(int argc, char **argv) {
    bool deny = false;
    StrVec files;
    memset(&files, 0, sizeof files);
    int status = 0;
    for (int i = 0; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--deny") == 0) {
            deny = true;
        } else if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            fputs(LINT_USAGE, stdout);
            return 0;
        } else if (arg[0] == '-' && arg[1] != 0) {
            fprintf(stderr, "tandem lint: unknown option %s\n\n%s", arg, LINT_USAGE);
            return 2;
        } else if (collect_sources(arg, &files) == 2) {
            status = 2;
        }
    }
    if (files.len == 0) {
        if (status == 0) fputs(LINT_USAGE, stdout);
        return status ? status : 2;
    }
    for (int i = 0; i < files.len; i++)
        if (lint_one(files.data[i]) != 0 && status == 0) status = 2;
    if (status) return status;
    if (g_lint_warnings > 0 && deny) return 1;
    return 0;
}
