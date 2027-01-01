// Analyser: resolves names, infers what it can about types, and rewrites the
// tree for the code generator.
//
// Pass 1 (Resolver) builds scopes and symbols and rejects what can be rejected
// without types: undefined names, redeclarations, use before declaration,
// assignment to const, and yield/await/break/continue/return out of context.
// It runs over every module: declarations are hoisted first, then imports are
// bound to the exporting module's symbols, then class hierarchies are
// linked, and only then are bodies resolved.
//
// Pass 2 (Analyzer) runs to a fixpoint, because a symbol's type depends on
// every write to it and those writes depend on other symbols. Each round it
// computes static types, folds constants, deletes dead code, and wraps values
// in `check` nodes wherever a run-time type check is still needed. A check is
// dropped when the value's type provably satisfies the annotation, and turned
// into a compile error when it provably cannot.
//
// Array element types are deliberately treated as unknown: an array can be
// mutated through `push`, so the compiler never trusts an element's type for
// unboxing or for skipping a check.

#include <errno.h>
#include <stdlib.h>
#include "ast.h"
#include "builtins.h"

// ---- scopes --------------------------------------------------------------

Scope *scope_new(Scope *parent, FnNode *fn, ScopeKind kind) {
    Scope *s = (Scope *)arena_alloc(sizeof(Scope));
    memset(s, 0, sizeof *s);
    s->parent = parent;
    s->fn = fn;
    s->kind = kind;
    s->module = parent ? parent->module : NULL;
    return s;
}

Sym *scope_lookup_local(Scope *scope, const char *name) {
    int at = strmap_get(&scope->index, name);
    if (at < 0) return NULL;
    return scope->syms.data[at].sym;
}

Sym *scope_lookup(Scope *scope, const char *name) {
    for (Scope *s = scope; s; s = s->parent) {
        Sym *sym = scope_lookup_local(s, name);
        if (sym) return sym;
    }
    return NULL;
}

// ---- pass 1: scopes and symbols ------------------------------------------

typedef struct {
    Program *prog;
    SymVec syms;
    int nextId;
    FnVec fnStack;
    int loopDepth;
    int switchDepth;
    int stmtIdx;
    Module *mod;
    ClassDecl *cls; // the class whose member is being resolved, if any
    TypeParamVec tpStack; // generic type parameters in scope, innermost last
} Resolver;

static void resolve_stmts(Resolver *R, NodeVec *body, Scope *scope, bool declared);
static void resolve_stmt(Resolver *R, Node *st, Scope *scope, bool block_item);
static void resolve_expr(Resolver *R, Node *e, Scope *scope, bool is_callee);
static void resolve_fn(Resolver *R, FnNode *fn, Scope *scope);
static void resolve_class(Resolver *R, ClassDecl *cls, Scope *scope);
static void resolve_ann(Resolver *R, TypeAnn *ann, Scope *scope);
static void resolve_alias(Resolver *R, TypeAlias *alias);

static Sym *sym_new(Resolver *R, const char *name, SymKind kind, TypeAnn *ann,
                    int declIdx, Scope *scope) {
    Sym *s = (Sym *)arena_alloc(sizeof(Sym));
    memset(s, 0, sizeof *s);
    s->id = R->nextId++;
    s->name = arena_strdup(name);
    s->kind = kind;
    s->ann = ann;
    s->ty = ann ? ann_to_ty(ann) : T_unknown;
    s->isConst = kind == SYM_CONST;
    s->scope = scope;
    s->declIdx = declIdx;
    s->checkedArray =
        ann && ann->kind == ANN_ARRAY ? ann->as.array.of : NULL;
    vec_push(R->syms, s);
    return s;
}

// `this` was a keyword and is not one now: a class member names its receiver
// as its first parameter and writes that name. A program that still writes
// `this` is refused once, at the keyword, with what to write instead.
static void reject_this(const char *name, int line, int col) {
    if (strcmp(name, "this") != 0) return;
    compile_error(line, col,
                  "'this' is not a keyword in tandem: a class member names its "
                  "receiver as its first parameter, 'fn area(self: Shape)', and the "
                  "body writes 'self'");
}

static Sym *sym_add(Resolver *R, const char *name, SymKind kind, TypeAnn *ann,
                    int declIdx, Scope *scope, int line, int col) {
    reject_this(name, line, col);
    if (scope_lookup_local(scope, name))
        compile_error(line, col,
                      "'%s' is already declared in this scope; rename one of them, or "
                      "reuse the existing declaration",
                      name);
    Sym *s = sym_new(R, name, kind, ann, declIdx, scope);
    Binding binding = {s->name, s};
    strmap_put(&scope->index, name, scope->syms.len);
    vec_push(scope->syms, binding);
    return s;
}

// The receiver of a member body: its first parameter, when that parameter's
// type is the class (or interface) that declares the member. The instance
// arrives as the call's receiver, so the parameter names it without being an
// argument, and it leaves the parameter list the call sites are checked
// against.
static Param *take_receiver(ParamVec *params, ClassDecl *cls, IfaceDecl *iface) {
    if (!params->len || !params->data[0]->ann) return NULL;
    Ty *t = ann_to_ty(params->data[0]->ann);
    if (cls) {
        if (t->k != TY_CLASS || t->cls != cls) return NULL;
    } else if (t->k != TY_INTERFACE || t->iface != iface) {
        return NULL;
    }
    Param *p = params->data[0];
    p->isReceiver = true;
    for (int i = 1; i < params->len; i++) params->data[i - 1] = params->data[i];
    params->len--;
    return p;
}

static FnNode *member_fn(Resolver *R, ClassDecl *cls, const char *name, bool is_static,
                         bool is_ctor, bool is_field_init, bool is_static_init,
                         int line, int col);
static void resolve_class(Resolver *R, ClassDecl *cls, Scope *scope);

// ---- the classes the runtime provides -------------------------------------
//
// `Error` and `Date` are real classes, declared here instead of in source,
// whose class object and constructor are made at start-up by the runtime.
// Everything a reader does with them -- `new Error(...)`, `extends Error`,
// `instanceof Date`, `d.getMonth()`, `Date.parse(...)` -- therefore goes
// through the ordinary class machinery, and only the places that would
// generate code for a class object check `isNative`: `emit_class` builds no
// object, `read_sym` reads the class from `nativeGlobal`, the `new`/`super`
// paths route to the runtime constructor, and a call to a native method (static
// or not) dispatches by name. The runtime side lives with the code that
// implements it: `tandem_errors_init` in runtime/objects.c, `tandem_date_init`
// in runtime/builtins.c.

typedef struct {
    const char *name;
    PrimName prim;
} NativeFieldSpec;

// A parameter list: the first `minParams` are required and the rest optional,
// or -- with `rest` -- the last declared name collects everything after it.
typedef struct {
    const char *const *params;
    int nparams;
    int minParams;
    bool rest;
} NativeParams;

typedef struct {
    const char *name;
    PrimName ret; // PRIM_VOID for "returns nothing"
    bool isStatic;
    NativeParams params;
} NativeMethodSpec;

typedef struct {
    const char *name;
    const char *global; // the runtime symbol holding the class object
    const NativeFieldSpec *fields;
    int nfields;
    NativeParams ctor; // nparams < 0 for a class with no constructor of its own
    const NativeMethodSpec *methods;
    int nmethods;
} NativeClassSpec;

static void add_native_params(Resolver *R, FnNode *fn, NativeParams spec) {
    for (int i = 0; i < spec.nparams; i++) {
        Param *p = (Param *)arena_alloc(sizeof(Param));
        memset(p, 0, sizeof *p);
        p->name = arena_strdup(spec.params[i]);
        p->ann = ann_prim(PRIM_UNKNOWN);
        p->rest = spec.rest && i == spec.nparams - 1;
        p->optional = !p->rest && i >= spec.minParams;
        vec_push(fn->params, p);
    }
}

static ClassDecl *declare_native_class(Resolver *R, Scope *root,
                                       const NativeClassSpec *spec) {
    Program *prog = R->prog;
    ClassDecl *cls = (ClassDecl *)arena_alloc(sizeof(ClassDecl));
    memset(cls, 0, sizeof *cls);
    cls->name = arena_strdup(spec->name);
    cls->isNative = true;
    cls->nativeGlobal = spec->global;
    cls->mod = prog->modules.len ? prog->modules.data[0] : NULL;
    cls->classId = prog->nextClassId++;
    cls->idAssigned = true;

    for (int i = 0; i < spec->nfields; i++) {
        ClassField *f = (ClassField *)arena_alloc(sizeof(ClassField));
        memset(f, 0, sizeof *f);
        f->name = arena_strdup(spec->fields[i].name);
        f->ann = ann_prim(spec->fields[i].prim);
        f->index = i;
        f->access = ACCESS_PUBLIC;
        vec_push(cls->fields, f);
    }

    Module *saved = R->mod;
    R->mod = cls->mod;
    if (spec->ctor.nparams >= 0) {
        FnNode *ctor =
            member_fn(R, cls, "constructor", false, true, false, false, 0, 0);
        add_native_params(R, ctor, spec->ctor);
        cls->ctor = ctor;
    }
    for (int i = 0; i < spec->nmethods; i++) {
        const NativeMethodSpec *m = &spec->methods[i];
        FnNode *fn = member_fn(R, cls, m->name, m->isStatic, false, false, false, 0, 0);
        add_native_params(R, fn, m->params);
        if (m->ret != PRIM_VOID) fn->ret = ann_prim(m->ret);
        vec_push(cls->methods, fn);
    }
    resolve_class(R, cls, root);
    R->mod = saved;

    Sym *s = sym_add(R, cls->name, SYM_CLASS, NULL, -1, root, 0, 0);
    s->cls = cls;
    s->ty = T_object;
    s->isConst = true;
    s->needsGlobal = true;
    cls->sym = s;
    vec_push(prog->classes, cls);
    return cls;
}

static void declare_builtin_classes(Resolver *R, Scope *root) {
    // `.message` is `unknown` rather than `string` because the runtime coerces
    // whatever it is given, the way `String(e)` does; `.name` and `.stack` are
    // strings the constructor fills in.
    static const NativeFieldSpec ERROR_FIELDS[] = {{"message", PRIM_UNKNOWN},
                                                   {"name", PRIM_STRING},
                                                   {"stack", PRIM_STRING},
                                                   {"cause", PRIM_UNKNOWN}};
    static const char *const ERROR_CTOR[] = {"message", "options"};
    static const char *const ERROR_VALUE[] = {"value"};
    static const NativeMethodSpec ERROR_METHODS[] = {
        {"toString", PRIM_STRING, false, {NULL, 0, 0, false}},
        // `Error.isError(v)`: whether the value is an error, whatever class it
        // was raised as. A static on Error, found through the parent chain, so
        // the seven subclasses answer it too.
        {"isError", PRIM_BOOLEAN, true, {ERROR_VALUE, 1, 1, false}},
    };
    static const NativeClassSpec ERROR = {
        "Error", "tandem_Error_class", ERROR_FIELDS, 4, {ERROR_CTOR, 2, 0, false},
        ERROR_METHODS, 2};

    // `Date` is one number: milliseconds since the epoch. The getters are all
    // zero-argument (the local set reads through the platform's timezone, the
    // UTC set reads `gmtime_r`). The statics are the four entry points that
    // used to hang off the host object, plus the two clocks and the duration
    // formatter that turn a measurement into text.
    static const NativeFieldSpec DATE_FIELDS[] = {{"time", PRIM_F64}};
    static const char *const DATE_CTOR[] = {"args"};
    static const char *const PARSE[] = {"text"};
    static const char *const MS[] = {"ms"};
    static const char *const SEC_MS[] = {"seconds", "milliseconds"};
    static const char *const MIN_SEC_MS[] = {"minutes", "seconds", "milliseconds"};
    static const char *const HOUR_MIN_SEC_MS[] = {"hours", "minutes", "seconds",
                                                  "milliseconds"};
    static const char *const MONTH_DAY[] = {"month", "day"};
    static const char *const YEAR_MONTH_DAY[] = {"year", "month", "day"};
    static const char *const PATTERN[] = {"pattern"};
    static const char *const UTC[] = {"year", "month", "day", "hour", "minute",
                                      "second", "millisecond"};
    static const NativeMethodSpec DATE_METHODS[] = {
        {"now", PRIM_F64, true, {NULL, 0, 0, false}},
        {"parse", PRIM_F64, true, {PARSE, 1, 1, false}},
        {"UTC", PRIM_F64, true, {UTC, 7, 1, false}},
        {"toISOString", PRIM_STRING, true, {MS, 1, 0, false}},
        {"iso", PRIM_STRING, true, {MS, 1, 0, false}},
        {"monotonicMs", PRIM_F64, true, {NULL, 0, 0, false}},
        {"duration", PRIM_STRING, true, {MS, 1, 1, false}},
        {"since", PRIM_F64, true, {MS, 1, 1, false}},
        {"getTime", PRIM_F64, false, {NULL, 0, 0, false}},
        {"valueOf", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getTimezoneOffset", PRIM_F64, false, {NULL, 0, 0, false}},
        // The deprecated pair: `getYear` reads the year as an offset from 1900
        // inside the twentieth century and as the year itself outside it, and
        // `setYear` is its inverse. Kept because reference code calls them.
        {"getYear", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getFullYear", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getMonth", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getDate", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getDay", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getHours", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getMinutes", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getSeconds", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getMilliseconds", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getUTCFullYear", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getUTCMonth", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getUTCDate", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getUTCDay", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getUTCHours", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getUTCMinutes", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getUTCSeconds", PRIM_F64, false, {NULL, 0, 0, false}},
        {"getUTCMilliseconds", PRIM_F64, false, {NULL, 0, 0, false}},
        {"toISOString", PRIM_STRING, false, {NULL, 0, 0, false}},
        {"toString", PRIM_STRING, false, {NULL, 0, 0, false}},
        {"toJSON", PRIM_UNKNOWN, false, {NULL, 0, 0, false}},
        {"toUTCString", PRIM_STRING, false, {NULL, 0, 0, false}},
        {"toGMTString", PRIM_STRING, false, {NULL, 0, 0, false}},
        {"setTime", PRIM_F64, false, {MS, 1, 1, false}},

        {"setMilliseconds", PRIM_F64, false, {MS, 1, 1, false}},
        {"setUTCSeconds", PRIM_F64, false, {SEC_MS, 2, 1, false}},
        {"setUTCMilliseconds", PRIM_F64, false, {MS, 1, 1, false}},
        {"setUTCMinutes", PRIM_F64, false, {MIN_SEC_MS, 3, 1, false}},
        {"setUTCHours", PRIM_F64, false, {HOUR_MIN_SEC_MS, 4, 1, false}},
        {"setUTCDate", PRIM_F64, false, {MS, 1, 1, false}},
        {"setUTCMonth", PRIM_F64, false, {MONTH_DAY, 2, 1, false}},
        {"setUTCFullYear", PRIM_F64, false, {YEAR_MONTH_DAY, 3, 1, false}},
        {"setFullYear", PRIM_F64, false, {YEAR_MONTH_DAY, 3, 1, false}},
        {"setYear", PRIM_F64, false, {MS, 1, 1, false}},
        {"setMonth", PRIM_F64, false, {MONTH_DAY, 2, 1, false}},
        {"setHours", PRIM_F64, false, {HOUR_MIN_SEC_MS, 4, 1, false}},
        {"setSeconds", PRIM_F64, false, {SEC_MS, 2, 1, false}},
        {"setDate", PRIM_F64, false, {MS, 1, 1, false}},
        {"setMinutes", PRIM_F64, false, {MIN_SEC_MS, 3, 1, false}},
        {"toDateString", PRIM_STRING, false, {NULL, 0, 0, false}},
        {"toTimeString", PRIM_STRING, false, {NULL, 0, 0, false}},
        {"format", PRIM_STRING, false, {PATTERN, 1, 1, false}},
        {"formatUtc", PRIM_STRING, false, {PATTERN, 1, 1, false}},
    };
    static const NativeClassSpec DATE = {
        "Date", "tandem_Date_class", DATE_FIELDS, 1, {DATE_CTOR, 1, 0, true},
        DATE_METHODS, (int)(sizeof DATE_METHODS / sizeof DATE_METHODS[0])};

    // Builder: the growable text buffer (runtime/builder.c). append takes a
    // string and returns the receiver; take hands the backing string over and
    // resets; toString leaves the builder usable; len counts code points.
    static const char *const BLD_PART[] = {"part"};
    static const NativeMethodSpec BUILDER_METHODS[] = {
        {"append", PRIM_UNKNOWN, false, {BLD_PART, 1, 1, false}},
        {"clear", PRIM_VOID, false, {NULL, 0, 0, false}},
        {"len", PRIM_F64, false, {NULL, 0, 0, false}},
        {"toString", PRIM_STRING, false, {NULL, 0, 0, false}},
        {"take", PRIM_STRING, false, {NULL, 0, 0, false}},
    };
    static const NativeClassSpec BUILDER = {
        "Builder", "tandem_Builder_class", NULL, 0, {NULL, 0, 0, false},
        BUILDER_METHODS, (int)(sizeof BUILDER_METHODS / sizeof BUILDER_METHODS[0])};

    ClassDecl *error = declare_native_class(R, root, &ERROR);
    declare_native_class(R, root, &DATE);
    declare_native_class(R, root, &BUILDER);

    // The seven classes a program catches by name are subclasses of Error, so
    // `instanceof` walks to it and every field and method is the error's own.
    static const struct {
        const char *name;
        const char *global;
    } NAMED_ERRORS[] = {
        {"TypeError", "tandem_TypeError_class"},
        {"RangeError", "tandem_RangeError_class"},
        {"SyntaxError", "tandem_SyntaxError_class"},
        {"ReferenceError", "tandem_ReferenceError_class"},
        {"EvalError", "tandem_EvalError_class"},
        {"URIError", "tandem_URIError_class"},
        {"AggregateError", "tandem_AggregateError_class"},
    };
    for (size_t i = 0; i < sizeof NAMED_ERRORS / sizeof NAMED_ERRORS[0]; i++) {
        NativeClassSpec spec = {"", "", NULL, 0, {ERROR_CTOR, 2, 0, false}, NULL, 0};
        spec.name = NAMED_ERRORS[i].name;
        spec.global = NAMED_ERRORS[i].global;
        ClassDecl *cls = declare_native_class(R, root, &spec);
        cls->parent = error;
    }
}

// The host namespace names declare_builtins installs: one list for the
// analyzer and for a reader that lists the names it would resolve.
static const char *const HOST_NAMES[] = {"Math", "JSON", "Promise",
                                         "terminal", "base64", "gzip",
                                         "zlib", "stream", "tar", "zip", "lz4", "snappy", "zstd", "xz", "crush", "csv", "toml", "cbor", "msgpack", "yaml", "proto", "md", "TOON", "image", "canvas", "crypto",
                                         "memory", "log", "unicode", "sqlite", "tui",
                                         "net", "http", "ws", "h2", "fs",                                             "os", "path", "url", "process", "dns",
                                         "Object", "Array", "env", "argv", "dyn",
                                         "Map", "Set", "URLSearchParams", NULL};

const char *const *builtin_host_names(void) { return HOST_NAMES; }

static void declare_builtins(Resolver *R, Scope *root) {
    for (int i = 0; i < N_BUILTINS; i++) {
        const BuiltinInfo *info = &BUILTINS[i];
        Sym *s = sym_add(R, info->name, SYM_BUILTIN, NULL, -1, root, 0, 0);
        s->builtinId = info->id;
        s->ty = ty_fn(NULL, 0, info->ret(), false, false);
        s->isConst = true;
    }
    for (int i = 0; HOST_NAMES[i]; i++) {
        Sym *s = sym_add(R, HOST_NAMES[i], SYM_HOST, NULL, -1, root, 0, 0);
        s->hostName = arena_strdup(HOST_NAMES[i]);
        // `argv` is a real array; `env` reads like an object of strings.
        s->ty = strcmp(HOST_NAMES[i], "argv") == 0 ? ty_array(T_string) : T_object;
        s->isConst = true;
    }
    declare_builtin_classes(R, root);
}

// ---- exports and imports -------------------------------------------------

// The symbol a module exports under `name`, resolving re-exports on demand.
// `export { x }` may name something the module imported, so a spec that is
// not declared locally falls back to the module's own imports.
static Sym *export_sym(Resolver *R, Module *m, const char *name) {
    ExportSpec *spec = NULL;
    for (int i = 0; i < m->exports.len; i++) {
        if (strcmp(m->exports.data[i]->name, name) == 0) {
            spec = m->exports.data[i];
            break;
        }
    }
    if (!spec) {
        // `export * from "./m"`: anything the source module exports is
        // re-exported unless a local export already claims the name.
        for (int i = 0; i < m->exports.len; i++) {
            ExportSpec *star = m->exports.data[i];
            if (!star->wildcard || !star->from || star->resolving) continue;
            if (strcmp(name, "default") == 0) continue;
            star->resolving = true;
            Sym *s = export_sym(R, star->from, name);
            star->resolving = false;
            if (s) return s;
        }
        return NULL;
    }
    if (spec->namespace) {
        if (!spec->sym) {
            Sym *s = sym_new(R, spec->name, SYM_MODULE, NULL, -1, m->scope);
            s->module = spec->from;
            s->ty = T_object;
            s->isConst = true;
            spec->sym = s;
        }
        return spec->sym;
    }
    if (spec->sym) return spec->sym;
    if (spec->resolving) return NULL;
    spec->resolving = true;
    Sym *s = NULL;
    if (spec->from) {
        s = export_sym(R, spec->from, spec->local);
    } else {
        s = scope_lookup_local(m->scope, spec->local);
        if (!s) {
            for (int i = 0; i < m->imports.len && !s; i++) {
                ImportSpec *imp = m->imports.data[i];
                if (!imp->target) continue;
                if (imp->kind == IMPORT_NAMED) {
                    for (int j = 0; j < imp->names.len; j++) {
                        if (strcmp(imp->names.data[j].name, spec->local) == 0) {
                            s = export_sym(R, imp->target, imp->names.data[j].name);
                            break;
                        }
                    }
                } else if (imp->kind == IMPORT_DEFAULT &&
                           strcmp(imp->nsName, spec->local) == 0) {
                    s = export_sym(R, imp->target, "default");
                }
            }
        }
    }
    spec->resolving = false;
    if (s) spec->sym = s;
    return s;
}

static void add_export(Module *m, const char *name, const char *local,
                       Module *from, int line, int col) {
    ExportSpec *spec = (ExportSpec *)arena_alloc(sizeof(ExportSpec));
    memset(spec, 0, sizeof *spec);
    spec->name = arena_strdup(name);
    spec->local = arena_strdup(local);
    spec->from = from;
    spec->line = line;
    spec->col = col;
    vec_push(m->exports, spec);
}

static void bind_import(Scope *scope, const char *name, Sym *sym, int line, int col) {
    if (scope_lookup_local(scope, name))
        compile_error(line, col,
                      "'%s' is imported here, but this module already declares it; "
                      "rename one of them, or import it under an alias",
                      name);
    Binding binding = {arena_strdup(name), sym};
    strmap_put(&scope->index, name, scope->syms.len);
    vec_push(scope->syms, binding);
}

static void declare_module(Resolver *R, Module *m) {
    // Errors raised while a module is being declared name that module's file,
    // not whichever module happened to be resolved last: a duplicate in this
    // file is this file's mistake.
    R->mod = m;
    g_err_file = m->path;
    Scope *scope = scope_new(R->prog->root, NULL, SCOPE_MODULE);
    scope->module = m;
    m->scope = scope;
    for (int idx = 0; idx < m->body.len; idx++) {
        Node *st = m->body.data[idx];
        switch (st->kind) {
            case N_FN_DECL: {
                FnNode *fn = st->as.fnDecl.fn;
                const char *name = fn->name ? fn->name : "<default>";
                Sym *s = sym_add(R, name, SYM_FN, NULL, idx, scope, st->line, st->col);
                s->fn = fn;
                fn->sym = s;
                if (st->as.fnDecl.exported) {
                    if (st->as.fnDecl.isDefault)
                        add_export(m, "default", name, NULL, st->line, st->col);
                    else
                        add_export(m, name, name, NULL, st->line, st->col);
                }
                break;
            }
            case N_CLASS_DECL: {
                ClassDecl *cls = st->as.classDecl.cls;
                const char *name = cls->name;
                Sym *s = sym_add(R, name, SYM_CLASS, NULL, idx, scope, st->line, st->col);
                s->cls = cls;
                s->ty = T_object;
                s->isConst = true;
                // A class object is created once and read from anywhere
                // (constructors, `new`, `instanceof`, `super`), so it always
                // lives in a module-level cell.
                s->needsGlobal = true;
                cls->sym = s;
                vec_push(R->prog->classes, cls);
                if (st->as.classDecl.exported) {
                    if (st->as.classDecl.isDefault)
                        add_export(m, "default", name, NULL, st->line, st->col);
                    else
                        add_export(m, name, name, NULL, st->line, st->col);
                }
                break;
            }
            case N_EXTERN_DECL: {
                FnNode *fn = st->as.externDecl.fn;
                Sym *s = sym_add(R, fn->name, SYM_FN, NULL, idx, scope, st->line, st->col);
                s->fn = fn;
                fn->sym = s;
                s->isConst = true;
                // One -l<name> per declared library, in declaration order. "c"
                // is the C library, which every program is already linked
                // against, so it needs no flag.
                if (strcmp(fn->externLib, "c") != 0 && !fn->externLazy) {
                    bool seen = false;
                    for (int i = 0; i < R->prog->externLibs.len; i++)
                        if (strcmp(R->prog->externLibs.data[i], fn->externLib) == 0) seen = true;
                    if (!seen) vec_push(R->prog->externLibs, fn->externLib);
                }
                if (st->as.externDecl.exported)
                    add_export(m, fn->name, fn->name, NULL, st->line, st->col);
                break;
            }
            case N_EXTERN_MODULE: {
                ExternModule *em = st->as.externModule.mod;
                Module *synth = (Module *)calloc(1, sizeof(Module));
                if (!synth) fatal_error("out of memory");
                synth->path = em->path;
                synth->prog = R->prog;
                synth->isCAbiModule = true;
                synth->id = -1;
                synth->scope = scope_new(R->prog->root, NULL, SCOPE_MODULE);
                synth->scope->module = synth;
                em->nsModule = synth;
                em->id = R->nextId++;
                for (int k = 0; k < em->nfns; k++) {
                    FnNode *fn = em->fns[k];
                    Sym *fs = sym_new(R, fn->name, SYM_FN, NULL, -1, synth->scope);
                    fs->fn = fn;
                    fs->isConst = true;
                    fn->sym = fs;
                    ExportSpec *spec = (ExportSpec *)calloc(1, sizeof(ExportSpec));
                    if (!spec) fatal_error("out of memory");
                    spec->name = fn->name;
                    spec->local = fn->name;
                    spec->sym = fs;
                    spec->line = fn->line;
                    spec->col = fn->col;
                    vec_push(synth->exports, spec);
                }
                Sym *ns = sym_add(R, em->name, SYM_MODULE, NULL, idx, scope, st->line,
                                  st->col);
                ns->module = synth;
                ns->isConst = true;
                ns->ty = T_object;
                break;
            }
            case N_IFACE_DECL: {
                IfaceDecl *iface = st->as.ifaceDecl.iface;
                Sym *s =
                    sym_add(R, iface->name, SYM_INTERFACE, NULL, idx, scope, st->line, st->col);
                s->iface = iface;
                s->ty = T_object;
                s->isConst = true;
                iface->sym = s;
                if (st->as.ifaceDecl.exported)
                    add_export(m, iface->name, iface->name, NULL, st->line, st->col);
                break;
            }
            case N_TYPE_ALIAS: {
                // A type alias is erased, so it exports a name for the
                // checker and nothing for the program: `import { Id }` and
                // `ns.Id` in an annotation both reach it, and neither reaches
                // the namespace object as a value.
                TypeAlias *alias = st->as.typeAlias.alias;
                if (st->as.typeAlias.exported)
                    add_export(m, alias->name, alias->name, NULL, st->line, st->col);
                break;
            }
            case N_DECL: {
                Sym *s = sym_add(R, st->as.decl.name,
                                 st->as.decl.isConst ? SYM_CONST : SYM_LET,
                                 st->as.decl.ann, idx, scope, st->line, st->col);
                st->as.decl.sym = s;
                if (st->as.decl.ann && st->as.decl.ann->kind == ANN_ENUM)
                    st->as.decl.ann->as.en.decl->sym = s;
                if (st->as.decl.exported) {
                    if (st->as.decl.isDefault)
                        add_export(m, "default", st->as.decl.name, NULL, st->line, st->col);
                    else
                        add_export(m, st->as.decl.name, st->as.decl.name, NULL, st->line,
                                   st->col);
                }
                break;
            }
            default:
                break;
        }
    }
}

// Bind a module's imports, then resolve its exports. Order does not matter
// between modules: export_sym resolves what it needs on demand, so import
// cycles are fine.
static void link_module(Resolver *R, Module *m) {
    R->mod = m;
    g_err_file = m->path;
    for (int i = 0; i < m->exports.len; i++) {
        ExportSpec *spec = m->exports.data[i];
        if (spec->wildcard) continue;
        for (int j = 0; j < i; j++) {
            if (m->exports.data[j]->wildcard) continue;
            if (strcmp(m->exports.data[j]->name, spec->name) == 0)
                compile_error(spec->line, spec->col,
                              "'%s' is exported more than once; remove one export",
                              spec->name);
        }
    }
    for (int i = 0; i < m->imports.len; i++) {
        ImportSpec *spec = m->imports.data[i];
        Module *target = spec->target;
        if (!target)
            compile_error(spec->line, spec->col,
                          "Cannot find module '%s'; check the path and file name, or "
                          "install the package that provides it",
                          spec->path);
        switch (spec->kind) {
            case IMPORT_NAMED:
                for (int j = 0; j < spec->names.len; j++) {
                    ImportName *n = &spec->names.data[j];
                    Sym *s = export_sym(R, target, n->name);
                    if (!s)
                        compile_error(spec->line, spec->col,
                                      "Module '%s' does not export '%s'; check the name, "
                                      "or add 'export' to its declaration in that module",
                                      spec->path, n->name);
                    n->sym = s;
                    bind_import(m->scope, n->alias ? n->alias : n->name, s, spec->line,
                                spec->col);
                }
                break;
            case IMPORT_DEFAULT: {
                Sym *s = export_sym(R, target, "default");
                if (!s)
                    compile_error(spec->line, spec->col,
                                  "Module '%s' has no default export; import a named "
                                  "export with '{ name }', or add 'export default' to "
                                  "the value",
                                  spec->path);
                bind_import(m->scope, spec->nsName, s, spec->line, spec->col);
                break;
            }
            case IMPORT_NAMESPACE: {
                Sym *s = sym_add(R, spec->nsName, SYM_MODULE, NULL, -1, m->scope,
                                 spec->line, spec->col);
                s->module = target;
                s->ty = T_object;
                s->isConst = true;
                break;
            }
            case IMPORT_SIDE_EFFECT:
                break;
        }
    }
    for (int i = 0; i < m->exports.len; i++) {
        ExportSpec *spec = m->exports.data[i];
        if (spec->wildcard) continue;
        Sym *s = export_sym(R, m, spec->name);
        if (!s) {
            if (spec->from)
                compile_error(spec->line, spec->col,
                              "Module '%s' does not export '%s'; check the name, or add "
                              "'export' to its declaration in that module",
                              module_basename(spec->from), spec->local);
            compile_error(spec->line, spec->col,
                          "Cannot export '%s': it is not declared in this module; "
                          "declare it above the export, or fix the name",
                          spec->local);
        }
        spec->sym = s;
        if (strcmp(spec->name, "default") == 0) m->defaultSym = s;
    }
}

// Flattens a module's exports, wildcard re-exports included, into the list of
// names its namespace object exposes. A module reached twice through a cycle
// contributes once.
static bool ns_export_named(ExportEntryVec *out, const char *name) {
    for (int i = 0; i < out->len; i++)
        if (strcmp(out->data[i].name, name) == 0) return true;
    return false;
}

static void collect_ns_exports(Resolver *R, Module *m, ExportEntryVec *out,
                               ModuleVec *stack) {
    for (int i = 0; i < stack->len; i++)
        if (stack->data[i] == m) return;
    vec_push(*stack, m);
    for (int i = 0; i < m->exports.len; i++) {
        ExportSpec *spec = m->exports.data[i];
        if (spec->wildcard || ns_export_named(out, spec->name)) continue;
        Sym *s = export_sym(R, m, spec->name);
        // An exported type alias is a name for the checker only; a namespace
        // object holds values, so the namespace does not carry it.
        if (s && s->kind == SYM_ALIAS) continue;
        if (s) {
            ExportEntry entry = {spec->name, s, spec->line, spec->col};
            vec_push(*out, entry);
        }
    }
    for (int i = 0; i < m->exports.len; i++) {
        ExportSpec *spec = m->exports.data[i];
        if (!spec->wildcard || !spec->from) continue;
        int before = out->len;
        collect_ns_exports(R, spec->from, out, stack);
        // A wildcard re-export does not forward `default`.
        for (int j = before; j < out->len; j++) {
            if (strcmp(out->data[j].name, "default") == 0) {
                for (int k = j; k + 1 < out->len; k++) out->data[k] = out->data[k + 1];
                out->len--;
                j--;
            }
        }
    }
    stack->len--;
}

// ---- class hierarchies ---------------------------------------------------
static Sym *lookup_type_name(Resolver *R, Scope *scope, const char *qname, int line, int col) {
    const char *dot = strrchr(qname, '.');
    Sym *s = NULL;
    if (dot) {
        char *ns = arena_strndup(qname, (size_t)(dot - qname));
        Sym *n = scope_lookup(scope, ns);
        if (n && n->kind == SYM_MODULE) s = export_sym(R, n->module, dot + 1);
    } else {
        s = scope_lookup(scope, qname);
    }
    if (!s)
        compile_error(line, col,
                      "Unknown type '%s'; check the spelling, or declare it with 'class "
                      "%s', 'interface %s' or 'type %s = ...'",
                      qname, qname, qname, qname);
    return s;
}

static void resolve_hierarchy(Resolver *R) {
    Program *prog = R->prog;
    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        for (int j = 0; j < m->body.len; j++) {
            Node *st = m->body.data[j];
            if (st->kind != N_CLASS_DECL) continue;
            ClassDecl *cls = st->as.classDecl.cls;
            if (cls->parentName) {
                Sym *s = lookup_type_name(R, m->scope, cls->parentName, cls->line, cls->col);
                if (s->kind != SYM_CLASS)
                    compile_error(cls->line, cls->col, "'%s' is not a class; extend a class, not an interface or a value",
                                  cls->parentName);
                cls->parent = s->cls;
            }
        }
    }
    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        for (int j = 0; j < m->body.len; j++) {
            Node *st = m->body.data[j];
            if (st->kind != N_CLASS_DECL) continue;
            ClassDecl *cls = st->as.classDecl.cls;
            for (ClassDecl *k = cls->parent; k; k = k->parent) {
                if (k == cls)
                    compile_error(cls->line, cls->col,
                                  "Cyclic inheritance involving '%s'; remove one of the extends links that closes the cycle", cls->name);
            }
        }
    }
    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        for (int j = 0; j < m->body.len; j++) {
            Node *st = m->body.data[j];
            if (st->kind == N_CLASS_DECL) {
                ClassDecl *cls = st->as.classDecl.cls;
                cls->classId = prog->nextClassId++;
                cls->idAssigned = true;
                for (int k = 0; k < cls->ifaceNames.len; k++) {
                    Sym *s = lookup_type_name(R, m->scope, cls->ifaceNames.data[k],
                                              cls->line, cls->col);
                    if (s->kind != SYM_INTERFACE)
                        compile_error(cls->line, cls->col, "'%s' is not an interface; implement an interface declared with 'interface'",
                                      cls->ifaceNames.data[k]);
                    vec_push(cls->ifaces, s->iface);
                }
            } else if (st->kind == N_IFACE_DECL) {
                st->as.ifaceDecl.iface->id = prog->nextIfaceId++;
            }
        }
    }
}

// The program is closed once every body is resolved, so the compiler can see
// every override, nested classes included. A member that a subclass
// redeclares has to be dispatched at run time; one that nothing redeclares can
// be called directly.
static void mark_overrides(Resolver *R) {
    ClassVec *classes = &R->prog->classes;
    for (int i = 0; i < classes->len; i++) {
        ClassDecl *c = classes->data[i];
        for (int k = 0; k < classes->len; k++) {
            ClassDecl *d = classes->data[k];
            if (d == c || !class_is_subclass(d, c)) continue;
            for (int x = 0; x < c->methods.len; x++) {
                FnNode *base = c->methods.data[x];
                if (base->isStatic || base->isCtor) continue;
                for (int y = 0; y < d->methods.len; y++) {
                    FnNode *derived = d->methods.data[y];
                    if (derived->isStatic || derived->isCtor) continue;
                    if (strcmp(base->name, derived->name) == 0) {
                        // A call through the base type hands over the instance;
                        // an override that names no receiver would run without
                        // one, so the pair has to agree.
                        if ((base->recvParam != NULL) != (derived->recvParam != NULL))
                            compile_error(derived->line, derived->col,
                                          "method '%s.%s' must declare its receiver as '%s' to override '%s.%s'",
                                          d->name, derived->name,
                                          str_fmt("self: %s", d->name), c->name,
                                          base->name);
                        base->overridden = true;
                    }
                }
            }
            for (int x = 0; x < c->fields.len; x++) {
                ClassField *base = c->fields.data[x];
                if (base->isStatic) continue;
                // A derived *field* with the same name shadows the base slot
                // rather than replacing it: base-class code keeps addressing
                // its own slot statically, the way field access works in Java
                // and TypeScript. Only a derived method or accessor with the
                // same name makes accesses through the base type dynamic.
                for (int y = 0; y < d->methods.len; y++) {
                    FnNode *derived = d->methods.data[y];
                    if (derived->isStatic || derived->isCtor) continue;
                    if (strcmp(base->name, derived->name) == 0)
                        base->overridden = true;
                }
            }
        }
    }
}

// ---- names ---------------------------------------------------------------

static void add_capture(FnNode *fn, Sym *sym) {
    for (int i = 0; i < fn->captures.len; i++) {
        if (fn->captures.data[i] == sym) return;
    }
    vec_push(fn->captures, sym);
}

// Record that `sym`, owned by `owner` (NULL for a module-level symbol), is
// used by the function currently being resolved. Every function between the
// current one and the owner captures it, so the cell is handed down the
// chain of closures. A class member reaches module-level symbols directly
// through their global cells, so the chain stops there.
static void capture_chain(Resolver *R, Sym *sym, FnNode *owner) {
    for (int i = R->fnStack.len - 1; i >= 0; i--) {
        FnNode *f = R->fnStack.data[i];
        if (f == owner) break;
        if (!owner && f->owner) break;
        sym->captured = true;
        add_capture(f, sym);
    }
}

static void resolve_name_ref(Resolver *R, Sym *sym, Scope *scope, bool is_callee) {
    sym->refs++;
    if (is_callee) sym->callSites++;
    else sym->escapes = true;

    // A namespace is not stored anywhere: using it as a value calls the module's
    // namespace constructor.
    if (sym->kind == SYM_MODULE) return;

    if (sym->scope->kind == SCOPE_MODULE) {
        if (R->cls) {
            sym->needsGlobal = true;
            return;
        }
        if (R->fnStack.len > 0 || sym->scope->module != R->mod)
            sym->needsGlobal = true;
        capture_chain(R, sym, NULL);
        return;
    }
    if (sym->kind == SYM_BUILTIN || sym->kind == SYM_HOST) return;
    // A symbol that lives in a global cell is read through that cell
    // everywhere; it is never captured into a closure.
    if (sym->needsGlobal) return;
    FnNode *fn = R->fnStack.len ? R->fnStack.data[R->fnStack.len - 1] : NULL;
    if (sym->scope->fn != fn) capture_chain(R, sym, sym->scope->fn);
}

static void resolve_ann(Resolver *R, TypeAnn *ann, Scope *scope) {
    if (!ann) return;
    switch (ann->kind) {
        case ANN_PRIM:
        case ANN_ENUM:
            return;
        case ANN_ARRAY:
            resolve_ann(R, ann->as.array.of, scope);
            return;
        case ANN_TUPLE:
            for (int i = 0; i < ann->as.tuple.n; i++)
                resolve_ann(R, ann->as.tuple.elems[i], scope);
            return;
        case ANN_UNION:
            for (int i = 0; i < ann->as.uni.n; i++)
                resolve_ann(R, ann->as.uni.options[i], scope);
            return;
        case ANN_FN:
            for (int i = 0; i < ann->as.fn.nparams; i++)
                resolve_ann(R, ann->as.fn.params[i], scope);
            resolve_ann(R, ann->as.fn.ret, scope);
            return;
        case ANN_NAMED: {
            if (ann->as.named.tparam) return;
            if (ann->as.named.cls || ann->as.named.iface || ann->as.named.record) {
                for (int i = 0; i < ann->as.named.targs.len; i++)
                    resolve_ann(R, ann->as.named.targs.data[i], scope);
                return;
            }
            for (int i = R->tpStack.len - 1; i >= 0; i--) {
                if (strcmp(R->tpStack.data[i]->name, ann->as.named.name) == 0) {
                    ann->as.named.tparam = R->tpStack.data[i];
                    for (int k = 0; k < ann->as.named.targs.len; k++)
                        resolve_ann(R, ann->as.named.targs.data[k], scope);
                    return;
                }
            }
            // `Record<K, V>` is the builtin index-signature type, unless the
            // program declares its own class or interface by that name.
            if (strcmp(ann->as.named.name, "Record") == 0 &&
                !scope_lookup(scope, "Record")) {
                if (ann->as.named.targs.len != 2)
                    compile_error(ann->line, ann->col,
                                  "'Record' expects 2 type arguments but got %d; write Record<K, V>",
                                  ann->as.named.targs.len);
                ann->as.named.record = true;
                for (int i = 0; i < ann->as.named.targs.len; i++)
                    resolve_ann(R, ann->as.named.targs.data[i], scope);
                Ty *key = ann_to_ty(ann->as.named.targs.data[0]);
                bool key_ok = key->k == TY_STRING || key->k == TY_NUMBER ||
                              key->k == TY_PARAM || key->k == TY_UNKNOWN;
                if (key->k == TY_UNION) {
                    key_ok = true;
                    for (int i = 0; i < key->noptions; i++) {
                        TyKind k = key->options[i]->k;
                        if (k != TY_STRING && k != TY_NUMBER && k != TY_PARAM &&
                            k != TY_UNKNOWN)
                            key_ok = false;
                    }
                }
                if (!key_ok)
                    compile_error(ann->line, ann->col,
                                  "Record keys must be strings or numbers, not %s; use string or number keys",
                                  ty_name(key));
                return;
            }
            Sym *s = lookup_type_name(R, scope, ann->as.named.name, ann->line, ann->col);
            for (int i = 0; i < ann->as.named.targs.len; i++)
                resolve_ann(R, ann->as.named.targs.data[i], scope);
            if (s->kind == SYM_CONST && s->ann && s->ann->kind == ANN_ENUM) {
                // The name of an enum is a type: `const c: Color = ...`.
                EnumDecl *decl = s->ann->as.en.decl;
                ann->kind = ANN_ENUM;
                ann->as.en.decl = decl;
                return;
            }
            if (s->kind == SYM_CLASS) ann->as.named.cls = s->cls;
            else if (s->kind == SYM_INTERFACE) ann->as.named.iface = s->iface;
            else if (s->kind == SYM_ALIAS) {
                TypeAlias *alias = s->alias;
                resolve_alias(R, alias);
                int want = alias->tparams.len;
                int got = ann->as.named.targs.len;
                if (want != got)
                    compile_error(ann->line, ann->col,
                                  "Type alias '%s' expects %d type argument%s but got %d; pass the number of type arguments the alias declares",
                                  alias->name, want, want == 1 ? "" : "s", got);
                ann->as.named.alias = alias;
                if (want == 0) {
                    ann->as.named.aliasTy = alias->ty;
                } else {
                    Ty **args = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)got);
                    for (int i = 0; i < got; i++)
                        args[i] = ann_to_ty(ann->as.named.targs.data[i]);
                    ann->as.named.aliasTy = ty_subst(alias->ty, &alias->tparams, args);
                }
            } else {
                compile_error(ann->line, ann->col,
                              "Unknown type '%s'; check the spelling, or declare it "
                              "with 'class %s', 'interface %s' or 'type %s = ...'",
                              ann->as.named.name, ann->as.named.name,
                              ann->as.named.name, ann->as.named.name);
            }
            return;
        }
    }
}

// ---- statements ----------------------------------------------------------

static void resolve_stmts(Resolver *R, NodeVec *body, Scope *scope, bool declared) {
    int outer_idx = R->stmtIdx;
    if (!declared) {
        for (int idx = 0; idx < body->len; idx++) {
            Node *st = body->data[idx];
            if (st->kind == N_FN_DECL) {
                FnNode *fn = st->as.fnDecl.fn;
                Sym *sym = sym_add(R, fn->name, SYM_FN, NULL, idx, scope, st->line, st->col);
                sym->fn = fn;
                fn->sym = sym;
            } else if (st->kind == N_DECL) {
                st->as.decl.sym =
                    sym_add(R, st->as.decl.name,
                            st->as.decl.isConst ? SYM_CONST : SYM_LET, st->as.decl.ann,
                            idx, scope, st->line, st->col);
            } else if (st->kind == N_DESTRUCTURE) {
                for (int k = 0; k < st->as.destructure.items.len; k++) {
                    Node *item = st->as.destructure.items.data[k];
                    // `sym->scope != scope` is a second resolution of the same
                    // statement -- a constructor is resolved once as the class's
                    // constructor and once as a method -- and the names have to
                    // enter the new scope, or the body cannot see them.
                    if (item->kind != N_DECL ||
                        (item->as.decl.sym && item->as.decl.sym->scope == scope))
                        continue;
                    item->as.decl.sym =
                        sym_add(R, item->as.decl.name,
                                item->as.decl.isConst ? SYM_CONST : SYM_LET,
                                item->as.decl.ann, idx, scope, item->line,
                                item->col);
                }
            } else if (st->kind == N_CLASS_DECL) {
                // A class inside a block: block-scoped like a let, but the
                // class object lives in a global cell, exactly as a top-level
                // class does. Methods get `self` = the class (static) or the
                // instance, never the method closure, so a class value must be
                // reachable without closure cells; and instance checks refer
                // to it from annotations and `instanceof` anywhere.
                ClassDecl *cls = st->as.classDecl.cls;
                if (!cls->sym) {
                    Sym *s = sym_add(R, cls->name, SYM_CLASS, NULL, idx, scope,
                                     st->line, st->col);
                    s->cls = cls;
                    s->ty = T_object;
                    s->isConst = true;
                    s->needsGlobal = true;
                    cls->sym = s;
                    vec_push(R->prog->classes, cls);
                }
            } else if (st->kind == N_IFACE_DECL) {
                compile_error(st->line, st->col,
                              "Interface declarations must be at the top level of a file; move the interface to the top level");
            }
        }
    }
    for (int idx = 0; idx < body->len; idx++) {
        R->stmtIdx = idx;
        resolve_stmt(R, body->data[idx], scope, true);
    }
    R->stmtIdx = outer_idx;
}

static void resolve_stmt_inner(Resolver *R, Node *st, Scope *scope, bool block_item) {
    switch (st->kind) {
        case N_EMPTY:
            return;
        case N_FN_DECL:
            if (!block_item)
                compile_error(st->line, st->col,
                              "Function declarations must be inside a block; wrap the function in a block");
            resolve_fn(R, st->as.fnDecl.fn, scope);
            return;
        case N_CLASS_DECL:
            if (!block_item)
                compile_error(st->line, st->col,
                              "Class declarations must be inside a block; wrap the class in a block");
            resolve_class(R, st->as.classDecl.cls, scope);
            return;
        case N_TYPE_ALIAS:
            return; // resolved with the other aliases, before the statements
        case N_EXTERN_DECL:
            // Its signature is written in C types, so there is nothing here to
            // resolve: the module-level pass registered the name.
            if (!block_item)
                compile_error(st->line, st->col,
                              "Extern declarations must be at the top level of a file; move the extern declaration to the top level");
            return;
        case N_EXTERN_MODULE: {
            if (!block_item)
                compile_error(st->line, st->col,
                              "Extern declarations must be at the top level of a file");
            ExternModule *em = st->as.externModule.mod;
            for (int k = 0; k < em->nfns; k++) {
                FnNode *fn = em->fns[k];
                if (fn->params.len > 6)
                    compile_error(fn->line, fn->col,
                                  "Declared function '%s' has more than six parameters; the C "
                                  "ABI passes at most six",
                                  fn->name);
                for (int i = 0; i < fn->params.len; i++) {
                    Param *param = fn->params.data[i];
                    resolve_ann(R, param->ann, scope);
                    if (param->rest)
                        compile_error(param->line, param->col,
                                      "A rest parameter cannot cross a C ABI boundary: the C "
                                      "signature has a fixed arity");
                    if (param->ann && param->ann->kind == ANN_FN)
                        compile_error(param->line, param->col,
                                      "Parameter '%s' of declared function '%s' is a callback: "
                                      "a C function pointer is passed by a C host to an "
                                      "exported function, not declared on the Tandem side",
                                      param->name, fn->name);
                    CAbiKind elem;
                    int kk = param->ann ? cabi_kind_ann(param->ann, &elem) : -1;
                    if (kk < 0 || kk == CABIK_VOID)
                        compile_error(param->line, param->col,
                                      "Parameter '%s' of declared function '%s' has type %s, "
                                      "which has no C ABI spelling here; the C ABI passes "
                                      "i8..u64, f64, boolean, char, string, cstring, ptr and "
                                      "scalar arrays",
                                      param->name, fn->name,
                                      param->ann ? ann_to_string(param->ann)
                                                 : "no annotation");
                }
                resolve_ann(R, fn->ret, scope);
                CAbiKind relem;
                int rk = fn->ret ? cabi_kind_ann(fn->ret, &relem) : -1;
                if (rk < 0)
                    compile_error(fn->line, fn->col,
                                  "Declared function '%s' returns %s, which has no C ABI "
                                  "spelling here; the C ABI returns i8..u64, f64, boolean, "
                                  "char, string, cstring, ptr, scalar arrays or void",
                                  fn->name,
                                  fn->ret ? ann_to_string(fn->ret) : "no type");
            }
            return;
        }
        case N_IFACE_DECL: {
            if (!block_item)
                compile_error(st->line, st->col,
                              "Interface declarations must be at the top level of a file; move the interface to the top level");
            IfaceDecl *iface = st->as.ifaceDecl.iface;
            for (int i = 0; i < iface->tparams.len; i++)
                vec_push(R->tpStack, iface->tparams.data[i]);
            for (int i = 0; i < iface->members.len; i++) {
                IfaceMember *member = iface->members.data[i];
                for (int j = 0; j < member->params.len; j++)
                    resolve_ann(R, member->params.data[j]->ann, scope);
                if (member->isMethod)
                    member->recvParam = take_receiver(&member->params, NULL, iface);
                resolve_ann(R, member->ret, scope);
                resolve_ann(R, member->ann, scope);
            }
            R->tpStack.len -= iface->tparams.len;
            return;
        }
        case N_BLOCK: {
            Scope *inner = scope_new(scope, scope->fn, SCOPE_BLOCK);
            resolve_stmts(R, &st->as.block.items, inner, false);
            return;
        }
        case N_EXPR_STMT:
            resolve_expr(R, st->as.exprStmt.expr, scope, false);
            return;
        case N_DECL:
            resolve_ann(R, st->as.decl.ann, scope);
            if (st->as.decl.init) {
                // A function expression takes the name it is declared under, the
                // way the reference infers it: `const f = () => 1` answers "f"
                // from Function#name, and an inline callback answers "".
                if (st->as.decl.init->kind == N_FN && !st->as.decl.init->as.fnExpr.fn->name)
                    st->as.decl.init->as.fnExpr.fn->name = arena_strdup(st->as.decl.name);
                resolve_expr(R, st->as.decl.init, scope, false);
            }
            return;
        case N_DESTRUCTURE:
            for (int i = 0; i < st->as.destructure.items.len; i++) {
                Node *item = st->as.destructure.items.data[i];
                // In a for initializer there was no declaration pre-pass.
                if (item->kind == N_DECL &&
                    (!item->as.decl.sym || item->as.decl.sym->scope != scope))
                    item->as.decl.sym =
                        sym_add(R, item->as.decl.name,
                                item->as.decl.isConst ? SYM_CONST : SYM_LET,
                                item->as.decl.ann, R->stmtIdx, scope, item->line,
                                item->col);
                resolve_stmt(R, item, scope, true);
            }
            return;
        case N_IF:
            resolve_expr(R, st->as.ifs.cond, scope, false);
            resolve_stmt(R, st->as.ifs.then, scope, false);
            if (st->as.ifs.els) resolve_stmt(R, st->as.ifs.els, scope, false);
            return;
        case N_WHILE:
            R->loopDepth++;
            resolve_expr(R, st->as.whileLoop.cond, scope, false);
            resolve_stmt(R, st->as.whileLoop.body, scope, false);
            R->loopDepth--;
            return;
        case N_DO_WHILE:
            R->loopDepth++;
            resolve_stmt(R, st->as.doWhile.body, scope, false);
            resolve_expr(R, st->as.doWhile.cond, scope, false);
            R->loopDepth--;
            return;
        case N_FOR: {
            Scope *inner = scope_new(scope, scope->fn, SCOPE_FOR);
            if (st->as.forLoop.init) {
                Node *init = st->as.forLoop.init;
                if (init->kind == N_DECL) {
                    init->as.decl.sym =
                        sym_add(R, init->as.decl.name,
                                init->as.decl.isConst ? SYM_CONST : SYM_LET,
                                init->as.decl.ann, 0, inner, init->line, init->col);
                }
                resolve_stmt(R, init, inner, false);
            }
            if (st->as.forLoop.cond) resolve_expr(R, st->as.forLoop.cond, inner, false);
            if (st->as.forLoop.update)
                resolve_expr(R, st->as.forLoop.update, inner, false);
            R->loopDepth++;
            resolve_stmt(R, st->as.forLoop.body, inner, false);
            R->loopDepth--;
            return;
        }
        case N_FOR_OF: {
            if (st->as.forOf.isAwait) {
                FnNode *fn =
                    R->fnStack.len ? R->fnStack.data[R->fnStack.len - 1] : NULL;
                if (fn && !fn->isAsync)
                    compile_error(
                        st->line, st->col,
                        "'for await' is only allowed inside an async function; move it into an 'async' function");
            }
            Scope *inner = scope_new(scope, scope->fn, SCOPE_FOR);
            resolve_expr(R, st->as.forOf.iter, scope, false);
            resolve_ann(R, st->as.forOf.ann, scope);
            Sym *sym = sym_add(R, st->as.forOf.name, SYM_FOR_OF_VAR, st->as.forOf.ann, 0,
                               inner, st->line, st->col);
            sym->isConst = st->as.forOf.isConst;
            st->as.forOf.sym = sym;
            R->loopDepth++;
            resolve_stmt(R, st->as.forOf.body, inner, false);
            R->loopDepth--;
            return;
        }
        case N_SWITCH: {
            resolve_expr(R, st->as.switchStmt.disc, scope, false);
            Scope *inner = scope_new(scope, scope->fn, SCOPE_BLOCK);
            R->switchDepth++;
            for (int i = 0; i < st->as.switchStmt.cases.len; i++) {
                Node *clause = st->as.switchStmt.cases.data[i];
                if (clause->as.caseClause.test)
                    resolve_expr(R, clause->as.caseClause.test, inner, false);
                resolve_stmts(R, &clause->as.caseClause.body, inner, false);
            }
            R->switchDepth--;
            return;
        }
        case N_RETURN:
            if (R->fnStack.len == 0)
                compile_error(st->line, st->col,
                              "'return' is only allowed inside a function; move the return into a function");
            if (st->as.ret.arg) resolve_expr(R, st->as.ret.arg, scope, false);
            return;
        case N_THROW:
            resolve_expr(R, st->as.throwStmt.arg, scope, false);
            return;
        case N_DEFER:
            resolve_stmt(R, st->as.deferStmt.body, scope, false);
            return;
        case N_TRY: {
            Scope *inner = scope_new(scope, scope->fn, SCOPE_BLOCK);
            if (st->as.tryStmt.param)
                st->as.tryStmt.sym =
                    sym_add(R, st->as.tryStmt.param, SYM_LET, NULL, 0, inner,
                            st->line, st->col);
            resolve_stmt(R, st->as.tryStmt.body, scope, false);
            if (st->as.tryStmt.handler)
                resolve_stmt(R, st->as.tryStmt.handler, inner, false);
            if (st->as.tryStmt.finalizer)
                resolve_stmt(R, st->as.tryStmt.finalizer, scope, false);
            return;
        }
        case N_BREAK:
            if (!st->as.jump.label && R->loopDepth == 0 && R->switchDepth == 0)
                compile_error(st->line, st->col, "'break' is only allowed inside a loop; move it inside a loop or switch");
            return;
        case N_CONTINUE:
            if (!st->as.jump.label && R->loopDepth == 0)
                compile_error(st->line, st->col,
                              "'continue' is only allowed inside a loop; move it inside a loop");
            return;
        case N_LABEL:
            resolve_stmt(R, st->as.label.stmt, scope, false);
            return;
        default:
            return;
    }
}

static void resolve_stmt(Resolver *R, Node *st, Scope *scope, bool block_item) {
    DEPTH_GUARD(st->line, st->col);
    resolve_stmt_inner(R, st, scope, block_item);
    DEPTH_LEAVE();
}

// ---- classes -------------------------------------------------------------

static FnNode *member_fn(Resolver *R, ClassDecl *cls, const char *name, bool is_static,
                         bool is_ctor, bool is_field_init, bool is_static_init,
                         int line, int col) {
    FnNode *fn = (FnNode *)arena_alloc(sizeof(FnNode));
    memset(fn, 0, sizeof *fn);
    fn->name = arena_strdup(name);
    fn->owner = cls;
    fn->isStatic = is_static;
    fn->isCtor = is_ctor;
    fn->isFieldInit = is_field_init;
    fn->isStaticInit = is_static_init;
    fn->line = line;
    fn->col = col;
    fn->mod = R->mod;
    Node *body = (Node *)arena_alloc(sizeof(Node));
    memset(body, 0, sizeof *body);
    body->kind = N_BLOCK;
    body->line = line;
    body->col = col;
    body->mod = R->mod;
    fn->body = body;
    return fn;
}

static Node *make_node(Resolver *R, NodeKind kind, int line, int col) {
    Node *n = (Node *)arena_alloc(sizeof(Node));
    memset(n, 0, sizeof *n);
    n->kind = kind;
    n->line = line;
    n->col = col;
    n->mod = R->mod;
    return n;
}

static void check_duplicate_members(ClassDecl *cls) {
    // Instance and static members live in separate namespaces. Within one
    // namespace a name may be a field, a method, or a getter/setter pair.
    for (int pass = 0; pass < 2; pass++) {
        bool want_static = pass == 1;
        StrVec names = {NULL, 0, 0};
        IntVec kinds = {NULL, 0, 0};
        IntVec lines = {NULL, 0, 0};
        IntVec cols = {NULL, 0, 0};
        for (int i = 0; i < cls->fields.len; i++) {
            ClassField *f = cls->fields.data[i];
            if (f->isStatic != want_static) continue;
            vec_push(names, f->name);
            vec_push(kinds, 0);
            vec_push(lines, f->line);
            vec_push(cols, f->col);
        }
        for (int i = 0; i < cls->methods.len; i++) {
            FnNode *fn = cls->methods.data[i];
            if (fn->isStatic != want_static || fn->isCtor) continue;
            vec_push(names, fn->name);
            vec_push(kinds, fn->isGetter ? 2 : fn->isSetter ? 3 : 1);
            vec_push(lines, fn->line);
            vec_push(cols, fn->col);
        }
        for (int i = 0; i < names.len; i++) {
            for (int j = 0; j < i; j++) {
                if (strcmp(names.data[i], names.data[j]) != 0) continue;
                int a = kinds.data[i], b = kinds.data[j];
                if ((a == 2 && b == 3) || (a == 3 && b == 2)) continue; // accessor pair
                compile_error(lines.data[i], cols.data[i],
                              "'%s' is declared more than once in class '%s'; rename one of them",
                              names.data[i], cls->name);
            }
        }
    }
}

static void resolve_class(Resolver *R, ClassDecl *cls, Scope *scope) {
    R->cls = cls;
    for (int i = 0; i < cls->tparams.len; i++) vec_push(R->tpStack, cls->tparams.data[i]);
    // Top-level classes were linked up front (so cross-module references
    // work); a class declared inside a block is linked here, where its
    // lexical scope is known.
    if (!cls->idAssigned) {
        cls->idAssigned = true;
        cls->classId = R->prog->nextClassId++;
        if (cls->parentName) {
            Sym *s =
                lookup_type_name(R, scope, cls->parentName, cls->line, cls->col);
            if (s->kind != SYM_CLASS)
                compile_error(cls->line, cls->col, "'%s' is not a class; extend a class, not an interface or a value",
                              cls->parentName);
            cls->parent = s->cls;
            for (ClassDecl *k = cls->parent; k; k = k->parent) {
                if (k == cls)
                    compile_error(cls->line, cls->col,
                                  "Cyclic inheritance involving '%s'; remove one of the extends links that closes the cycle", cls->name);
            }
        }
        for (int k = 0; k < cls->ifaceNames.len; k++) {
            Sym *s = lookup_type_name(R, scope, cls->ifaceNames.data[k], cls->line,
                                      cls->col);
            if (s->kind != SYM_INTERFACE)
                compile_error(cls->line, cls->col, "'%s' is not an interface; implement an interface declared with 'interface'",
                              cls->ifaceNames.data[k]);
            vec_push(cls->ifaces, s->iface);
        }
    }
    if (!cls->targsResolved) {
        cls->targsResolved = true;
        // Type arguments of the base clauses are resolved here, where the
        // class's own type parameters are in scope.
        if (cls->parentTargs.len) {
            int want = cls->parent ? cls->parent->tparams.len : cls->parentTargs.len;
            if ((int)cls->parentTargs.len != want)
                compile_error(cls->line, cls->col,
                              "Class '%s' expects %d type argument%s but got %d; pass the matching type arguments",
                              cls->parentName, want, want == 1 ? "" : "s",
                              (int)cls->parentTargs.len);
            for (int i = 0; i < cls->parentTargs.len; i++)
                resolve_ann(R, cls->parentTargs.data[i], scope);
        }
        for (int i = 0; i < cls->ifaceTargs.len; i++) {
            TypeAnnVec *ta = &cls->ifaceTargs.data[i];
            IfaceDecl *iface = i < cls->ifaces.len ? cls->ifaces.data[i] : NULL;
            // No type arguments means the interface's parameters stay open
            // (every member is permissive), which is the pre-generics rule.
            if (iface && ta->len > 0 && (int)ta->len != iface->tparams.len)
                compile_error(cls->line, cls->col,
                              "Interface '%s' expects %d type argument%s but got %d; pass the matching type arguments",
                              iface->name, iface->tparams.len,
                              iface->tparams.len == 1 ? "" : "s", (int)ta->len);
            TyVec inst = {NULL, 0, 0};
            for (int j = 0; j < ta->len; j++) {
                resolve_ann(R, ta->data[j], scope);
                vec_push(inst, ann_to_ty(ta->data[j]));
            }
            vec_push(cls->ifaceInst, inst);
        }
    }
    check_duplicate_members(cls);
    // A subclass may shadow an inherited field: both slots exist, the base
    // one is reached from base-class code, the derived one from derived code,
    // and a dynamic lookup by name finds the most derived. The base field is
    // marked `overridden` (see mark_overrides), which turns accesses through
    // the base type into dynamic lookups.

    // Synthesised members first, so that `this` inside field initialisers
    // resolves against a real function context.
    FnNode *field_init =
        member_fn(R, cls, "__fieldinit", false, false, true, false, cls->line, cls->col);
    for (int i = 0; i < cls->fields.len; i++) {
        ClassField *f = cls->fields.data[i];
        if (!f->init) continue;
        Node *this_node = make_node(R, N_THIS, f->line, f->col);
        Node *target = make_node(R, N_MEMBER, f->line, f->col);
        target->as.member.object = this_node;
        target->as.member.prop = f->name;
        Node *assign = make_node(R, N_ASSIGN, f->line, f->col);
        assign->as.assign.op = OP_ASSIGN;
        assign->as.assign.target = target;
        assign->as.assign.value = f->init;
        Node *stmt = make_node(R, N_EXPR_STMT, f->line, f->col);
        stmt->as.exprStmt.expr = assign;
        vec_push(field_init->body->as.block.items, stmt);
    }
    cls->fieldInitFn = field_init;

    FnNode *static_init =
        member_fn(R, cls, "__staticinit", true, false, false, true, cls->line, cls->col);
    for (int i = 0; i < cls->statics.len; i++) {
        ClassField *f = cls->statics.data[i];
        if (!f->init) continue;
        Node *this_node = make_node(R, N_THIS, f->line, f->col);
        Node *target = make_node(R, N_MEMBER, f->line, f->col);
        target->as.member.object = this_node;
        target->as.member.prop = f->name;
        Node *assign = make_node(R, N_ASSIGN, f->line, f->col);
        assign->as.assign.op = OP_ASSIGN;
        assign->as.assign.target = target;
        assign->as.assign.value = f->init;
        Node *stmt = make_node(R, N_EXPR_STMT, f->line, f->col);
        stmt->as.exprStmt.expr = assign;
        vec_push(static_init->body->as.block.items, stmt);
    }
    cls->staticInitFn = static_init;

    if (cls->ctor) {
        cls->ctorFn = cls->ctor;
    } else {
        // No constructor: a base class gets an empty one, a derived class
        // gets one that forwards every argument to its parent.
        FnNode *ctor = member_fn(R, cls, "constructor", false, true, false, false,
                                 cls->line, cls->col);
        ctor->isSynthetic = true;
        if (cls->parentName) {
            Param *param = (Param *)arena_alloc(sizeof(Param));
            memset(param, 0, sizeof *param);
            param->name = arena_strdup("args");
            param->rest = true;
            param->line = cls->line;
            param->col = cls->col;
            vec_push(ctor->params, param);
            Node *name = make_node(R, N_NAME, cls->line, cls->col);
            name->as.name.value = param->name;
            Node *spread = make_node(R, N_SPREAD, cls->line, cls->col);
            spread->as.spread.arg = name;
            Node *call = make_node(R, N_SUPER_CALL, cls->line, cls->col);
            call->as.superCall.cls = cls;
            vec_push(call->as.superCall.args, spread);
            Node *stmt = make_node(R, N_EXPR_STMT, cls->line, cls->col);
            stmt->as.exprStmt.expr = call;
            vec_push(ctor->body->as.block.items, stmt);
        }
        cls->ctorFn = ctor;
    }

    for (int i = 0; i < cls->fields.len; i++) resolve_ann(R, cls->fields.data[i]->ann, scope);
    for (int i = 0; i < cls->statics.len; i++) resolve_ann(R, cls->statics.data[i]->ann, scope);
    resolve_fn(R, field_init, scope);
    resolve_fn(R, static_init, scope);
    resolve_fn(R, cls->ctorFn, scope);

    for (int i = 0; i < cls->methods.len; i++) {
        FnNode *fn = cls->methods.data[i];
        if (fn->isAbstract) {
            for (int j = 0; j < fn->params.len; j++)
                resolve_ann(R, fn->params.data[j]->ann, scope);
            if (!fn->isStatic) fn->recvParam = take_receiver(&fn->params, cls, NULL);
            resolve_ann(R, fn->ret, scope);
            continue;
        }
        resolve_fn(R, fn, scope);
    }
    R->tpStack.len -= cls->tparams.len;
    R->cls = NULL;
}

static void resolve_fn(Resolver *R, FnNode *fn, Scope *scope) {
    Scope *fn_scope = scope_new(scope, fn, SCOPE_FUNCTION);
    ClassDecl *saved_cls = R->cls;
    if (!fn->owner) R->cls = NULL;
    vec_push(R->fnStack, fn);
    for (int i = 0; i < fn->tparams.len; i++)
        vec_push(R->tpStack, fn->tparams.data[i]);
    if (!fn->isDecl && fn->name && !fn->owner) {
        Sym *self = sym_add(R, fn->name, SYM_FN, NULL, -1, fn_scope, fn->line, fn->col);
        self->fn = fn;
        fn->sym = self;
    }
    if (fn->recvParam) {
        // The receiver is resolved again with the body when the same member is
        // reached twice (the constructor is both the class's own and one of its
        // methods), and it left the parameter list the first time.
        Param *rp = fn->recvParam;
        rp->sym = sym_add(R, rp->name, SYM_PARAM, rp->ann, -1, fn_scope, rp->line,
                          rp->col);
        if (rp->ann) rp->sym->ty = ann_to_ty(rp->ann);
    }
    for (int i = 0; i < fn->params.len; i++) {
        Param *p = fn->params.data[i];
        p->sym = sym_add(R, p->name, SYM_PARAM, p->ann, -1, fn_scope, p->line, p->col);
        resolve_ann(R, p->ann, fn_scope);
        // The annotation may name a type parameter, which is only known now.
        if (p->ann) p->sym->ty = ann_to_ty(p->ann);
        if (p->def) resolve_expr(R, p->def, fn_scope, false);
    }
    if (!fn->recvParam && fn->owner && !fn->isStatic && !fn->isFieldInit &&
        !fn->isStaticInit)
        fn->recvParam = take_receiver(&fn->params, fn->owner, NULL);
    if (fn->isGetter && fn->params.len != 0)
        compile_error(fn->line, fn->col,
                      "A getter takes only its receiver, not an argument; remove the argument");
    if (fn->isSetter && fn->params.len != 1)
        compile_error(fn->line, fn->col,
                      "A setter takes its receiver and one value; pass exactly one value");
    resolve_ann(R, fn->ret, fn_scope);
    resolve_stmts(R, &fn->body->as.block.items, fn_scope, false);
    R->tpStack.len -= fn->tparams.len;
    R->fnStack.len--;
    R->cls = saved_cls;
}

// ---- expressions ---------------------------------------------------------

static void resolve_expr_inner(Resolver *R, Node *e, Scope *scope, bool is_callee) {
    switch (e->kind) {
        case N_NUM:
        case N_STR:
        case N_BOOL:
        case N_NULL:
        case N_UNDEF:
        case N_REGEX:
            return;
        case N_NAME: {
            reject_this(e->as.name.value, e->line, e->col);
            Sym *sym = scope_lookup(scope, e->as.name.value);
            if (!sym) {
                // The reference's two numeric globals, which this language had
                // no name for: `0 / 0` and `1 / 0` produce the values but a
                // program cannot say them. A declaration of either name in the
                // user's own scope wins, because it is found above.
                if (strcmp(e->as.name.value, "NaN") == 0 ||
                    strcmp(e->as.name.value, "Infinity") == 0) {
                    double value = strcmp(e->as.name.value, "NaN") == 0
                                       ? 0.0 / 0.0
                                       : 1.0 / 0.0;
                    memset(&e->as, 0, sizeof e->as);
                    e->kind = N_NUM;
                    e->as.num.value = value;
                    return;
                }
                compile_error(e->line, e->col,
                              "Undefined variable '%s'; declare it with 'let %s = ...' "
                              "or 'const %s = ...', or import it from the module that "
                              "exports it",
                              e->as.name.value, e->as.name.value, e->as.name.value);
            }
            if (sym->scope == scope && sym->declIdx > R->stmtIdx &&
                sym->kind != SYM_FN && sym->kind != SYM_BUILTIN &&
                sym->kind != SYM_HOST && sym->kind != SYM_CLASS &&
                sym->kind != SYM_INTERFACE && sym->kind != SYM_MODULE)
                compile_error(e->line, e->col,
                              "Cannot access '%s' before its declaration; move the "
                              "declaration above this line, or declare it with 'fn' so "
                              "it is hoisted",
                              e->as.name.value);
            // The receiver is a parameter of the member body and nothing more:
            // a nested function reaches it only by taking it as a parameter of
            // its own.
            FnNode *cur = R->fnStack.len ? R->fnStack.data[R->fnStack.len - 1] : NULL;
            FnNode *holder = sym->scope ? sym->scope->fn : NULL;
            if (sym->kind == SYM_PARAM && holder && holder != cur && holder->recvParam &&
                holder->recvParam->name && strcmp(holder->recvParam->name, sym->name) == 0)
                compile_error(e->line, e->col,
                              "the receiver '%s' is not visible inside a nested function: "
                              "pass it as a parameter",
                              sym->name);
            e->as.name.sym = sym;
            resolve_name_ref(R, sym, scope, is_callee);
            return;
        }
        case N_ARRAY:
            for (int i = 0; i < e->as.block.items.len; i++)
                resolve_expr(R, e->as.block.items.data[i], scope, false);
            return;
        case N_TEMPLATE:
            for (int i = 0; i < e->as.templateLit.parts.len; i++)
                resolve_expr(R, e->as.templateLit.parts.data[i], scope, false);
            return;
        case N_OBJECT:
            for (int i = 0; i < e->as.objectLit.values.len; i++)
                resolve_expr(R, e->as.objectLit.values.data[i], scope, false);
            return;
        case N_SPREAD:
            resolve_expr(R, e->as.spread.arg, scope, false);
            return;
        case N_NAMED_ARG:
            resolve_expr(R, e->as.namedArg.value, scope, false);
            return;
        case N_REST:
            resolve_expr(R, e->as.rest.source, scope, false);
            return;
        case N_PAT_ITER:
            resolve_expr(R, e->as.patIter.source, scope, false);
            return;
        case N_PAT_SLOT:
            resolve_expr(R, e->as.patSlot.iter, scope, false);
            resolve_expr(R, e->as.patSlot.source, scope, false);
            resolve_expr(R, e->as.patSlot.index, scope, false);
            return;
        case N_BORROW:
            resolve_expr(R, e->as.borrow.expr, scope, false);
            return;
        case N_AS:
            resolve_expr(R, e->as.asExpr.expr, scope, false);
            resolve_ann(R, e->as.asExpr.ann, scope);
            return;
        case N_OPT_CHAIN:
            resolve_expr(R, e->as.optChain.expr, scope, false);
            return;
        case N_IMPORT_EXPR:
            resolve_expr(R, e->as.importExpr.spec, scope, false);
            return;
        case N_FN:
            resolve_fn(R, e->as.fnExpr.fn, scope);
            return;
        case N_CALL: {
            resolve_expr(R, e->as.call.callee, scope, true);
            for (int i = 0; i < e->as.call.targs.len; i++)
                resolve_ann(R, e->as.call.targs.data[i], scope);
            bool spread = false;
            for (int i = 0; i < e->as.call.args.len; i++) {
                resolve_expr(R, e->as.call.args.data[i], scope, false);
                if (e->as.call.args.data[i]->kind == N_SPREAD) spread = true;
            }
            if (spread && e->as.call.callee->kind == N_NAME)
                e->as.call.callee->as.name.sym->dynamicCall = true;
            return;
        }
        case N_MEMBER: {
            Node *object = e->as.member.object;
            if (object->kind == N_NAME) {
                Sym *ns = scope_lookup(scope, object->as.name.value);
                if (ns && ns->kind == SYM_MODULE) {
                    Sym *target = export_sym(R, ns->module, e->as.member.prop);
                    if (!target)
                        compile_error(e->line, e->col,
                                      "Module '%s' does not export '%s'; check the name, "
                                      "or add 'export' to its declaration in that module",
                                      module_basename(ns->module), e->as.member.prop);
                    char *prop = e->as.member.prop;
                    memset(&e->as, 0, sizeof e->as);
                    e->kind = N_NAME;
                    e->as.name.value = prop;
                    e->as.name.sym = target;
                    resolve_name_ref(R, target, scope, is_callee);
                    return;
                }
            }
            resolve_expr(R, object, scope, false);
            return;
        }
        case N_INDEX:
            resolve_expr(R, e->as.index.object, scope, false);
            resolve_expr(R, e->as.index.index, scope, false);
            return;
        case N_UNARY:
            resolve_expr(R, e->as.unary.arg, scope, false);
            return;
        case N_POSTFIX:
            resolve_expr(R, e->as.postfix.arg, scope, false);
            return;
        case N_BINARY:
            resolve_expr(R, e->as.binary.left, scope, false);
            resolve_expr(R, e->as.binary.right, scope, false);
            return;
        case N_LOGICAL:
            resolve_expr(R, e->as.logical.left, scope, false);
            resolve_expr(R, e->as.logical.right, scope, false);
            return;
        case N_TERNARY:
            resolve_expr(R, e->as.ternary.cond, scope, false);
            resolve_expr(R, e->as.ternary.then, scope, false);
            resolve_expr(R, e->as.ternary.els, scope, false);
            return;
        case N_ASSIGN: {
            Node *target = e->as.assign.target;
            resolve_expr(R, target, scope, false);
            if (target->kind == N_NAME) {
                Sym *sym = target->as.name.sym;
                if (sym->isConst)
                    compile_error(e->line, e->col,
                                  "Cannot assign to const '%s'; declare it with 'let' if "
                                  "it must change, or assign a new variable",
                                  sym->name);
                sym->mutable_ = true;
                sym->escapes = true;
            }
            resolve_expr(R, e->as.assign.value, scope, false);
            return;
        }
        case N_AWAIT: {
            FnNode *fn = R->fnStack.len ? R->fnStack.data[R->fnStack.len - 1] : NULL;
            if (fn && !fn->isAsync)
                compile_error(e->line, e->col,
                              "'await' is only allowed inside an async function; move it into an 'async' function, or remove 'await'");
            resolve_expr(R, e->as.awaitExpr.arg, scope, false);
            return;
        }
        case N_YIELD: {
            FnNode *fn = R->fnStack.len ? R->fnStack.data[R->fnStack.len - 1] : NULL;
            if (!fn || !fn->isGenerator)
                compile_error(e->line, e->col,
                              "'yield' is only allowed inside a generator function; move it into a generator function ('fn*')");
            if (e->as.yieldExpr.arg) resolve_expr(R, e->as.yieldExpr.arg, scope, false);
            return;
        }
        case N_CHECK:
            resolve_expr(R, e->as.check.expr, scope, false);
            return;
        case N_NEW: {
            resolve_expr(R, e->as.newExpr.callee, scope, false);
            for (int i = 0; i < e->as.newExpr.args.len; i++)
                resolve_expr(R, e->as.newExpr.args.data[i], scope, false);
            return;
        }
        case N_THIS: {
            // The parser builds one only for `super.x`, which reaches the
            // instance this body runs on. The analyzer builds the other kind
            // itself, as the target of a field initialiser, and that is the one
            // place the instance is still unnamed.
            if (!R->cls)
                compile_error(e->line, e->col,
                              "'super' is only allowed inside a method; use 'super' inside a class method");
            FnNode *fn = R->fnStack.len ? R->fnStack.data[R->fnStack.len - 1] : NULL;
            if (e->as.thisExpr.isSuper) {
                if (!R->cls->parent)
                    compile_error(e->line, e->col,
                                  "'super' is only allowed in a class that extends another; declare 'class ... extends ...' for the enclosing class");
                if (fn && !fn->isFieldInit && !fn->isStaticInit && !fn->recvParam)
                    compile_error(e->line, e->col,
                                  "'super' needs a named receiver: declare '%s' as the "
                                  "first parameter of '%s'",
                                  str_fmt("self: %s", R->cls->name),
                                  fn->name ? fn->name : "this method");
                e->as.thisExpr.cls = R->cls->parent;
            } else {
                e->as.thisExpr.cls = R->cls;
            }
            e->as.thisExpr.isStatic = fn ? fn->isStatic : false;
            return;
        }
        case N_SUPER_CALL: {
            if (!R->cls || !R->cls->parent)
                compile_error(e->line, e->col,
                              "'super(...)' is only allowed in a class that extends another; declare 'class ... extends ...' for the enclosing class");
            FnNode *fn = R->fnStack.len ? R->fnStack.data[R->fnStack.len - 1] : NULL;
            if (!fn || !fn->isCtor)
                compile_error(e->line, e->col,
                              "'super(...)' is only allowed in a constructor; call 'super(...)' from a constructor");
            if (R->stmtIdx != 0)
                compile_error(e->line, e->col,
                              "'super(...)' must be the first statement of a constructor; move 'super(...)' to the first line of the constructor");
            if (!fn->recvParam && !fn->isSynthetic)
                compile_error(e->line, e->col,
                              "'super(...)' needs a named receiver: declare '%s' as the "
                              "first parameter of the constructor",
                              str_fmt("self: %s", R->cls->name));
            e->as.superCall.cls = R->cls;
            for (int i = 0; i < e->as.superCall.args.len; i++)
                resolve_expr(R, e->as.superCall.args.data[i], scope, false);
            return;
        }
        case N_INSTANCEOF:
            resolve_expr(R, e->as.instanceOf.value, scope, false);
            resolve_expr(R, e->as.instanceOf.clsExpr, scope, false);
            return;
        default:
            return;
    }
}

static void resolve_expr(Resolver *R, Node *e, Scope *scope, bool is_callee) {
    DEPTH_GUARD(e->line, e->col);
    resolve_expr_inner(R, e, scope, is_callee);
    DEPTH_LEAVE();
}

// A `type` alias is resolved on first use, and its own body may name another
// alias (or, by mistake, itself).
static void resolve_alias(Resolver *R, TypeAlias *alias) {
    if (alias->resolved) return;
    if (alias->resolving)
        compile_error(alias->line, alias->col, "Type alias '%s' refers to itself; spell out the type directly, or wrap the recursion in a class or interface",
                      alias->name);
    alias->resolving = true;
    Module *saved = R->mod;
    const char *saved_file = g_err_file;
    R->mod = alias->mod;
    g_err_file = alias->mod->path;
    for (int i = 0; i < alias->tparams.len; i++)
        vec_push(R->tpStack, alias->tparams.data[i]);
    resolve_ann(R, alias->ann, alias->scope);
    R->tpStack.len -= alias->tparams.len;
    R->mod = saved;
    g_err_file = saved_file;
    alias->resolving = false;
    alias->resolved = true;
    alias->ty = ann_to_ty(alias->ann);
}

static void resolve_all(Resolver *R) {
    Program *prog = R->prog;
    prog->root = scope_new(NULL, NULL, SCOPE_GLOBAL);
    declare_builtins(R, prog->root);
    for (int i = 0; i < prog->modules.len; i++) declare_module(R, prog->modules.data[i]);
    // A module's type aliases become names before its exports are resolved:
    // an exported alias is one of those exports, and `export_sym` looks the
    // name up in the module's own scope. Nothing is resolved here, so the
    // order costs no dependency.
    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        R->mod = m;
        for (int j = 0; j < m->aliases.len; j++) {
            TypeAlias *alias = m->aliases.data[j];
            Sym *s = sym_add(R, alias->name, SYM_ALIAS, NULL, -1, m->scope,
                             alias->line, alias->col);
            s->alias = alias;
            alias->scope = m->scope;
            s->isConst = true;
            s->ty = T_unknown;
        }
    }
    for (int i = 0; i < prog->modules.len; i++) link_module(R, prog->modules.data[i]);
    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        for (int j = 0; j < m->aliases.len; j++) resolve_alias(R, m->aliases.data[j]);
    }
    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        ExportEntryVec out = {NULL, 0, 0};
        ModuleVec stack = {NULL, 0, 0};
        collect_ns_exports(R, m, &out, &stack);
        m->nsExports = out;
        // The namespace constructor is a separate function, so every value it
        // reads has to live in a global cell rather than in a local of the
        // module's initialiser.
        for (int j = 0; j < out.len; j++) {
            Sym *s = out.data[j].sym;
            if (s->kind != SYM_MODULE) s->needsGlobal = true;
        }
    }
    resolve_hierarchy(R);
    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        R->mod = m;
        g_err_file = m->path;
        resolve_stmts(R, &m->body, m->scope, true);
    }
    mark_overrides(R);
    // A named annotation is only known once every module has been walked, so
    // the symbols that carry one get their type now.
    for (int i = 0; i < R->syms.len; i++) {
        Sym *s = R->syms.data[i];
        if (s->ann) s->ty = ann_to_ty(s->ann);
    }
}

// ---- pass 2: types, folding, checks --------------------------------------

typedef struct {
    Node *node; // NULL when the statement was removed
    bool completes;
} StmtResult;

typedef struct {
    NodeVec body;
    bool completes;
} StmtsResult;

typedef struct {
    TyVec tys;
    bool hasReturn;
} FnCtx;

// A type a variable is known to have in the current flow region, from a
// condition such as `typeof x === "string"`. Inner entries shadow outer ones.
typedef struct {
    Sym *sym;
    Ty *ty;
} Narrow;

VEC_DECL(NarrowVec, Narrow);

typedef struct {
    Program *prog;
    AnnTable anns;
    FnVec functions;
    int nextFnId;
    int pass; // which analysis round this is; see analyze_fn
    FnVec fnStack;
    FnCtx *ctx;
    int nctx;
    int ctxCap;
    Module *mod;
    bool hasThrow; // the program can raise: throw/try/await, or a host call
    bool hasDynamicNew; // an object is built through a callee the checker cannot resolve
    NarrowVec narrows; // flow-sensitive refinements of variable types
    // How many `unsafe { }` blocks enclose the statement being analysed. A call
    // into C is refused at zero: the boundary is visible in the source.
    int unsafeDepth;
    // The name node being analysed as the callee of a call, so the "a C
    // function is only callable" check can tell a call from a use as a value.
    Node *externCallee;
} Analyzer;

static Node *analyze_expr(Analyzer *A, Node *e);
static StmtResult analyze_stmt(Analyzer *A, Node *st);
static void analyze_fn(Analyzer *A, FnNode *fn);
static void analyze_class(Analyzer *A, ClassDecl *c);
static Node *check(Analyzer *A, Node *value, TypeAnn *ann, const char *what, int line,
                   int col);
static ConstValue *const_of(Node *e);
static bool truthy_const(ConstValue *c);
// Records what `cond` proves about the variables it tests, for the region
// that follows (positive: the condition held, negative: it did not).
static void narrow_cond(Analyzer *A, Node *cond, bool positive);

static char *arity_message(const char *label, int min, int max, int got) {
    if (got < min) {
        int missing = min - got;
        return str_fmt("%s expects at least %d argument%s but got %d; add %d more "
                       "argument%s, or give %s a default value",
                       label, min, min == 1 ? "" : "s", got, missing,
                       missing == 1 ? "" : "s",
                       missing == 1 ? "the parameter" : "the parameters");
    }
    int extra = got - max;
    return str_fmt("%s expects at most %d argument%s but got %d; remove %d argument%s, "
                   "or declare a rest parameter",
                   label, max, max == 1 ? "" : "s", got, extra,
                   extra == 1 ? "" : "s");
}

// The last part of a type diagnostic: what the author can write instead. The
// wording follows the position the value lands in, so the sentence names the
// parameter, field or return type to change (docs/diagnostics.md).
static char *type_fix(const char *what, const char *want, const char *got) {
    if (strncmp(what, "return value", 12) == 0)
        return str_fmt("return a value of type %s, or change the return type to %s", want,
                       got);
    if (strncmp(what, "argument ", 9) == 0)
        return str_fmt("pass a value of type %s, or change the parameter's type to %s",
                       want, got);
    if (strncmp(what, "parameter ", 10) == 0)
        return str_fmt("give it a value of type %s, or change the parameter's type to %s",
                       want, got);
    if (strncmp(what, "element ", 8) == 0)
        return str_fmt("store a value of type %s in that slot, or change the element "
                       "type to %s",
                       want, got);
    if (strcmp(what, "array element") == 0)
        return str_fmt("store a value of type %s, or change the array's element type "
                       "to %s",
                       want, got);
    if (strncmp(what, "field ", 6) == 0 || strncmp(what, "property ", 9) == 0)
        return str_fmt("assign a value of type %s, or change the field's type to %s",
                       want, got);
    if (strcmp(what, "an assertion") == 0)
        return str_fmt("convert the value to %s first, or assert the type it really has",
                       want);
    return str_fmt("give %s a value of type %s, or change its declared type to %s", what,
                   want, got);
}

static char *fn_label(FnNode *fn) {
    if (!fn->name) return arena_strdup("anonymous function");
    if (fn->owner) return str_fmt("'%s.%s'", fn->owner->name, fn->name);
    return str_fmt("'%s'", fn->name);
}

static Ty *fn_type(FnNode *fn) {
    int n = fn->params.len;
    Ty **params = n ? (Ty **)arena_alloc(sizeof(Ty *) * (size_t)n) : NULL;
    TypeAnn **anns = n ? (TypeAnn **)arena_alloc(sizeof(TypeAnn *) * (size_t)n) : NULL;
    for (int i = 0; i < n; i++) {
        TypeAnn *ann = fn->params.data[i]->ann;
        params[i] = ann ? ann_to_ty(ann) : NULL;
        anns[i] = ann;
    }
    Ty *t = ty_fn(params, n, fn->info->retTy, fn->isGenerator, fn->isAsync);
    // The annotations travel with the type: a call through a variable then
    // checks its arguments against the same declarations a direct call uses,
    // and the arity comes from the parameters the function actually has.
    t->paramAnns = anns;
    t->minArgs = fn->info->minArgs;
    t->maxArgs = fn->info->maxArgs;
    return t;
}

static Ty *ret_ty_of(Analyzer *A, FnNode *fn) {
    if (!fn->info) analyze_fn(A, fn);
    return fn->info->retTy;
}

// ---- class members -------------------------------------------------------

typedef enum {
    MEM_NONE,
    MEM_FIELD,
    MEM_METHOD,
    MEM_GETTER,
    MEM_SETTER,
    MEM_ABSTRACT,
} MemKind;

typedef struct {
    MemKind kind;
    ClassDecl *owner;
    int index;
    FnNode *fn;
    ClassField *field;
    TypeAnn *ann;
} Member;

static Member member_of(MemKind kind, ClassDecl *owner, int index, FnNode *fn,
                        TypeAnn *ann) {
    Member m = {kind, owner, index, fn, NULL, ann};
    return m;
}

// What a field's slot holds. An optional field (`x?: T`) is one that anything
// may leave unwritten, so it reads as T | undefined: the slot itself always
// exists, holding undefined until a write puts a value there.
static Ty *field_ty(const ClassField *f) {
    Ty *t = f->ann ? ann_to_ty(f->ann) : T_unknown;
    if (!f->optional) return t;
    Ty *options[2] = {t, T_undefined};
    return ty_union(options, 2);
}

// Find a member of `c` or one of its bases. A read prefers a getter, a write
// a setter; a property with only the other accessor reports that accessor so
// the caller can explain the problem.
static Member class_find_member(ClassDecl *c, const char *name, bool want_static,
                                bool for_write) {
    bool saw_getter = false, saw_setter = false;
    for (ClassDecl *k = c; k; k = k->parent) {
        if (want_static) {
            for (int i = 0; i < k->statics.len; i++) {
                ClassField *f = k->statics.data[i];
                if (strcmp(f->name, name) == 0) {
                    Member m = member_of(MEM_FIELD, k, f->index, NULL, f->ann);
                    m.field = f;
                    return m;
                }
            }
            for (int i = 0; i < k->methods.len; i++) {
                FnNode *fn = k->methods.data[i];
                if (!fn->isStatic || fn->isCtor || strcmp(fn->name, name) != 0)
                    continue;
                if (fn->isGetter) {
                    if (!for_write) return member_of(MEM_GETTER, k, 0, fn, NULL);
                    saw_getter = true;
                    continue;
                }
                if (fn->isSetter) {
                    if (for_write) return member_of(MEM_SETTER, k, 0, fn, NULL);
                    saw_setter = true;
                    continue;
                }
                if (fn->isAbstract) {
                    if (!for_write) return member_of(MEM_ABSTRACT, k, 0, fn, NULL);
                    continue;
                }
                return member_of(MEM_METHOD, k, 0, fn, NULL);
            }
            continue;
        }
        for (int i = 0; i < k->methods.len; i++) {
            FnNode *fn = k->methods.data[i];
            if (fn->isStatic || fn->isCtor || strcmp(fn->name, name) != 0) continue;
            if (fn->isGetter) {
                saw_getter = true;
                if (!for_write) return member_of(MEM_GETTER, k, 0, fn, NULL);
            }
            if (fn->isSetter) {
                saw_setter = true;
                if (for_write) return member_of(MEM_SETTER, k, 0, fn, NULL);
            }
        }
        for (int i = 0; i < k->fields.len; i++) {
            ClassField *f = k->fields.data[i];
            if (strcmp(f->name, name) == 0) {
                Member m = member_of(MEM_FIELD, k, f->index, NULL, f->ann);
                m.field = f;
                return m;
            }
        }
        for (int i = 0; i < k->methods.len; i++) {
            FnNode *fn = k->methods.data[i];
            if (fn->isStatic || fn->isCtor || fn->isGetter || fn->isSetter ||
                strcmp(fn->name, name) != 0)
                continue;
            if (fn->isAbstract) {
                if (!for_write) return member_of(MEM_ABSTRACT, k, 0, fn, NULL);
            } else {
                return member_of(MEM_METHOD, k, 0, fn, NULL);
            }
        }
    }
    if (saw_setter) return member_of(MEM_SETTER, NULL, 0, NULL, NULL);
    if (saw_getter) return member_of(MEM_GETTER, NULL, 0, NULL, NULL);
    return member_of(MEM_NONE, NULL, 0, NULL, NULL);
}

static IfaceMember *iface_find_member(IfaceDecl *iface, const char *name) {
    for (int i = 0; i < iface->members.len; i++) {
        if (strcmp(iface->members.data[i]->name, name) == 0)
            return iface->members.data[i];
    }
    return NULL;
}

// Parameter and property types are compared bivariantly, the way TypeScript
// does: either direction being a subtype is enough.
static bool types_compatible(TypeAnn *have, TypeAnn *want) {
    if (!want || !have) return true;
    return ann_is_subtype(ann_to_ty(have), want) ||
           ann_is_subtype(ann_to_ty(want), have);
}

// Substitutes an interface's type arguments into one of its member types.
static Ty *iface_inst_ty(IfaceDecl *iface, TyVec *inst, Ty *t) {
    if (!inst || inst->len == 0 || iface->tparams.len == 0) return t;
    return ty_subst(t, &iface->tparams, inst->data);
}

static void check_iface(Analyzer *A, ClassDecl *c, IfaceDecl *iface, TyVec *inst) {
    for (int i = 0; i < iface->members.len; i++) {
        IfaceMember *want = iface->members.data[i];
        Member m = class_find_member(c, want->name, false, false);
        if (want->optional && m.kind == MEM_NONE) continue;
        Access acc = m.field ? m.field->access
                             : (m.fn ? m.fn->access : ACCESS_PUBLIC);
        if (acc != ACCESS_PUBLIC)
            compile_error(c->line, c->col,
                          "Member '%s' of class '%s' implements interface '%s' and must be public; declare it public",
                          want->name, c->name, iface->name);
        if (want->isMethod) {
            if (m.kind != MEM_METHOD)
                compile_error(c->line, c->col,
                              "Class '%s' does not implement method '%s' of interface '%s'; add the method to the class",
                              c->name, want->name, iface->name);
            FnNode *fn = m.fn;
            if (want->recvParam && !fn->recvParam)
                compile_error(c->line, c->col,
                              "Method '%s' of class '%s' must declare its receiver as '%s' to implement interface '%s'",
                              want->name, c->name, str_fmt("self: %s", c->name),
                              iface->name);
            if (fn->params.len != want->params.len)
                compile_error(c->line, c->col,
                              "Method '%s' of class '%s' takes %d argument%s but interface '%s' expects %d; match the interface's parameter count",
                              want->name, c->name, fn->params.len,
                              fn->params.len == 1 ? "" : "s", iface->name,
                              want->params.len);
            for (int j = 0; j < fn->params.len; j++) {
                Ty *have = fn->params.data[j]->ann
                               ? ann_to_ty(fn->params.data[j]->ann)
                               : NULL;
                TypeAnn *need_ann = want->params.data[j]->ann;
                Ty *need = need_ann
                               ? iface_inst_ty(iface, inst, ann_to_ty(need_ann))
                               : NULL;
                if (have && need && !ty_is_subtype(have, need) &&
                    !ty_is_subtype(need, have))
                    compile_error(c->line, c->col,
                                  "Parameter %d of method '%s' in class '%s' has type %s, which does not match interface '%s' (%s); use the interface's parameter type",
                                  j + 1, want->name, c->name, ty_name(have),
                                  iface->name, ty_name(need));
            }
            Ty *ret = ret_ty_of(A, fn);
            if (want->ret &&
                !ty_is_subtype(ret, iface_inst_ty(iface, inst, ann_to_ty(want->ret))))
                compile_error(c->line, c->col,
                              "Method '%s' of class '%s' returns %s but interface '%s' expects %s; return the interface's type",
                              want->name, c->name, ty_name(ret), iface->name,
                              ty_name(iface_inst_ty(iface, inst, ann_to_ty(want->ret))));
        } else {
            TypeAnn *have = NULL;
            if (m.kind == MEM_FIELD) {
                have = m.ann;
            } else if (m.kind == MEM_GETTER) {
                have = m.fn->ret;
            } else {
                compile_error(c->line, c->col,
                              "Class '%s' does not implement property '%s' of interface '%s'; add the property to the class",
                              c->name, want->name, iface->name);
            }
            if (want->ann && have && !types_compatible(have, want->ann)) {
                Ty *wantTy = iface_inst_ty(iface, inst, ann_to_ty(want->ann));
                Ty *haveTy = ann_to_ty(have);
                if (!ty_is_subtype(haveTy, wantTy) && !ty_is_subtype(wantTy, haveTy))
                    compile_error(c->line, c->col,
                                  "Property '%s' of class '%s' has type %s but interface '%s' expects %s; give the property the interface's type",
                                  want->name, c->name, ann_to_string(have),
                                  iface->name, ty_name(wantTy));
            }
        }
    }
}

static void analyze_class(Analyzer *A, ClassDecl *c) {
    if (c->analyzed) return;
    c->analyzed = true;
    const char *saved_file = g_err_file;
    g_err_file = c->mod->path;
    if (c->parent) analyze_class(A, c->parent);

    int base = c->parent ? c->parent->totalFields : 0;
    c->totalFields = base + c->fields.len;
    for (int i = 0; i < c->fields.len; i++) c->fields.data[i]->index = base + i;
    for (int i = 0; i < c->statics.len; i++) c->statics.data[i]->index = i;
    c->ty = ty_class(c);

    // The constructor first: a method may write `new C()`, and that reads
    // ctorFn->info. With `analyzed` already true, the class analysis cannot
    // re-enter to finish the constructor, so it must be complete before any
    // method body runs. This also covers the indirect case where a method
    // calls a free function that instantiates C.
    analyze_fn(A, c->ctorFn);
    for (int i = 0; i < c->methods.len; i++) analyze_fn(A, c->methods.data[i]);
    analyze_fn(A, c->fieldInitFn);
    if (c->statics.len) analyze_fn(A, c->staticInitFn);

    if (!c->isAbstract) {
        for (ClassDecl *k = c; k; k = k->parent) {
            for (int i = 0; i < k->methods.len; i++) {
                FnNode *m = k->methods.data[i];
                if (!m->isAbstract) continue;
                if (k == c)
                    compile_error(c->line, c->col,
                                  "Class '%s' is not abstract but declares abstract method '%s'; mark the class abstract, or give the method a body",
                                  c->name, m->name);
                bool implemented = false;
                for (ClassDecl *j = c; j && j != k; j = j->parent) {
                    for (int x = 0; x < j->methods.len; x++) {
                        FnNode *impl = j->methods.data[x];
                        if (!impl->isStatic && !impl->isCtor && !impl->isAbstract &&
                            !impl->isGetter && !impl->isSetter &&
                            strcmp(impl->name, m->name) == 0) {
                            implemented = true;
                            break;
                        }
                    }
                    if (implemented) break;
                }
                if (!implemented)
                    compile_error(c->line, c->col,
                                  "Class '%s' does not implement abstract method '%s' from '%s'; implement the method, or mark the class abstract",
                                  c->name, m->name, k->name);
            }
        }
    }
    for (int i = 0; i < c->ifaces.len; i++)
        check_iface(A, c, c->ifaces.data[i],
                    i < c->ifaceInst.len ? &c->ifaceInst.data[i] : NULL);
    g_err_file = saved_file;
}

// ---- functions -----------------------------------------------------------

static void ctx_push(Analyzer *A) {
    if (A->nctx == A->ctxCap) {
        A->ctxCap = A->ctxCap ? A->ctxCap * 2 : 8;
        A->ctx = (FnCtx *)arena_realloc(A->ctx, (size_t)A->nctx * sizeof(FnCtx),
                                        (size_t)A->ctxCap * sizeof(FnCtx));
    }
    A->ctx[A->nctx].tys.data = NULL;
    A->ctx[A->nctx].tys.len = 0;
    A->ctx[A->nctx].tys.cap = 0;
    A->ctx[A->nctx].hasReturn = false;
    A->nctx++;
}

static StmtsResult analyze_stmts(Analyzer *A, NodeVec *body);

static void analyze_fn(Analyzer *A, FnNode *fn) {
    // A body is re-analysed on every pass, because a variable's type depends on
    // every write to it and those writes are collected while walking the body.
    // Analysing a body only once left every function-local with no recorded
    // writes, so each one ended up typed `unknown`: boxed, and dynamically
    // dispatched on every arithmetic operation.
    //
    // Within one pass a body is still analysed at most once, however many
    // places reach it, or its writes would be recorded more than once.
    if (fn->info && fn->info->analyzedPass == A->pass) return;
    bool has_rest = false;
    int min_args = 0;
    int js_length = fn->params.len;
    for (int i = 0; i < fn->params.len; i++) {
        Param *p = fn->params.data[i];
        if (p->rest) has_rest = true;
        else if (!p->optional && !p->def) min_args++;
        if (js_length == fn->params.len && (p->rest || p->optional || p->def))
            js_length = i;
    }
    int max_args = has_rest ? INT_MAX : fn->params.len;

    FnInfo *info = fn->info;
    if (!info) {
        info = (FnInfo *)arena_alloc(sizeof(FnInfo));
        memset(info, 0, sizeof *info);
        info->id = 0;
        info->retTy = T_unknown;
        info->minArgs = min_args;
        info->jsLength = js_length;
        info->maxArgs = max_args;
        info->isMem = has_rest || fn->params.len > 6;
        info->escapes = true;
        info->arityCheck = true;
        info->analyzedPass = -1;
        fn->info = info;
    }
    info->analyzedPass = A->pass;

    if (fn->isAbstract) {
        info->retTy = fn->ret ? ann_to_ty(fn->ret) : T_unknown;
        fn->t = fn_type(fn);
        return;
    }
    // An extern declaration has no body: its C signature is the whole of its
    // contract, and the call site converts to and from it.
    if (fn->isExtern) {
        info->retTy = fn->ret ? ann_to_ty(fn->ret) : T_undefined;
        fn->t = fn_type(fn);
        return;
    }
    // A native method's body is a C function the runtime provides: there is
    // nothing to analyse, and its annotation is the whole of its contract.
    if (fn->owner && fn->owner->isNative) {
        info->retTy = fn->ret ? ann_to_ty(fn->ret) : T_unknown;
        fn->t = fn_type(fn);
        return;
    }

    // A nested function may run long after the branch that created it, so
    // refinements of the enclosing flow do not hold inside its body.
    int narrow_mark = A->narrows.len;
    A->narrows.len = 0;

    Sym *bound = fn->isDecl ? fn->sym : fn->boundSym;
    bool escapes = bound ? (bound->escapes || bound->dynamicCall) : true;
    info->escapes = escapes;
    info->arityCheck = escapes;
    info->captures = fn->captures;
    // The id has to stay the same across passes: generated code names
    // functions by it.
    if (info->id == 0) info->id = A->nextFnId++;
    vec_push(A->functions, fn);

    const char *saved_file = g_err_file;
    g_err_file = fn->mod->path;

    for (int i = 0; i < fn->params.len; i++) {
        Param *p = fn->params.data[i];
        if (!p->def) continue;
        p->def = analyze_expr(A, p->def);
        char *what = str_fmt("parameter '%s' of %s", param_label(p), fn_label(fn));
        p->def = check(A, p->def, p->ann, what, p->line, p->col);
    }
    if (escapes) {
        for (int i = 0; i < fn->params.len; i++) {
            Param *p = fn->params.data[i];
            // A bare type parameter has no runtime check at all.
            if (p->ann && !(p->ann->kind == ANN_NAMED && p->ann->as.named.tparam))
                vec_push(info->entryChecks, p);
        }
    }

    vec_push(A->fnStack, fn);
    ctx_push(A);
    StmtsResult result = analyze_stmts(A, &fn->body->as.block.items);
    FnCtx ctx = A->ctx[--A->nctx];
    A->fnStack.len--;

    info->hasReturn = ctx.hasReturn;
    if (fn->isGenerator) {
        info->retTy = T_unknown;
    } else if (fn->ret) {
        info->retTy = ann_to_ty(fn->ret);
    } else if (!result.completes && ctx.tys.len) {
        info->retTy = ty_union(ctx.tys.data, ctx.tys.len);
    } else {
        Ty **options = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)(ctx.tys.len + 1));
        for (int i = 0; i < ctx.tys.len; i++) options[i] = ctx.tys.data[i];
        options[ctx.tys.len] = T_undefined;
        info->retTy = ty_union(options, ctx.tys.len + 1);
    }

    NodeVec body = result.body;
    if (fn->ret && !fn->isGenerator && !ann_is_voidish(fn->ret)) {
        char *label = str_fmt("return value of %s", fn_label(fn));
        if (result.completes) {
            if (!ctx.hasReturn)
                compile_error(fn->line, fn->col,
                              "Type error: %s expects %s but got undefined; add a "
                              "'return' statement, or change the return type to void",
                              label, ann_to_string(fn->ret));
            Node *undef = (Node *)arena_alloc(sizeof(Node));
            memset(undef, 0, sizeof *undef);
            undef->kind = N_UNDEF;
            undef->line = fn->line;
            undef->col = fn->col;
            undef->mod = fn->mod;
            undef->t = T_undefined;
            Node *ret = (Node *)arena_alloc(sizeof(Node));
            memset(ret, 0, sizeof *ret);
            ret->kind = N_RETURN;
            ret->line = fn->line;
            ret->col = fn->col;
            ret->mod = fn->mod;
            ret->as.ret.arg = check(A, undef, fn->ret, label, fn->line, fn->col);
            vec_push(body, ret);
        }
    }
    Node *block = (Node *)arena_alloc(sizeof(Node));
    memset(block, 0, sizeof *block);
    block->kind = N_BLOCK;
    block->line = fn->body->line;
    block->col = fn->body->col;
    block->mod = fn->mod;
    block->as.block.items = body;
    fn->body = block;
    fn->t = fn_type(fn);
    A->narrows.len = narrow_mark;
    g_err_file = saved_file;
}

// ---- statements ----------------------------------------------------------

static StmtResult stmt_result(Node *node, bool completes) {
    StmtResult r = {node, completes};
    return r;
}

static Node *new_block(Analyzer *A, NodeVec items, int line, int col) {
    Node *n = (Node *)arena_alloc(sizeof(Node));
    memset(n, 0, sizeof *n);
    n->kind = N_BLOCK;
    n->line = line;
    n->col = col;
    n->mod = A->mod;
    n->as.block.items = items;
    return n;
}

static Node *empty_stmt(Analyzer *A, int line, int col) {
    Node *n = (Node *)arena_alloc(sizeof(Node));
    memset(n, 0, sizeof *n);
    n->kind = N_EMPTY;
    n->line = line;
    n->col = col;
    n->mod = A->mod;
    return n;
}

// A switch over an enum has to name every member, because the enum is a closed
// set: a missing case is a value nobody handled. A `default` covers whatever is
// left, and a case that is not a member is a mistake worth naming.
static void check_switch_exhaustive(Node *st) {
    Ty *dt = st->as.switchStmt.disc ? st->as.switchStmt.disc->t : NULL;
    if (!dt || dt->k != TY_ENUM) return;
    EnumDecl *en = dt->en;
    int n = en->members.len;
    bool seen[64];
    if (n > 64) return;
    memset(seen, 0, sizeof seen);
    bool has_default = false;
    for (int i = 0; i < st->as.switchStmt.cases.len; i++) {
        Node *clause = st->as.switchStmt.cases.data[i];
        Node *test = clause->as.caseClause.test;
        if (!test) {
            has_default = true;
            continue;
        }
        const char *name = NULL;
        if (test->kind == N_MEMBER) name = test->as.member.prop;
        else if (test->kind == N_STR) name = test->as.str.value;
        if (!name) continue;
        bool found = false;
        for (int k = 0; k < n; k++) {
            if (strcmp(en->members.data[k], name) == 0) {
                seen[k] = true;
                found = true;
                break;
            }
        }
        if (!found)
            compile_error(test->line, test->col,
                          "Case '%s' is not a member of enum '%s'; use one of the enum's member names", name, en->name);
    }
    if (has_default) return;
    for (int k = 0; k < n; k++) {
        if (!seen[k])
            compile_error(st->line, st->col,
                          "This switch on '%s' does not handle '%s'; add that case "
                          "or a 'default'",
                          en->name, en->members.data[k]);
    }
}

static Node *analyze_decl(Analyzer *A, Node *st);

static StmtResult analyze_stmt_inner(Analyzer *A, Node *st) {
    switch (st->kind) {
        case N_EMPTY:
        case N_BREAK:
        case N_CONTINUE:
            return stmt_result(st, st->kind == N_EMPTY);

        case N_LABEL: {
            StmtResult inner = analyze_stmt(A, st->as.label.stmt);
            st->as.label.stmt = inner.node ? inner.node
                                          : empty_stmt(A, st->line, st->col);
            return stmt_result(st, inner.completes);
        }

        case N_BLOCK: {
            if (st->unsafeBlock) A->unsafeDepth++;
            StmtsResult inner = analyze_stmts(A, &st->as.block.items);
            if (st->unsafeBlock) A->unsafeDepth--;
            st->as.block.items = inner.body;
            return stmt_result(st, inner.completes);
        }

        case N_EXPR_STMT:
            st->as.exprStmt.expr = analyze_expr(A, st->as.exprStmt.expr);
            return stmt_result(st, true);

        case N_DECL:
            return stmt_result(analyze_decl(A, st), true);

        case N_DESTRUCTURE:
            for (int i = 0; i < st->as.destructure.items.len; i++) {
                Node *item = st->as.destructure.items.data[i];
                st->as.destructure.items.data[i] = analyze_decl(A, item);
            }
            return stmt_result(st, true);

        case N_FN_DECL:
        case N_CLASS_DECL:
        case N_IFACE_DECL:
        case N_TYPE_ALIAS:
        case N_EXTERN_DECL:
        case N_EXTERN_MODULE:
            return stmt_result(st, true);

        case N_IF: {
            Node *cond = analyze_expr(A, st->as.ifs.cond);
            st->as.ifs.cond = cond;
            ConstValue *known = const_of(cond);
            if (known) {
                bool taken = known->k == CV_BOOL ? known->boolean : truthy_const(known);
                Node *branch = taken ? st->as.ifs.then : st->as.ifs.els;
                if (!branch) return stmt_result(NULL, true);
                StmtResult res = analyze_stmt(A, branch);
                if (!res.node) return stmt_result(NULL, res.completes);
                NodeVec items = {NULL, 0, 0};
                vec_push(items, res.node);
                return stmt_result(new_block(A, items, st->line, st->col), res.completes);
            }
            int mark = A->narrows.len;
            narrow_cond(A, cond, true);
            StmtResult then = analyze_stmt(A, st->as.ifs.then);
            A->narrows.len = mark;
            narrow_cond(A, cond, false);
            StmtResult els = {NULL, true};
            if (st->as.ifs.els) els = analyze_stmt(A, st->as.ifs.els);
            A->narrows.len = mark;
            // A branch that never falls through leaves its negation true for
            // the rest of the block: `if (!x) return;` narrows x afterwards.
            if (!then.completes && els.completes)
                narrow_cond(A, cond, false);
            else if (then.completes && !els.completes)
                narrow_cond(A, cond, true);
            st->as.ifs.then = then.node ? then.node : empty_stmt(A, st->line, st->col);
            st->as.ifs.els = els.node;
            return stmt_result(st, then.completes || els.completes);
        }

        case N_WHILE: {
            Node *cond = analyze_expr(A, st->as.whileLoop.cond);
            st->as.whileLoop.cond = cond;
            ConstValue *known = const_of(cond);
            if (known && !truthy_const(known)) return stmt_result(NULL, true);
            int mark = A->narrows.len;
            narrow_cond(A, cond, true);
            StmtResult body = analyze_stmt(A, st->as.whileLoop.body);
            A->narrows.len = mark;
            st->as.whileLoop.body =
                body.node ? body.node : empty_stmt(A, st->line, st->col);
            return stmt_result(st, true);
        }

        case N_DO_WHILE: {
            StmtResult body = analyze_stmt(A, st->as.doWhile.body);
            st->as.doWhile.body = body.node ? body.node : empty_stmt(A, st->line, st->col);
            st->as.doWhile.cond = analyze_expr(A, st->as.doWhile.cond);
            return stmt_result(st, true);
        }

        case N_FOR: {
            Node *init = NULL;
            if (st->as.forLoop.init) {
                Node *raw = st->as.forLoop.init;
                if (raw->kind == N_DECL) {
                    init = analyze_decl(A, raw);
                } else {
                    StmtResult res = analyze_stmt(A, raw);
                    init = res.node;
                }
            }
            Node *cond = st->as.forLoop.cond ? analyze_expr(A, st->as.forLoop.cond) : NULL;
            ConstValue *known = cond ? const_of(cond) : NULL;
            if (known && !truthy_const(known)) return stmt_result(init, true);
            int mark = A->narrows.len;
            if (cond) narrow_cond(A, cond, true);
            Node *update =
                st->as.forLoop.update ? analyze_expr(A, st->as.forLoop.update) : NULL;
            StmtResult body = analyze_stmt(A, st->as.forLoop.body);
            A->narrows.len = mark;
            st->as.forLoop.init = init;
            st->as.forLoop.cond = cond;
            st->as.forLoop.update = update;
            st->as.forLoop.body = body.node ? body.node : empty_stmt(A, st->line, st->col);
            return stmt_result(st, true);
        }

        case N_FOR_OF: {
            if (st->as.forOf.isAwait) A->hasThrow = true;
            Node *iter = analyze_expr(A, st->as.forOf.iter);
            st->as.forOf.iter = iter;
            // A class the checker can name is the one case where a missing
            // `iterate` is known here rather than at the loop: an instance of a
            // class with no such member cannot be walked by any path, because
            // fields must be declared. The words are the runtime's own, so a
            // program that dodges the checker (a union, an unresolved value)
            // reads the same sentence when the loop runs.
            if (iter->t && iter->t->k == TY_CLASS && iter->t->cls &&
                class_find_member(iter->t->cls, "iterate", false, false).kind ==
                    MEM_NONE)
                compile_error(
                    iter->line, iter->col,
                    "Type error: %s is not iterable; define iterate() on the class to walk it",
                    iter->t->cls->name);
            if (st->as.forOf.ann) ann_table_intern(&A->anns, st->as.forOf.ann);
            Sym *sym = st->as.forOf.sym;
            Ty *item_ty = iter->t && iter->t->k == TY_STRING
                              ? T_string
                              : (iter->t && iter->t->k == TY_ARRAY && iter->t->elem
                                     ? iter->t->elem
                                     : (iter->t && iter->t->k == TY_TUPLE
                                            ? ty_union(iter->t->elems,
                                                       iter->t->nelems)
                                            : T_unknown));
            vec_push(sym->writes, item_ty);
            StmtResult body = analyze_stmt(A, st->as.forOf.body);
            st->as.forOf.body = body.node ? body.node : empty_stmt(A, st->line, st->col);
            return stmt_result(st, true);
        }

        case N_SWITCH: {
            st->as.switchStmt.disc = analyze_expr(A, st->as.switchStmt.disc);
            for (int i = 0; i < st->as.switchStmt.cases.len; i++) {
                Node *clause = st->as.switchStmt.cases.data[i];
                if (clause->as.caseClause.test)
                    clause->as.caseClause.test =
                        analyze_expr(A, clause->as.caseClause.test);
                for (int k = 0; k < clause->as.caseClause.body.len; k++) {
                    StmtResult r =
                        analyze_stmt(A, clause->as.caseClause.body.data[k]);
                    clause->as.caseClause.body.data[k] =
                        r.node ? r.node : empty_stmt(A, st->line, st->col);
                }
            }
            check_switch_exhaustive(st);
            return stmt_result(st, true);
        }

        case N_RETURN: {
            FnNode *fn = A->fnStack.len ? A->fnStack.data[A->fnStack.len - 1] : NULL;
            if (st->as.ret.arg) {
                // A constructor gives back the instance it built and a setter
                // gives back nothing, so a value returned from either has no
                // place to go: the program can never read it.
                if (fn && fn->isCtor)
                    compile_error(st->line, st->col,
                                  "Type error: return value of the constructor of class '%s' "
                                  "is discarded; remove the value, since a constructor "
                                  "only builds the instance",
                                  fn->owner ? fn->owner->name : "");
                if (fn && fn->isSetter)
                    compile_error(st->line, st->col,
                                  "Type error: return value of setter '%s' is discarded; "
                                  "remove the value, since a setter only stores its "
                                  "argument",
                                  fn->name);
                Node *arg = analyze_expr(A, st->as.ret.arg);
                if (fn && fn->ret) {
                    char *what = str_fmt("return value of %s", fn_label(fn));
                    arg = check(A, arg, fn->ret, what, st->line, st->col);
                }
                st->as.ret.arg = arg;
                vec_push(A->ctx[A->nctx - 1].tys, arg->t ? arg->t : T_unknown);
            } else {
                vec_push(A->ctx[A->nctx - 1].tys, T_undefined);
            }
            A->ctx[A->nctx - 1].hasReturn = true;
            return stmt_result(st, false);
        }

        case N_THROW: {
            Node *arg = analyze_expr(A, st->as.throwStmt.arg);
            st->as.throwStmt.arg = arg;
            A->hasThrow = true;
            return stmt_result(st, false);
        }

        case N_DEFER: {
            StmtResult body = analyze_stmt(A, st->as.deferStmt.body);
            st->as.deferStmt.body =
                body.node ? body.node : empty_stmt(A, st->line, st->col);
            // The deferred statement itself completes: its body runs at the
            // exit of the block, not here.
            return stmt_result(st, true);
        }

        case N_TRY: {
            A->hasThrow = true;
            StmtResult body = analyze_stmt(A, st->as.tryStmt.body);
            st->as.tryStmt.body =
                body.node ? body.node : empty_stmt(A, st->line, st->col);
            bool completes = body.completes;
            if (st->as.tryStmt.handler) {
                if (st->as.tryStmt.sym)
                    vec_push(st->as.tryStmt.sym->writes, T_unknown);
                StmtResult handler = analyze_stmt(A, st->as.tryStmt.handler);
                st->as.tryStmt.handler =
                    handler.node ? handler.node : empty_stmt(A, st->line, st->col);
                // Either path may finish the statement: the body falling
                // through, or an exception taking the handler.
                completes = completes || handler.completes;
            }
            if (st->as.tryStmt.finalizer) {
                StmtResult fin = analyze_stmt(A, st->as.tryStmt.finalizer);
                st->as.tryStmt.finalizer =
                    fin.node ? fin.node : empty_stmt(A, st->line, st->col);
                if (!fin.completes) completes = false;
            }
            return stmt_result(st, completes);
        }

        default:
            return stmt_result(st, true);
    }
}

static StmtResult analyze_stmt(Analyzer *A, Node *st) {
    DEPTH_GUARD(st->line, st->col);
    StmtResult r = analyze_stmt_inner(A, st);
    DEPTH_LEAVE();
    return r;
}

static StmtsResult analyze_stmts(Analyzer *A, NodeVec *body) {
    int narrow_mark = A->narrows.len;
    for (int i = 0; i < body->len; i++) {
        Node *st = body->data[i];
        if (st->kind == N_FN_DECL) analyze_fn(A, st->as.fnDecl.fn);
        else if (st->kind == N_CLASS_DECL) analyze_class(A, st->as.classDecl.cls);
    }
    NodeVec out = {NULL, 0, 0};
    bool reachable = true, completes = true;
    for (int i = 0; i < body->len; i++) {
        Node *st = body->data[i];
        if (st->kind == N_FN_DECL || st->kind == N_CLASS_DECL ||
            st->kind == N_IFACE_DECL) {
            vec_push(out, st); // kept even when unreachable: declarations are hoisted
            continue;
        }
        if (!reachable) continue;
        StmtResult res = analyze_stmt(A, st);
        if (!res.node) continue;
        vec_push(out, res.node);
        if (!res.completes) {
            reachable = false;
            completes = false;
        }
    }
    A->narrows.len = narrow_mark;
    StmtsResult r = {out, completes};
    return r;
}

static bool word_const_of(Node *e, uint64_t *out) {
    if (!e) return false;
    if (e->kind == N_NUM && e->as.num.isWord) {
        *out = e->as.num.uval;
        return true;
    }
    if (e->kind == N_NAME && e->as.name.sym && e->as.name.sym->hasWordConst) {
        *out = e->as.name.sym->wordConst;
        return true;
    }
    if (e->kind == N_BINARY) {
        uint64_t a = 0, b = 0;
        if (!word_const_of(e->as.binary.left, &a) ||
            !word_const_of(e->as.binary.right, &b))
            return false;
        switch (e->as.binary.op) {
            case OP_ADD: *out = a + b; return true;
            case OP_SUB: *out = a - b; return true;
            case OP_MUL: *out = a * b; return true;
            case OP_BAND: *out = a & b; return true;
            case OP_BOR: *out = a | b; return true;
            case OP_BXOR: *out = a ^ b; return true;
            case OP_SHL: *out = b >= 64 ? 0 : a << b; return true;
            case OP_SHR:
            case OP_USHR: *out = b >= 64 ? 0 : a >> b; return true;
            default: return false;
        }
    }
    if (e->kind == N_UNARY && e->as.unary.op == OP_BNOT) {
        uint64_t a = 0;
        if (!word_const_of(e->as.unary.arg, &a)) return false;
        *out = ~a;
        return true;
    }
    return false;
}

static Node *analyze_decl(Analyzer *A, Node *st) {
    Sym *sym = st->as.decl.sym;
    if (st->as.decl.init) {
        Node *init = analyze_expr(A, st->as.decl.init);
        if (init->kind == N_FN) init->as.fnExpr.fn->boundSym = sym;
        char *what = str_fmt("'%s'", sym->name);
        if (!st->as.decl.enumTable) {
            Node *checked = check(A, init, st->as.decl.ann, what, st->line, st->col);
            // Checking an expression whose type is still `unknown` decides
            // nothing, and the node it returns has its type settled: on the
            // next pass the check is not run again, so an assignment like
            // `const s: string = c.m()` -- where `c` gains its type later in
            // the pass -- stayed silently accepted. Keep the plain expression
            // instead, and let the pass that knows the receiver's type check it
            // for real.
            if (!init->t || init->t->k != TY_UNKNOWN) init = checked;
        }
        st->as.decl.init = init;
        // A `const` bound to an arrow holds that function for the life of the
        // scope: nothing can reassign it, so a call by this name can name the
        // FnNode directly instead of dispatching through the closure value.
        // `let` is not recorded -- it can be rebound -- and the call site
        // refuses a spread or optional-chained call and a symbol that escapes.
        if (init->kind == N_FN && st->as.decl.isConst && init->as.fnExpr.fn)
            sym->constFn = init->as.fnExpr.fn;
        vec_push(sym->writes, init->t ? init->t : T_unknown);
        if (!sym->seedTy && init->t) sym->seedTy = init->t;
        // A word or buffer binding is visible to the statements that follow it
        // within the same pass; without this a use earlier in the pass would
        // infer the double fallback for its operator.
        if (init->t && A->pass == 0 &&
            (init->t->k == TY_WORD || init->t->k == TY_BUFFER) &&
            sym->ty->k == TY_UNKNOWN)
            sym->ty = init->t;
        if (sym->kind == SYM_CONST) {
            ConstValue *value = const_of(init);
            if (value) sym->constValue = value;
            uint64_t wv = 0;
            if (init->t && init->t->k == TY_WORD && word_const_of(init, &wv)) {
                sym->hasWordConst = true;
                sym->wordConst = wv;
            }
        }
    } else {
        if (st->as.decl.isConst)
            compile_error(st->line, st->col,
                          "const '%s' must be initialized; add '= <value>', or declare it "
                          "with 'let'",
                          sym->name);
        vec_push(sym->writes, T_undefined);
    }
    return st;
}

// ---- constants -----------------------------------------------------------

static bool double_is_integral(double v) {
    if (!isfinite(v) || v < -9223372036854775808.0 || v >= 9223372036854775808.0)
        return false;
    return v == (double)(long long)v;
}

static Node *literal_node(Analyzer *A, ConstValue *c, int line, int col) {
    Node *n = (Node *)arena_alloc(sizeof(Node));
    memset(n, 0, sizeof *n);
    n->line = line;
    n->col = col;
    n->mod = A->mod;
    switch (c->k) {
        case CV_NUM:
            n->kind = N_NUM;
            n->as.num.value = c->num;
            n->as.num.frac = !double_is_integral(c->num);
            n->t = n->as.num.frac ? T_f64 : T_i64;
            break;
        case CV_STR:
            n->kind = N_STR;
            n->as.str.value = c->str;
            n->as.str.len = c->len;
            n->t = T_string;
            break;
        case CV_BOOL:
            n->kind = N_BOOL;
            n->as.boolean.value = c->boolean;
            n->t = T_boolean;
            break;
        case CV_NULL:
            n->kind = N_NULL;
            n->t = T_null;
            break;
        case CV_UNDEF:
            n->kind = N_UNDEF;
            n->t = T_undefined;
            break;
    }
    return n;
}

static ConstValue *const_value(ConstKind k) {
    ConstValue *c = (ConstValue *)arena_alloc(sizeof(ConstValue));
    memset(c, 0, sizeof *c);
    c->k = k;
    return c;
}

static ConstValue *const_of(Node *e) {
    switch (e->kind) {
        case N_NUM: {
            if (e->as.num.isWord) return NULL;
            ConstValue *c = const_value(CV_NUM);
            c->num = e->as.num.value;
            return c;
        }
        case N_STR: {
            ConstValue *c = const_value(CV_STR);
            c->str = e->as.str.value;
            c->len = e->as.str.len;
            return c;
        }
        case N_BOOL: {
            ConstValue *c = const_value(CV_BOOL);
            c->boolean = e->as.boolean.value;
            return c;
        }
        case N_NULL:
            return const_value(CV_NULL);
        case N_UNDEF:
            return const_value(CV_UNDEF);
        default:
            return NULL;
    }
}

static bool truthy_const(ConstValue *c) {
    switch (c->k) {
        case CV_NUM: return c->num != 0 && c->num == c->num;
        case CV_STR: return c->len > 0;
        case CV_BOOL: return c->boolean;
        default: return false;
    }
}

static double num_of(ConstValue *c) {
    switch (c->k) {
        case CV_NUM: return c->num;
        case CV_BOOL: return c->boolean ? 1 : 0;
        case CV_NULL: return 0;
        case CV_STR: {
            if (c->len == 0) return 0;
            char *buf = arena_strndup(c->str, c->len);
            return strtod(buf, NULL);
        }
        default: return NAN;
    }
}

static char *const_text(ConstValue *c) {
    switch (c->k) {
        case CV_STR: return c->str;
        case CV_NUM: {
            char buf[64];
            tandem_format_number(c->num, buf, sizeof buf);
            return arena_strdup(buf);
        }
        case CV_BOOL: return arena_strdup(c->boolean ? "true" : "false");
        case CV_NULL: return arena_strdup("null");
        default: return arena_strdup("undefined");
    }
}

static bool const_same(ConstValue *a, ConstValue *b) {
    if (a->k != b->k) return false;
    switch (a->k) {
        case CV_NULL:
        case CV_UNDEF:
            return true;
        case CV_NUM:
            return a->num == b->num;
        case CV_BOOL:
            return a->boolean == b->boolean;
        case CV_STR:
            return a->len == b->len && memcmp(a->str, b->str, a->len) == 0;
    }
    return false;
}

// JavaScript's ToUint32/ToInt32 for bitwise operators.
static uint32_t js_uint32(double d) {
    if (!isfinite(d) || d == 0) return 0;
    double t = trunc(d);
    double m = fmod(t, 4294967296.0);
    if (m < 0) m += 4294967296.0;
    return (uint32_t)m;
}
static int32_t js_int32(double d) { return (int32_t)js_uint32(d); }

static Node *fold_binary(Analyzer *A, BinOp op, Node *left, Node *right, int line,
                         int col) {
    ConstValue *l = const_of(left);
    ConstValue *r = const_of(right);
    if (!l || !r) return NULL;

    // Only fold what the language would actually allow at run time; anything
    // else has to reach the runtime so it can report the type error.
    bool both_num = l->k == CV_NUM && r->k == CV_NUM;
    bool both_str = l->k == CV_STR && r->k == CV_STR;
    bool any_str = l->k == CV_STR || r->k == CV_STR;

    ConstValue *value = NULL;
    switch (op) {
        case OP_ADD:
            if (!both_num && !any_str) return NULL;
            if (any_str) {
                value = const_value(CV_STR);
                char *a = const_text(l);
                char *b = const_text(r);
                size_t la = strlen(a), lb = strlen(b);
                char *joined = (char *)arena_alloc(la + lb + 1);
                memcpy(joined, a, la);
                memcpy(joined + la, b, lb + 1);
                value->str = joined;
                value->len = la + lb;
            } else {
                value = const_value(CV_NUM);
                value->num = num_of(l) + num_of(r);
            }
            break;
        case OP_SUB:
        case OP_MUL:
        case OP_DIV:
        case OP_MOD:
            if (!both_num) return NULL;
            value = const_value(CV_NUM);
            value->num = op == OP_SUB   ? l->num - r->num
                         : op == OP_MUL ? l->num * r->num
                         : op == OP_DIV ? l->num / r->num
                                        : fmod(l->num, r->num);
            break;
        case OP_BAND:
        case OP_BOR:
        case OP_BXOR:
        case OP_SHL:
        case OP_SHR:
        case OP_USHR: {
            if (!both_num) return NULL;
            int32_t a = js_int32(l->num);
            uint32_t shift = js_uint32(r->num) & 31u;
            value = const_value(CV_NUM);
            if (op == OP_BAND) value->num = (double)(a & js_int32(r->num));
            else if (op == OP_BOR) value->num = (double)(a | js_int32(r->num));
            else if (op == OP_BXOR) value->num = (double)(a ^ js_int32(r->num));
            else if (op == OP_SHL) value->num = (double)(int32_t)((uint32_t)a << shift);
            else if (op == OP_SHR) value->num = (double)(a >> shift);
            else value->num = (double)((uint32_t)a >> shift);
            break;
        }
        case OP_LT:
        case OP_GT:
        case OP_LE:
        case OP_GE: {
            if (!both_num && !both_str) return NULL;
            bool result;
            if (both_str) {
                size_t n = l->len < r->len ? l->len : r->len;
                int c = memcmp(l->str, r->str, n);
                if (c == 0) c = l->len < r->len ? -1 : (l->len > r->len ? 1 : 0);
                result = op == OP_LT   ? c < 0
                         : op == OP_GT ? c > 0
                         : op == OP_LE ? c <= 0
                                       : c >= 0;
            } else {
                result = op == OP_LT   ? l->num < r->num
                         : op == OP_GT ? l->num > r->num
                         : op == OP_LE ? l->num <= r->num
                                       : l->num >= r->num;
            }
            value = const_value(CV_BOOL);
            value->boolean = result;
            break;
        }
        case OP_SEQ:
        case OP_SNE: {
            bool same = const_same(l, r);
            value = const_value(CV_BOOL);
            value->boolean = op == OP_SEQ ? same : !same;
            break;
        }
        case OP_EQ:
        case OP_NE: {
            bool same;
            if (l->k == r->k) {
                same = const_same(l, r);
            } else if ((l->k == CV_NULL && r->k == CV_UNDEF) ||
                       (l->k == CV_UNDEF && r->k == CV_NULL)) {
                same = true;
            } else if (l->k == CV_STR || r->k == CV_STR || l->k == CV_NUM ||
                       r->k == CV_NUM || l->k == CV_BOOL || r->k == CV_BOOL) {
                same = num_of(l) == num_of(r);
            } else {
                same = false;
            }
            value = const_value(CV_BOOL);
            value->boolean = op == OP_EQ ? same : !same;
            break;
        }
        default:
            return NULL;
    }
    return literal_node(A, value, line, col);
}

static Node *fold_unary(Analyzer *A, UnOp op, Node *arg, int line, int col) {
    ConstValue *c = const_of(arg);
    if (!c) return NULL;
    switch (op) {
        case OP_NOT: {
            ConstValue *value = const_value(CV_BOOL);
            value->boolean = !truthy_const(c);
            return literal_node(A, value, line, col);
        }
        case OP_NEG: {
            if (c->k != CV_NUM) return NULL;
            ConstValue *value = const_value(CV_NUM);
            value->num = -c->num;
            return literal_node(A, value, line, col);
        }
        case OP_BNOT: {
            if (c->k != CV_NUM) return NULL;
            ConstValue *value = const_value(CV_NUM);
            value->num = (double)(~js_int32(c->num));
            return literal_node(A, value, line, col);
        }
        case OP_TYPEOF: {
            ConstValue *value = const_value(CV_STR);
            const char *name = c->k == CV_NUM     ? "number"
                               : c->k == CV_STR   ? "string"
                               : c->k == CV_BOOL  ? "boolean"
                               : c->k == CV_NULL  ? "object"
                                                  : "undefined";
            value->str = arena_strdup(name);
            value->len = strlen(name);
            return literal_node(A, value, line, col);
        }
        default:
            return NULL;
    }
}

// The numeric type an operation on two widths answers. The double absorbs
// every integer; two integers answer the smallest width both fit: the wider
// one when they share signedness, and the signed type that holds the unsigned
// one when they do not. `u64` with a signed integer has no wider integer, so
// the answer is the double.
static Ty *num_widen(Ty *l, Ty *r) {
    if (l->bits == 0 || r->bits == 0) return T_f64;
    if (l->signedInt == r->signedInt)
        return l->bits >= r->bits ? l : r;
    Ty *uns = l->signedInt ? r : l;
    Ty *sig = l->signedInt ? l : r;
    if (uns->bits < sig->bits) return sig;
    if (sig->bits == 64) return T_f64;
    if (uns->bits == 8 && sig->bits == 8) return T_i16;
    if (uns->bits == 16 && sig->bits == 16) return T_i32;
    return T_i64;
}

// The result type of a binary operator on two operand types. An operator on
// two named widths answers their common width; a scalar that is not a named
// numeric type (any, unknown, a union) keeps the answer the language always
// gave, the double. Division always answers the double.
static Ty *binary_type(BinOp op, Ty *l, Ty *r) {
    bool words = l->k == TY_WORD && r->k == TY_WORD;
    bool any_word = l->k == TY_WORD || r->k == TY_WORD;
    switch (op) {
        case OP_ADD:
            if (words) return T_word;
            if (l->k == TY_STRING || r->k == TY_STRING) return T_string;
            if (l->k == TY_NUMBER && r->k == TY_NUMBER) return num_widen(l, r);
            return T_unknown;
        case OP_DIV:
            if (words) return T_word;
            return any_word ? T_unknown : T_f64;
        case OP_SUB:
        case OP_MUL:
        case OP_MOD:
        case OP_BAND:
        case OP_BOR:
        case OP_BXOR:
        case OP_SHL:
        case OP_SHR:
        case OP_USHR:
            if (words) return T_word;
            if (any_word) return T_unknown;
            if (l->k == TY_NUMBER && r->k == TY_NUMBER) return num_widen(l, r);
            return T_f64;
        case OP_IN:
            return T_boolean;
        default:
            return T_boolean;
    }
}

// ---- expressions ---------------------------------------------------------

// An array literal written where an array or tuple type is expected is checked
// element by element. Its own type is the union of its elements, so against
// `number[]` the general test below can only answer "maybe" and the mistake
// would wait for the run-time check; against a tuple it cannot say anything at
// all. Every element is in front of us here. Returns true when the literal
// satisfies the annotation, and false when it is not a literal of that shape
// (a spread element leaves its slot unknown), leaving the general test to run.
static bool check_array_literal(Analyzer *A, Node *value, TypeAnn *ann,
                                const char *what, int line, int col) {
    int n = value->as.block.items.len;
    bool exact = true;
    if (ann->kind == ANN_TUPLE) {
        if (n != ann->as.tuple.n)
            compile_error(line, col,
                          "Type error: %s expects %s but got %d elements; write %d "
                          "element%s",
                          what, ann_to_string(ann), n, ann->as.tuple.n,
                          ann->as.tuple.n == 1 ? "" : "s");
        for (int i = 0; i < n; i++) {
            Node *el = value->as.block.items.data[i];
            TypeAnn *want = ann->as.tuple.elems[i];
            if (el->kind == N_SPREAD || !want) {
                exact = false;
                continue;
            }
            value->as.block.items.data[i] =
                check(A, el, want, str_fmt("element %d of %s", i + 1, what), el->line,
                      el->col);
        }
        return exact;
    }
    if (ann->kind == ANN_ARRAY) {
        for (int i = 0; i < n; i++) {
            Node *el = value->as.block.items.data[i];
            if (el->kind == N_SPREAD) {
                exact = false;
                continue;
            }
            value->as.block.items.data[i] =
                check(A, el, ann->as.array.of, str_fmt("element %d of %s", i + 1, what),
                      el->line, el->col);
        }
        return exact;
    }
    return false;
}

// Whether a known value fits an integer width: whole and inside the range the
// type names. The widest widths are checked in the window a double holds
// exactly, the same limit the run-time check has.
static bool int_value_fits(double d, int bits, bool is_signed) {
    double exact = 9007199254740992.0; // 2^53
    if (d != d || d < -exact || d > exact) return false;
    if (d != (double)(long long)d) return false;
    if (is_signed) {
        if (bits >= 64) return true;
        double lim = bits == 8 ? 128.0 : bits == 16 ? 32768.0 : 2147483648.0;
        return d >= -lim && d <= lim - 1;
    }
    if (d < 0) return false;
    if (bits >= 64) return true;
    double lim = bits == 8 ? 256.0 : bits == 16 ? 65536.0 : 4294967296.0;
    return d <= lim - 1;
}

// How many code points a literal holds: a continuation byte starts none, so the
// count is the bytes that are not one.
static int utf8_cp_count(const char *s, size_t len) {
    int n = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c & 0xC0) != 0x80) n++;
    }
    return n;
}

// Whether an integer literal's own text is a value a double holds exactly.
// The parsed double cannot answer: 9007199254740993 has already rounded to its
// neighbour by the time it is here, so the digits are what decide.
static bool int_literal_within_window(Node *v) {
    const char *s = v->as.num.text ? v->as.num.text : "";
    if (*s) {
        char buf[64];
        size_t j = 0;
        for (size_t i = 0; s[i] && j + 1 < sizeof buf; i++)
            if (s[i] != '_') buf[j++] = s[i];
        buf[j] = 0;
        errno = 0;
        char *end = NULL;
        long long iv = strtoll(buf, &end, 0);
        if (errno == 0 && end && end != buf && *end == 0)
            return iv >= -9007199254740992LL && iv <= 9007199254740992LL;
    }
    // A folded literal has no source text; its value already came from the
    // double. Checking it here keeps the rule independent of the C library's
    // handling of an empty string (macOS sets EINVAL, Linux leaves errno 0).
    double d = v->as.num.value;
    return d == d && d >= -9007199254740992.0 && d <= 9007199254740992.0 &&
           d == (double)(long long)d;
}

// The range an integer width accepts, written for the fix clause of a refused
// literal: "0 to 255" reads better than a width the author has to work out.
static char *int_range_text(Ty *t) {
    if (t->bits >= 64)
        return arena_strdup(t->signedInt ? "-2^63 to 2^63-1" : "0 to 2^64-1");
    long long lo = t->signedInt ? -(1LL << (t->bits - 1)) : 0;
    unsigned long long hi = t->signedInt ? ((1LL << (t->bits - 1)) - 1)
                                         : ((1ULL << t->bits) - 1);
    return str_fmt("%lld to %llu", lo, hi);
}

// A literal carries its value, so it is checked against the annotation's range
// rather than against its own type: `let a: u8 = 255` fits and `256` does not.
// Returns true when the literal was checked here, whether it fitted or was
// refused; anything else falls through to the general test.
static bool check_literal_fits(Node *v, TypeAnn *ann, const char *what, int line,
                               int col) {
    if (ann->kind != ANN_PRIM) return false;
    Ty *want = ann_to_ty(ann);
    if (want->k == TY_NUMBER && v->kind == N_NUM) {
        if (v->as.num.isWord) return false;
        // An integer literal widens into an f64 slot when a double holds it
        // exactly; past 2^53 it is refused, and so is any width it does not fit.
        // A named constant like NaN or Infinity has no written digits: it is a
        // float value, not an integer literal, and an f64 slot holds it.
        if (v->as.num.text && !v->as.num.frac && !int_literal_within_window(v))
            compile_error(line, col,
                          "Type error: the literal %s cannot be held exactly by %s: an "
                          "integer is exact to 2^53 in this tree; write a value within "
                          "that window, or hold the digits in a string",
                          v->as.num.text ? v->as.num.text : "?", ty_name(want));
        if (want->bits == 0) return true;
        // A value the representation cannot hold exactly never gets a slot: an
        // integer here is a double, exact to 2^53, so a literal past that would
        // be stored as a neighbour of itself with full confidence. Arithmetic
        // beyond the window is a documented limit; an unrepresentable literal is
        // a refusal.
        double d = v->as.num.value;
        if (d != d || d > 9007199254740992.0 || d < -9007199254740992.0)
            compile_error(line, col,
                          "Type error: the literal %s cannot be held exactly by %s: an "
                          "integer is exact to 2^53 in this tree; write a value within "
                          "that window, or hold the digits in a string",
                          v->as.num.text ? v->as.num.text : "?", ty_name(want));
        if (!int_value_fits(d, want->bits, want->signedInt))
            compile_error(line, col,
                          "Type error: %s expects %s but the value %g is out of range; "
                          "write a value from %s, or widen the type",
                          what, ty_name(want), d, int_range_text(want));
        return true;
    }
    if (want->k == TY_CHAR) {
        if (v->kind != N_STR) return false;
        int cps = utf8_cp_count(v->as.str.value, v->as.str.len);
        if (cps != 1)
            compile_error(line, col,
                          "Type error: %s expects char but the text is %d code points; "
                          "write a single code point, or declare it as string",
                          what, cps);
        return true;
    }
    return false;
}

static Node *check(Analyzer *A, Node *value, TypeAnn *ann, const char *what, int line,
                   int col) {
    if (!ann) return value;
    Ty *t = value->t ? value->t : T_unknown;
    if (check_literal_fits(value, ann, what, line, col)) return value;
    // A literal is checked before the general test, not after it: its own type
    // is the union of its elements, which the tuple rule below reads as an
    // array that might have the right number of them, so `[1, 2, 3]` returns
    // true for `[number, number]` there.
    if (value->kind == N_ARRAY && check_array_literal(A, value, ann, what, line, col))
        return value;
    // An array value cannot satisfy a tuple annotation: the length is not part
    // of the array's type, so the checker knows the elements are right and
    // nothing about how many there are. A literal was counted above; a spread
    // or a variable is refused here rather than left to a wrong read.
    if (ann->kind == ANN_TUPLE && value->kind != N_ARRAY && t->k == TY_ARRAY)
        compile_error(line, col,
                      "Type error: %s expects %s but got %s: an array's length is not "
                      "part of its type; build the value as a literal, or declare the "
                      "type as an array",
                      what, ann_to_string(ann), ty_name(t));
    if (ann_is_subtype(t, ann)) return value;
    if (ann_is_disjoint(t, ann)) {
        const char *want = ann_to_string(ann);
        const char *got = ty_name(t);
        compile_error(line, col, "Type error: %s expects %s but got %s; %s", what, want,
                      got, type_fix(what, want, got));
    }
    Node *n = (Node *)arena_alloc(sizeof(Node));
    memset(n, 0, sizeof *n);
    n->kind = N_CHECK;
    n->line = line;
    n->col = col;
    n->mod = A->mod;
    n->as.check.expr = value;
    n->as.check.ann = ann;
    n->as.check.what = arena_strdup(what);
    n->t = ann_to_ty(ann);
    ann_table_intern(&A->anns, ann);
    return n;
}

static void check_operands(Analyzer *A, BinOp op, Node *left, Node *right, int line, int col) {
    Ty *lt = left->t ? left->t : T_unknown;
    Ty *rt = right->t ? right->t : T_unknown;
    TypeAnn *number_ann = ann_prim(PRIM_F64);
    TypeAnn *string_ann = ann_prim(PRIM_STRING);
    bool arithmetic = op == OP_SUB || op == OP_MUL || op == OP_DIV || op == OP_MOD ||
                      op == OP_BAND || op == OP_BOR || op == OP_BXOR ||
                      op == OP_SHL || op == OP_SHR || op == OP_USHR;
    bool compare = op == OP_LT || op == OP_GT || op == OP_LE || op == OP_GE;
    bool equality = op == OP_EQ || op == OP_NE || op == OP_SEQ || op == OP_SNE;
    // A word has its own operators and never mixes with a numeric width or an
    // f64: the conversion has to be written, because an implicit one would have
    // to choose between wrapping and refusing.
    if (lt->k == TY_WORD || rt->k == TY_WORD) {
        bool both = lt->k == TY_WORD && rt->k == TY_WORD;
        bool any_unknown = lt->k == TY_UNKNOWN || rt->k == TY_UNKNOWN ||
                           lt->k == TY_PARAM || rt->k == TY_PARAM ||
                           lt->k == TY_NEVER || rt->k == TY_NEVER;
        if (A->pass > 0 && op == OP_ADD &&
            (lt->k == TY_STRING || rt->k == TY_STRING))
            compile_error(line, col,
                          "Type error: cannot apply '+' to %s and %s; convert the "
                          "word with `as f64` or the text with String(...)",
                          ty_name(lt), ty_name(rt));
        if (A->pass > 0 && !both && !any_unknown)
            compile_error(line, col,
                          "Type error: cannot apply '%s' to %s and %s; a word never "
                          "mixes with a numeric width, convert one side first",
                          op_text(op), ty_name(lt), ty_name(rt));
        return;
    }
    if (arithmetic) {
        Node *nodes[2] = {left, right};
        Ty *types[2] = {lt, rt};
        for (int i = 0; i < 2; i++) {
            if (ann_is_disjoint(types[i], number_ann))
                compile_error(nodes[i]->line, nodes[i]->col,
                              "Type error: expected a number for '%s' but got %s; pass "
                              "a number, or convert it with Number(...)",
                              op_text(op), ty_name(types[i]));
        }
        return;
    }
    if (compare) {
        bool numbers = !ann_is_disjoint(lt, number_ann) &&
                       !ann_is_disjoint(rt, number_ann);
        bool strings = (!ann_is_disjoint(lt, string_ann) && !ann_is_disjoint(rt, string_ann)) ||
                       (lt->k == TY_CHAR && rt->k == TY_CHAR);
        if (!numbers && !strings)
            compile_error(line, col, "Type error: cannot compare %s with %s; compare "
                          "two numbers or two strings, converting one with Number(...) "
                          "or String(...)",
                          ty_name(lt), ty_name(rt));
    }
    (void)equality;
}

// The class a member access is resolved against, or NULL.
static ClassDecl *member_class(Node *object, bool *is_static) {
    *is_static = false;
    if (object->kind == N_THIS) {
        *is_static = object->as.thisExpr.isStatic;
        return object->as.thisExpr.cls;
    }
    if (object->kind == N_NAME && object->as.name.sym &&
        object->as.name.sym->kind == SYM_CLASS) {
        *is_static = true;
        return object->as.name.sym->cls;
    }
    if (object->t && object->t->k == TY_CLASS) return object->t->cls;
    return NULL;
}

// ---- member visibility ---------------------------------------------------

// The class whose code is being analysed, if any: the nearest enclosing
// function that belongs to a class (methods, accessors, field initialisers).
static ClassDecl *current_class(Analyzer *A) {
    for (int i = A->fnStack.len - 1; i >= 0; i--) {
        FnNode *fn = A->fnStack.data[i];
        if (fn->owner) return fn->owner;
    }
    return NULL;
}

// `private` members are reachable only from the class itself, nested closures
// included; `protected` ones also from subclasses; `public` ones everywhere.
// Visibility is a compile-time contract: the runtime layout is the same.
static void check_access(Analyzer *A, ClassDecl *owner, Access access,
                         const char *name, int line, int col) {
    if (!owner || access == ACCESS_PUBLIC) return;
    ClassDecl *cur = current_class(A);
    if (access == ACCESS_PRIVATE) {
        if (cur == owner) return;
        compile_error(line, col, "'%s' is private to class '%s'; declare it public to use it from outside the class", name, owner->name);
    }
    if (cur && (cur == owner || class_is_subclass(cur, owner))) return;
    compile_error(line, col, "'%s' is protected in class '%s'; declare it public, or use a subclass", name, owner->name);
}

// The type arguments `target` has when seen from a receiver of type `recv`.
// Each class's `extends Base<...>` maps its own parameters onto the base's, so
// the walk follows that mapping up the hierarchy.
static Ty **class_args_from(Ty *recv, ClassDecl *target) {
    if (!recv) return NULL;
    if (recv->k == TY_INTERFACE)
        return (void *)recv->iface == (void *)target ? recv->targs : NULL;
    if (recv->k != TY_CLASS) return NULL;
    ClassDecl *from = recv->cls;
    Ty **cur = recv->targs;
    if (recv->ntargs == 0) {
        // A bare class type stands for its own parameters: Box is Box<T>.
        int n = from->tparams.len;
        cur = n ? (Ty **)arena_alloc(sizeof(Ty *) * (size_t)n) : NULL;
        for (int i = 0; i < n; i++) cur[i] = ty_param(from->tparams.data[i]);
    }
    while (from && from != target) {
        ClassDecl *parent = from->parent;
        if (!parent) return NULL;
        int pn = parent->tparams.len;
        Ty **pargs = pn ? (Ty **)arena_alloc(sizeof(Ty *) * (size_t)pn) : NULL;
        for (int i = 0; i < pn; i++) pargs[i] = T_unknown;
        for (int i = 0; i < from->parentTargs.len && i < pn; i++)
            pargs[i] =
                ty_subst(ann_to_ty(from->parentTargs.data[i]), &from->tparams, cur);
        from = parent;
        cur = pargs;
    }
    return from == target ? cur : NULL;
}

// Substitutes a member's type parameters through a receiver:
// Box<number>.value is number, and a subclass inherits its base's arguments.
static Ty *subst_member(Ty *recv, ClassDecl *owner, Ty *member) {
    if (!recv || !member || !owner || owner->tparams.len == 0) return member;
    Ty **args = class_args_from(recv, owner);
    if (!args) return member;
    return ty_subst(member, &owner->tparams, args);
}

// The same for interface-typed receivers: Pair<number, string>.first is number.
static Ty *subst_iface_member(Ty *recv, IfaceDecl *iface, Ty *member) {
    if (!recv || !member || !iface || iface->tparams.len == 0) return member;
    if (recv->k != TY_INTERFACE || recv->iface != iface || !recv->targs)
        return member;
    return ty_subst(member, &iface->tparams, recv->targs);
}

// Remove null and undefined from a type; `a?.b` only reads b when a is
// neither.
static Ty *strip_nullish(Ty *t) {
    if (!t) return T_unknown;
    if (t->k == TY_NULL || t->k == TY_UNDEFINED) return T_never;
    if (t->k != TY_UNION) return t;
    Ty **opts = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)t->noptions);
    int n = 0;
    for (int i = 0; i < t->noptions; i++) {
        Ty *o = t->options[i];
        if (o->k == TY_NULL || o->k == TY_UNDEFINED) continue;
        opts[n++] = o;
    }
    if (n == 0) return T_never;
    if (n == 1) return opts[0];
    return ty_union(opts, n);
}

// ---- narrowing -----------------------------------------------------------
//
// A condition proves things about the variables it tests: inside
// `if (typeof x === "string")` x is a string. Refinements live on a stack
// scoped like a block. A branch pushes them and pops back to the mark taken
// on entry; a statement that only completes on one path (`if (!x) return;`)
// leaves its refinement behind for the rest of the block.

static Ty *narrow_lookup(Analyzer *A, Sym *sym) {
    for (int i = A->narrows.len - 1; i >= 0; i--) {
        if (A->narrows.data[i].sym == sym) return A->narrows.data[i].ty;
    }
    return NULL;
}

static Ty *narrow_current(Analyzer *A, Sym *sym) {
    Ty *t = narrow_lookup(A, sym);
    return t ? t : sym->ty;
}

static void narrow_set(Analyzer *A, Sym *sym, Ty *ty) {
    Narrow n = {sym, ty ? ty : T_unknown};
    vec_push(A->narrows, n);
}

// Could a value be both a `t` and a `want`? A cheap kind test: unknown on
// either side proves nothing.
static bool ty_may_be(Ty *t, Ty *want) {
    if (!t || !want) return true;
    if (t->k == TY_UNKNOWN || t->k == TY_PARAM || want->k == TY_UNKNOWN ||
        want->k == TY_PARAM || t->k == TY_NEVER)
        return true;
    if (t->k == TY_UNION) {
        for (int i = 0; i < t->noptions; i++)
            if (ty_may_be(t->options[i], want)) return true;
        return false;
    }
    if (want->k == TY_UNION) {
        for (int i = 0; i < want->noptions; i++)
            if (ty_may_be(t, want->options[i])) return true;
        return false;
    }
    if (t->k == want->k) return true;
    bool t_obj = t->k == TY_OBJECT || t->k == TY_CLASS || t->k == TY_INTERFACE ||
                 t->k == TY_ARRAY || t->k == TY_TUPLE;
    bool w_obj = want->k == TY_OBJECT || want->k == TY_CLASS ||
                 want->k == TY_INTERFACE || want->k == TY_ARRAY ||
                 want->k == TY_TUPLE;
    return t_obj && w_obj;
}

// The type `cur` has when `want` is known to hold.
static Ty *ty_narrow_to(Ty *cur, Ty *want) {
    if (!cur) return want;
    if (!want) return cur;
    if (cur->k == TY_UNKNOWN || cur->k == TY_PARAM || cur->k == TY_NEVER) return want;
    if (cur->k == TY_UNION) {
        Ty **opts = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)cur->noptions);
        int n = 0;
        for (int i = 0; i < cur->noptions; i++) {
            Ty *o = cur->options[i];
            if (!ty_may_be(o, want)) continue;
            opts[n++] = ty_narrow_to(o, want);
        }
        if (n == 0) return cur; // impossible branch: keep the code analyzable
        return ty_union(opts, n);
    }
    if (!ty_may_be(cur, want)) return cur;
    if (cur->k == want->k) {
        // instanceof can refine a base class to the class actually tested.
        if (cur->k == TY_CLASS && want->k == TY_CLASS &&
            class_is_subclass(want->cls, cur->cls))
            return want;
        return cur;
    }
    if (want->k == TY_CLASS && (cur->k == TY_OBJECT || cur->k == TY_INTERFACE))
        return want;
    if (want->k == TY_OBJECT &&
        (cur->k == TY_CLASS || cur->k == TY_INTERFACE || cur->k == TY_ARRAY ||
         cur->k == TY_TUPLE))
        return cur;
    if (want->k == TY_FN && cur->k == TY_OBJECT) return want;
    return cur;
}

// The type `cur` has when `want` is known not to hold. Only unions lose
// members; anything else stays as it is.
static Ty *ty_exclude(Ty *cur, Ty *want) {
    if (!cur || !want) return cur;
    if (cur->k == TY_UNKNOWN || cur->k == TY_PARAM) return cur;
    if (cur->k == TY_UNION) {
        Ty **opts = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)cur->noptions);
        int n = 0;
        for (int i = 0; i < cur->noptions; i++) {
            Ty *o = cur->options[i];
            if (o->k != TY_UNKNOWN && o->k != TY_PARAM && ty_is_subtype(o, want))
                continue;
            opts[n++] = o;
        }
        if (n == 0 || n == cur->noptions) return cur;
        return ty_union(opts, n);
    }
    return cur;
}

// The type `cur` has when it is truthy: null and undefined are impossible.
static Ty *ty_truthy(Ty *cur) {
    if (!cur || cur->k == TY_UNKNOWN) return cur;
    Ty *out = strip_nullish(cur);
    return out->k == TY_NEVER ? cur : out;
}

static Ty *ty_nullish(void) {
    Ty *options[2] = {T_null, T_undefined};
    return ty_union(options, 2);
}

// The type `cur` has when `key in cur` holds: an object with at least that
// key, and an index signature for the rest (one key says nothing about the
// others).
static Ty *ty_with_key(Ty *cur, const char *key) {
    if (!cur) cur = T_unknown;
    if (cur->k == TY_UNKNOWN || cur->k == TY_PARAM) {
        char **keys = (char **)arena_alloc(sizeof(char *));
        Ty **vals = (Ty **)arena_alloc(sizeof(Ty *));
        keys[0] = arena_strdup(key);
        vals[0] = T_unknown;
        Ty *o = ty_object(keys, vals, 1);
        o->index = T_unknown;
        return o;
    }
    if (cur->k == TY_OBJECT) {
        Ty *o = ty_object(cur->objKeys, cur->objVals, cur->nobj);
        o->index = cur->index ? cur->index : T_unknown;
        return o;
    }
    if (cur->k == TY_UNION) {
        Ty **opts = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)cur->noptions);
        int n = 0;
        for (int i = 0; i < cur->noptions; i++) {
            Ty *o = cur->options[i];
            if (o->k != TY_OBJECT && o->k != TY_UNKNOWN && o->k != TY_PARAM) continue;
            opts[n++] = ty_with_key(o, key);
        }
        if (n == 0) return cur;
        return ty_union(opts, n);
    }
    return cur;
}

static bool narrowable(Sym *sym) {
    return sym && (sym->kind == SYM_LET || sym->kind == SYM_CONST ||
                   sym->kind == SYM_PARAM || sym->kind == SYM_FOR_VAR ||
                   sym->kind == SYM_FOR_OF_VAR);
}

static void narrow_name(Analyzer *A, Node *target, Ty *want, bool positive) {
    if (!target || target->kind != N_NAME || !target->as.name.sym) return;
    Sym *sym = target->as.name.sym;
    if (!narrowable(sym)) return;
    Ty *cur = narrow_current(A, sym);
    if (!cur) cur = T_unknown;
    Ty *next = positive ? ty_narrow_to(cur, want) : ty_exclude(cur, want);
    if (next && !ty_same(next, cur)) narrow_set(A, sym, next);
}

static Ty *typeof_type(const char *name) {
    if (strcmp(name, "string") == 0) return T_string;
    if (strcmp(name, "number") == 0) return T_f64;
    if (strcmp(name, "boolean") == 0) return T_boolean;
    if (strcmp(name, "undefined") == 0) return T_undefined;
    if (strcmp(name, "object") == 0) return T_object;
    if (strcmp(name, "function") == 0) return ty_fn(NULL, 0, T_unknown, false, false);
    return NULL;
}

static Node *typeof_operand(Node *e) {
    if (!e || e->kind != N_UNARY || e->as.unary.op != OP_TYPEOF) return NULL;
    return e->as.unary.arg;
}

static void narrow_cond(Analyzer *A, Node *cond, bool positive) {
    if (!cond) return;
    switch (cond->kind) {
        case N_UNARY:
            if (cond->as.unary.op == OP_NOT)
                narrow_cond(A, cond->as.unary.arg, !positive);
            return;
        case N_LOGICAL: {
            BinOp op = cond->as.logical.op;
            if (positive && op == OP_AND) {
                narrow_cond(A, cond->as.logical.left, true);
                narrow_cond(A, cond->as.logical.right, true);
            } else if (!positive && op == OP_OR) {
                narrow_cond(A, cond->as.logical.left, false);
                narrow_cond(A, cond->as.logical.right, false);
            }
            return;
        }
        case N_BINARY: {
            BinOp op = cond->as.binary.op;
            Node *left = cond->as.binary.left;
            Node *right = cond->as.binary.right;
            if (op == OP_SEQ || op == OP_EQ || op == OP_SNE || op == OP_NE) {
                bool strict = op == OP_SEQ || op == OP_SNE;
                bool holds = (op == OP_SEQ || op == OP_EQ) ? positive : !positive;
                Node *operand = typeof_operand(left);
                Node *other = right;
                if (!operand) {
                    operand = typeof_operand(right);
                    other = left;
                }
                if (operand && other->kind == N_STR) {
                    Ty *want = typeof_type(other->as.str.value);
                    if (want) {
                        narrow_name(A, operand, want, holds);
                        return;
                    }
                }
                Node *target = left->kind == N_NAME ? left
                               : right->kind == N_NAME ? right
                                                      : NULL;
                Node *lit = target == left ? right : left;
                if (!target || !lit) return;
                bool is_null = lit->kind == N_NULL;
                bool is_undef = lit->kind == N_UNDEF;
                if (!is_null && !is_undef) return;
                if (strict) {
                    narrow_name(A, target, is_null ? T_null : T_undefined, holds);
                } else if (holds) {
                    // `x != null` excludes both; `x != undefined` does too.
                    narrow_name(A, target, ty_nullish(), false);
                } else {
                    narrow_name(A, target, ty_nullish(), true);
                }
                return;
            }
            if (op == OP_IN && positive && left->kind == N_STR &&
                right->kind == N_NAME && right->as.name.sym) {
                Ty *want = ty_with_key(narrow_current(A, right->as.name.sym),
                                       left->as.str.value);
                narrow_name(A, right, want, true);
            }
            return;
        }
        case N_INSTANCEOF:
            if (cond->as.instanceOf.cls)
                narrow_name(A, cond->as.instanceOf.value,
                            ty_class(cond->as.instanceOf.cls), positive);
            return;
        case N_NAME:
            if (positive && cond->as.name.sym) {
                Ty *cur = narrow_current(A, cond->as.name.sym);
                Ty *next = ty_truthy(cur);
                if (next && !ty_same(next, cur))
                    narrow_set(A, cond->as.name.sym, next);
            }
            return;
        case N_CALL: {
            // Array.isArray(x)
            if (!positive) return;
            Node *callee = cond->as.call.callee;
            if (!callee || callee->kind != N_MEMBER) return;
            Node *obj = callee->as.member.object;
            if (!obj || obj->kind != N_NAME || !obj->as.name.sym) return;
            if (strcmp(obj->as.name.sym->name, "Array") != 0) return;
            if (strcmp(callee->as.member.prop, "isArray") != 0) return;
            if (cond->as.call.args.len < 1) return;
            narrow_name(A, cond->as.call.args.data[0], ty_array(T_unknown), true);
            return;
        }
        default:
            return;
    }
}

static bool enum_has_member(EnumDecl *decl, const char *name) {
    for (int i = 0; i < decl->members.len; i++) {
        if (strcmp(decl->members.data[i], name) == 0) return true;
    }
    return false;
}

// A fresh node in the tree being analysed, for the rewrites below.
static Node *synth_node(Analyzer *A, NodeKind kind, int line, int col) {
    Node *n = (Node *)arena_alloc(sizeof(Node));
    memset(n, 0, sizeof *n);
    n->kind = kind;
    n->line = line;
    n->col = col;
    n->mod = A->mod;
    return n;
}

// `String(c)` on an enum value is the member's name, which the enum's table
// holds under the number: the rewrite is `Color[c]`.
static Node *enum_name_lookup(Analyzer *A, Node *value, EnumDecl *decl) {
    Node *table = synth_node(A, N_NAME, value->line, value->col);
    table->as.name.value = decl->name;
    table->as.name.sym = decl->sym;
    table->t = ty_enum(decl);
    Node *idx = synth_node(A, N_INDEX, value->line, value->col);
    idx->as.index.object = table;
    idx->as.index.index = value;
    idx->t = T_string;
    return idx;
}

// A primitive has a fixed set of members and the method table is the whole of
// it, so a name that missed is not a dynamic lookup: reading or writing it
// reaches a number or a string with no such slot. `unknown` and objects without
// a shape keep the dynamic path, which is what interop needs. `?.` is no
// exemption: the receiver of `n?.foo` is a number, not null, so the access is
// attempted and fails at run time exactly as `n.foo` does.
// The reference's instance forms: every object and instance answers
// `hasOwnProperty` and `propertyIsEnumerable`, and no type declares them, so a
// typed receiver would reject the call as a missing property. They resolve at
// run time like any other dynamic member (tandem_own_method), which is also why
// they cost a type nothing: there is no table row to keep in step.
//
// `isPrototypeOf` is not here on purpose: it takes a prototype object as its
// receiver, this language has no such value, and answering `false` for every
// pair would be a wrong value rather than a missing name. That is recorded in
// docs/reference-divergences.md.
static bool is_own_method_name(const char *prop) {
    return strcmp(prop, "hasOwnProperty") == 0 ||
           strcmp(prop, "propertyIsEnumerable") == 0;
}

static void check_primitive_member(Ty *ot, const char *prop, int line, int col) {
    if (ot->k != TY_NUMBER && ot->k != TY_STRING && ot->k != TY_BOOLEAN) return;
    compile_error(line, col,
                  "Property '%s' does not exist on %s; check the spelling, or use one of "
                  "the members %s has",
                  prop, ty_name(ot), ty_name(ot));
}

static void analyze_member_fn(Analyzer *A, ClassDecl *owner, FnNode *fn) {
    // A method body reads `this.<field>` at the field's index, and the indices
    // are assigned at the top of analyze_class. Analyzing a method before its
    // class -- which a typed reference from another module can do -- used to
    // read every field at index 0 and emit the body that way: a method whose
    // sibling read the same field correctly. Analyze the class first.
    if (owner) analyze_class(A, owner);
    analyze_fn(A, fn);
}

static Node *analyze_member(Analyzer *A, Node *e) {
    Node *object = analyze_expr(A, e->as.member.object);
    e->as.member.object = object;
    Ty *ot = object->t ? object->t : T_unknown;
    if (e->as.member.optional) {
        ot = strip_nullish(ot);
        if (ot->k == TY_NEVER) {
            e->t = T_undefined;
            return e;
        }
    }
    const char *prop = e->as.member.prop;

    if (is_own_method_name(prop)) {
        // Every object and instance answers this name, so no type has to
        // declare it and no receiver can be missing it.
        e->as.member.memberKind = MK_DYNAMIC;
        e->t = T_unknown;
        return e;
    }

    // Number's constants are values the checker folds: `Number.MAX_SAFE_INTEGER`
    // is a number literal by the time the program is generated, so there is no
    // runtime table to get wrong.
    if (object->kind == N_NAME && object->as.name.sym &&
        object->as.name.sym->kind == SYM_BUILTIN &&
        object->as.name.sym->builtinId == B_NUMBER) {
        double value;
        if (number_constant(prop, &value)) {
            Node *lit = synth_node(A, N_NUM, e->line, e->col);
            lit->as.num.value = value;
            lit->as.num.frac = true; // `Number.MAX_VALUE` and kin are doubles
            lit->t = T_f64;
            return lit;
        }
    }

    if (strcmp(prop, "length") == 0 &&
        (ot->k == TY_STRING || ot->k == TY_ARRAY || ot->k == TY_TUPLE ||
         ot->k == TY_BUFFER)) {
        e->as.member.memberKind = MK_LENGTH;
        e->as.member.lengthOf = ot->k == TY_STRING   ? 1
                                : ot->k == TY_BUFFER ? 3
                                                     : 2;
        e->t = T_f64;
        return e;
    }
    if (ot->k == TY_ENUM) {
        if (!enum_has_member(ot->en, prop))
            compile_error(e->line, e->col,
                          "Enum '%s' has no member '%s'; check the spelling against "
                          "the enum's declaration",
                          ot->en->name, prop);
        e->as.member.memberKind = MK_DYNAMIC;
        e->t = ot;
        return e;
    }
    if (ot->k == TY_COROUTINE && strcmp(prop, "done") == 0) {
        e->as.member.memberKind = MK_CORO_DONE;
        e->t = T_boolean;
        return e;
    }

    bool is_static = false;
    ClassDecl *cls = member_class(object, &is_static);
    if (cls) {
        Member m = class_find_member(cls, prop, is_static, false);
        if (m.field)
            check_access(A, m.owner, m.field->access, prop, e->line, e->col);
        else if (m.fn)
            check_access(A, m.owner, m.fn->access, prop, e->line, e->col);
        switch (m.kind) {
            case MEM_FIELD:
                if (!is_static && m.field && m.field->overridden) {
                    e->as.member.memberKind = MK_DYNAMIC;
                    e->t = subst_member(ot, m.owner,
                                        m.field ? field_ty(m.field) : T_unknown);
                    return e;
                }
                e->as.member.memberKind = is_static ? MK_STATIC_FIELD : MK_FIELD;
                e->as.member.fieldIndex = m.index;
                e->as.member.owner = m.owner;
                e->t = subst_member(ot, m.owner,
                                    m.field ? field_ty(m.field) : T_unknown);
                return e;
            case MEM_METHOD:
                analyze_member_fn(A, m.owner, m.fn);
                e->as.member.memberKind = is_static ? MK_STATIC_METHOD : MK_METHOD;
                e->as.member.fn = m.fn;
                e->as.member.owner = m.owner;
                e->t = subst_member(ot, m.owner, fn_type(m.fn));
                return e;
            case MEM_GETTER:
                analyze_member_fn(A, m.owner, m.fn);
                e->as.member.memberKind = MK_GETTER;
                e->as.member.fn = m.fn;
                e->as.member.owner = m.owner;
                e->t = subst_member(ot, m.owner, m.fn->info->retTy);
                return e;
            case MEM_SETTER:
                compile_error(e->line, e->col,
                              "Cannot read property '%s': it only has a setter; add a getter, or read the field directly", prop);
                break;
            case MEM_ABSTRACT:
                // An abstract method has no body of its own: a call through
                // `this` is dispatched to whatever the instance really is.
                if (object->kind == N_THIS && object->as.thisExpr.isSuper)
                    compile_error(e->line, e->col,
                                  "Cannot call abstract method '%s' of class '%s' through super; call it on a concrete instance instead",
                                  prop, m.owner->name);
                analyze_member_fn(A, m.owner, m.fn);
                e->as.member.memberKind = MK_ABSTRACT;
                e->as.member.fn = m.fn;
                e->as.member.owner = m.owner;
                e->t = subst_member(ot, m.owner, fn_type(m.fn));
                return e;
            case MEM_NONE:
                if (!is_static) {
                    // The class may still satisfy an optional interface
                    // member without declaring it: reading it is undefined.
                    for (ClassDecl *k = cls; k; k = k->parent) {
                        for (int i = 0; i < k->ifaces.len; i++) {
                            IfaceDecl *iface = k->ifaces.data[i];
                            IfaceMember *im = iface_find_member(iface, prop);
                            if (!im || !im->optional) continue;
                            TyVec *inst = i < k->ifaceInst.len
                                              ? &k->ifaceInst.data[i]
                                              : NULL;
                            Ty *mt;
                            if (im->isMethod) {
                                int np = im->params.len;
                                Ty **params = np ? (Ty **)arena_alloc(
                                                       sizeof(Ty *) * (size_t)np)
                                                 : NULL;
                                for (int q = 0; q < np; q++)
                                    params[q] = ann_to_ty(im->params.data[q]->ann);
                                mt = iface_inst_ty(
                                    iface, inst,
                                    ty_fn(params, np, ann_to_ty(im->ret), false,
                                          false));
                            } else {
                                mt = iface_inst_ty(iface, inst, ann_to_ty(im->ann));
                            }
                            Ty *options[2] = {mt, T_undefined};
                            e->as.member.memberKind = MK_DYNAMIC;
                            e->as.member.mayBeMissing = true;
                            e->t = ty_union(options, 2);
                            return e;
                        }
                    }
                }
                if (!is_static && e->as.member.optional) {
                    // Destructuring defaults and `?.` tolerate absence.
                    e->as.member.memberKind = MK_DYNAMIC;
                    e->as.member.mayBeMissing = true;
                    e->t = T_undefined;
                    return e;
                }
                compile_error(e->line, e->col,
                              is_static
                                  ? "Class '%s' has no static member '%s'; check the "
                                    "spelling, or declare a static member"
                                  : "Property '%s' does not exist on class '%s'; check "
                                    "the spelling, or declare it on the class",
                              is_static ? cls->name : prop,
                              is_static ? prop : cls->name);
                break;
        }
    }

    // A `new Map<K, V>()` instance: the methods that take a key are typed from
    // the declaration, so `m.get(1)` on a `Map<string, ...>` is a compile-time
    // mistake instead of a missing entry. Every other member stays dynamic.
    if (ot->k == TY_OBJECT && ot->mapKeyAnn) {
        int nparams = 0;
        Ty *ret = T_unknown;
        if (strcmp(prop, "get") == 0) {
            nparams = 1;
            Ty *options[2] = {ot->mapValAnn ? ann_to_ty(ot->mapValAnn) : T_unknown,
                              T_undefined};
            ret = ty_union(options, 2);
        } else if (strcmp(prop, "has") == 0 || strcmp(prop, "delete") == 0) {
            nparams = 1;
            ret = T_boolean;
        } else if (strcmp(prop, "set") == 0 && ot->mapValAnn) {
            nparams = 2;
            ret = ot;
        }
        if (nparams) {
            TypeAnn **anns = (TypeAnn **)arena_alloc(sizeof(TypeAnn *) * 2);
            Ty **params = (Ty **)arena_alloc(sizeof(Ty *) * 2);
            anns[0] = ot->mapKeyAnn;
            params[0] = ann_to_ty(ot->mapKeyAnn);
            anns[1] = ot->mapValAnn;
            params[1] = ot->mapValAnn ? ann_to_ty(ot->mapValAnn) : NULL;
            Ty *ft = ty_fn(params, nparams, ret, false, false);
            ft->paramAnns = anns;
            ft->minArgs = nparams;
            ft->maxArgs = nparams;
            e->as.member.memberKind = MK_DYNAMIC;
            e->t = ft;
            return e;
        }
    }

    if (ot->k == TY_OBJECT &&
        !(object->kind == N_NAME && object->as.name.sym &&
          object->as.name.sym->kind == SYM_HOST)) {
        Ty *field = obj_field(ot, prop);
        // An index signature covers every key; a key that is not there at run
        // time still reads as undefined.
        if (!field) field = ot->index;
        if (!field && ot->nobj > 0 && !e->as.member.optional)
            compile_error(e->line, e->col,
                          "Property '%s' does not exist on object type %s; check the "
                          "spelling, or add it to the type",
                          prop, ty_name(ot));
        e->as.member.memberKind = MK_DYNAMIC;
        if (!field && e->as.member.optional) {
            // `obj?.missing` (or a destructuring default) reads undefined.
            e->as.member.mayBeMissing = true;
            e->t = T_undefined;
        } else {
            e->t = field ? field : T_unknown;
        }
        return e;
    }

    if (ot->k == TY_INTERFACE) {
        IfaceMember *im = iface_find_member(ot->iface, prop);
        if (!im)
            compile_error(e->line, e->col,
                          "Property '%s' does not exist on interface '%s'; check the "
                          "spelling, or declare it on the interface",
                          prop, ot->iface->name);
        e->as.member.memberKind = MK_DYNAMIC;
        Ty *memberTy;
        if (im->isMethod) {
            int n = im->params.len;
            Ty **params = n ? (Ty **)arena_alloc(sizeof(Ty *) * (size_t)n) : NULL;
            for (int i = 0; i < n; i++) params[i] = ann_to_ty(im->params.data[i]->ann);
            memberTy = subst_iface_member(ot, ot->iface, ty_fn(params, n, ann_to_ty(im->ret), false, false));
        } else {
            memberTy = subst_iface_member(ot, ot->iface, ann_to_ty(im->ann));
        }
        if (im->optional) {
            Ty *options[2] = {memberTy, T_undefined};
            memberTy = ty_union(options, 2);
            e->as.member.mayBeMissing = true;
        }
        e->t = memberTy;
        return e;
    }

    if (object->kind == N_NAME && object->as.name.sym &&
        object->as.name.sym->kind == SYM_HOST &&
        strcmp(object->as.name.sym->hostName, "argv") != 0) {
        const HostInfo *h = host_info(object->as.name.sym->hostName);
        const PropInfo *prop_info = host_prop(h, prop);
        if (prop_info) {
            e->as.member.memberKind = MK_HOST_PROP;
            e->t = prop_info->ty();
            return e;
        }
        const MethodInfo *method = host_method(h, prop);
        if (method) {
            e->as.member.memberKind = MK_BUILTIN;
            e->as.member.methodId = method->id;
            e->t = T_unknown;
            return e;
        }
        if (h && h->dynamic) {
            e->as.member.memberKind = MK_DYNAMIC;
            // env.NAME reads the environment at run time, so its members are
            // strings. The class-valued hosts -- Map, Set, URLSearchParams --
            // hold statics instead, and a static is not a string: typing one as
            // a string is what made `Map.groupBy(...)` uncallable.
            if (strcmp(object->as.name.sym->hostName, "env") == 0) {
                Ty *options[2] = {T_string, T_undefined};
                e->t = ty_union(options, 2);
            } else {
                e->t = T_unknown;
            }
            return e;
        }
        compile_error(e->line, e->col,
                      "Property '%s' does not exist on '%s'; check the spelling "
                      "against the %s API",
                      prop, object->as.name.sym->hostName,
                      object->as.name.sym->hostName);
    }

    const MethodInfo *method = method_for_type(ot, prop);
    if (method) {
        e->as.member.memberKind = MK_BUILTIN;
        e->as.member.methodId = method->id;
        e->t = T_unknown;
        return e;
    }
    check_primitive_member(ot, prop, e->line, e->col);
    e->as.member.memberKind = MK_DYNAMIC;
    e->t = T_unknown;
    return e;
}

static void check_call_args(Analyzer *A, FnNode *fn, NodeVec *args, bool has_spread,
                            int line, int col, const char *label) {
    // An arrow bound to a `const` has no name of its own, and "anonymous
    // function" is a worse answer than the name the caller wrote.
    bool named = label != NULL;
    if (!named) label = fn_label(fn);
    FnInfo *info = fn->info;
    if (!info) {
        // Defensive: a call reached a function whose body analysis has not
        // started. Its syntax still gives the arity; the full type checks
        // run once the function is analyzed.
        int min = 0, max = fn->params.len;
        bool rest = false;
        for (int i = 0; i < fn->params.len; i++) {
            Param *p = fn->params.data[i];
            if (p->rest) rest = true;
            else if (!p->optional && !p->def) min++;
        }
        if (rest) max = INT_MAX;
        if (!has_spread && (args->len < min || args->len > max))
            compile_error(line, col, "%s",
                          arity_message((char *)label, min, max, args->len));
        return;
    }
    if (has_spread) return;
    if (args->len < info->minArgs || args->len > info->maxArgs)
        compile_error(line, col, "%s", arity_message((char *)label, info->minArgs,
                                                     info->maxArgs, args->len));
    for (int i = 0; i < fn->params.len && i < args->len; i++) {
        Param *p = fn->params.data[i];
        if (!p->ann || p->rest) continue;
        // An explicit undefined is how a named argument skips a parameter:
        // the default (or optional handling) takes over at the call.
        Ty *at = args->data[i]->t ? args->data[i]->t : T_unknown;
        if ((p->def || p->optional) && at->k == TY_UNDEFINED) continue;
        char *what = named ? str_fmt("argument %d of %s", i + 1, label)
                           : str_fmt("parameter '%s' of %s", param_label(p), fn_label(fn));
        args->data[i] = check(A, args->data[i], p->ann, what, line, col);
    }
}

// A call through a value: a variable holding a function, a callback parameter,
// a method whose type is a function type. It gets the same treatment as a
// direct call, from the signature the value's type carries. A type with no
// signature (a `typeof` check, a host method) has min 0 and max unbounded and
// goes through untouched.
static void check_value_call(Analyzer *A, Ty *ft, NodeVec *args, bool has_spread,
                             const char *what, int line, int col) {
    if (!ft || ft->k != TY_FN || has_spread) return;
    if (args->len < ft->minArgs || args->len > ft->maxArgs)
        compile_error(line, col, "%s",
                      arity_message(what, ft->minArgs, ft->maxArgs, args->len));
    for (int i = 0; i < ft->nparams && i < args->len; i++) {
        TypeAnn *want = ft->paramAnns ? ft->paramAnns[i] : NULL;
        if (!want) continue;
        // An explicit undefined is how a caller skips an optional parameter.
        Ty *at = args->data[i]->t ? args->data[i]->t : T_unknown;
        if (at->k == TY_UNDEFINED) continue;
        args->data[i] =
            check(A, args->data[i], want, str_fmt("argument %d of %s", i + 1, what),
                  line, col);
    }
}

// Does an argument of static type `t` fit one letter of a method signature?
// The letters come from what the runtime actually accepts (`arg_str`,
// `arg_bytes`), so a mismatch here is a call that cannot work.
static bool sig_accepts(Ty *t, char kind) {
    if (!t) return true;
    if (t->k == TY_UNKNOWN || t->k == TY_PARAM || t->k == TY_NEVER) return true;
    if (t->k == TY_UNION) {
        for (int i = 0; i < t->noptions; i++)
            if (sig_accepts(t->options[i], kind)) return true;
        return false;
    }
    switch (kind) {
        case 's': return t->k == TY_STRING;
        case 'n': return t->k == TY_NUMBER || t->k == TY_ENUM;
        case 'b': return t->k == TY_BOOLEAN;
        case 'a': return t->k == TY_ARRAY || t->k == TY_TUPLE;
        case 'o':
            return t->k == TY_OBJECT || t->k == TY_CLASS || t->k == TY_INTERFACE;
        case 'f': return t->k == TY_FN;
        case 'd': return t->k == TY_STRING || t->k == TY_ARRAY || t->k == TY_TUPLE;
        case 'p': return t->k == TY_STRING || t->k == TY_NUMBER;
        case 'w': return t->k == TY_WORD;
        case 'q': return t->k == TY_PTR;
        default: return true;
    }
}

static const char *sig_expects(char kind) {
    switch (kind) {
        case 's': return "a string";
        case 'n': return "a number";
        case 'b': return "a boolean";
        case 'a': return "an array";
        case 'o': return "an object";
        case 'f': return "a function";
        case 'd': return "a string or an array of bytes";
        case 'p': return "a path or a descriptor";
        case 'w': return "a word";
        case 'q': return "a pointer";
        default: return "a value";
    }
}

// What to call a value that is being called, in a diagnostic.
static char *callee_label(Node *callee) {
    if (callee->kind == N_NAME && callee->as.name.sym)
        return str_fmt("'%s'", callee->as.name.sym->name);
    if (callee->kind == N_MEMBER) return str_fmt("'%s'", callee->as.member.prop);
    return arena_strdup("this function");
}

static bool has_named_args(NodeVec *args) {
    for (int i = 0; i < args->len; i++) {
        if (args->data[i]->kind == N_NAMED_ARG) return true;
    }
    return false;
}

static Node *undef_expr(Analyzer *A, int line, int col) {
    Node *n = (Node *)arena_alloc(sizeof(Node));
    memset(n, 0, sizeof *n);
    n->kind = N_UNDEF;
    n->line = line;
    n->col = col;
    n->mod = A->mod;
    n->t = T_undefined;
    return n;
}

// Rewrites `f(a, name: b)` into positional order using the callee's parameter
// names. Gaps before a named argument are filled with undefined, which the
// parameter's default (if any) then replaces at the call.
static void normalize_named_args(Analyzer *A, NodeVec *args, ParamVec *params,
                                 const char *label, int line, int col) {
    int first = -1;
    for (int i = 0; i < args->len; i++) {
        if (args->data[i]->kind == N_NAMED_ARG) {
            first = i;
            break;
        }
    }
    if (first < 0) return;
    for (int i = 0; i < args->len; i++) {
        if (args->data[i]->kind == N_SPREAD)
            compile_error(line, col,
                          "A spread cannot be combined with named arguments; use one "
                          "form or the other");
    }
    int n = params->len;
    Node **slots = n ? (Node **)arena_alloc(sizeof(Node *) * (size_t)n) : NULL;
    for (int i = 0; i < n; i++) slots[i] = NULL;
    if (first > n)
        compile_error(line, col,
                      "%s takes at most %d argument%s; pass at most %d argument%s",
                      label, n, n == 1 ? "" : "s", n, n == 1 ? "" : "s");
    for (int i = 0; i < first; i++) slots[i] = args->data[i];
    int last = first - 1;
    for (int i = first; i < args->len; i++) {
        Node *arg = args->data[i];
        int at = -1;
        for (int j = 0; j < n; j++) {
            if (strcmp(params->data[j]->name, arg->as.namedArg.name) == 0) {
                at = j;
                break;
            }
        }
        if (at < 0)
            compile_error(arg->line, arg->col,
                          "%s has no parameter named '%s'; check the parameter name, or "
                          "declare that parameter",
                          label, arg->as.namedArg.name);
        if (params->data[at]->rest)
            compile_error(arg->line, arg->col,
                          "Cannot pass '%s' by name: it is a rest parameter; pass it "
                          "positionally",
                          arg->as.namedArg.name);
        if (slots[at])
            compile_error(arg->line, arg->col,
                          "Argument '%s' was already given; pass it once",
                          arg->as.namedArg.name);
        slots[at] = arg->as.namedArg.value;
        if (at > last) last = at;
    }
    NodeVec out = {NULL, 0, 0};
    for (int i = 0; i <= last; i++) {
        if (slots[i]) {
            vec_push(out, slots[i]);
            continue;
        }
        Param *p = params->data[i];
        if (p->optional || p->def || p->rest) {
            vec_push(out, undef_expr(A, line, col));
            continue;
        }
        compile_error(line, col,
                      "%s is missing argument '%s'; pass it, or give that parameter a "
                      "default value",
                      label, p->name);
    }
    for (int i = last + 1; i < n; i++) {
        Param *p = params->data[i];
        if (!p->optional && !p->def && !p->rest)
            compile_error(line, col,
                          "%s is missing argument '%s'; pass it, or give that parameter "
                          "a default value",
                          label, p->name);
    }
    *args = out;
}

static void reject_named_args(NodeVec *args, int line, int col) {
    if (!has_named_args(args)) return;
    compile_error(line, col,
                  "Named arguments are only supported for functions with "
                  "declared parameter names; declare parameter names, or pass the "
                  "arguments by position");
}

// A generic function call: explicit type arguments first, then solve the
// rest from the argument types, check constraints, and instantiate the
// return type.
static Ty *solve_generic_call(FnNode *fn, NodeVec *args, TypeAnnVec *targs, int line,
                              int col) {
    int n = fn->tparams.len;
    Ty **solved = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)n);
    for (int i = 0; i < n; i++) solved[i] = NULL;

    if (targs && targs->len) {
        if (targs->len != n)
            compile_error(line, col,
                          "Function '%s' expects %d type argument%s but got %d; pass the matching type arguments",
                          fn->name ? fn->name : "function", n, n == 1 ? "" : "s",
                          targs->len);
        for (int i = 0; i < n; i++) solved[i] = ann_to_ty(targs->data[i]);
    }

    for (int i = 0; i < fn->params.len && i < args->len; i++) {
        Param *p = fn->params.data[i];
        if (!p->ann || args->data[i]->kind == N_SPREAD) continue;
        Ty *argt = args->data[i]->t ? args->data[i]->t : T_unknown;
        ty_unify(ann_to_ty(p->ann), argt, &fn->tparams, solved);
    }
    // Unconstrained or undetermined parameters fall back to their constraint.
    for (int i = 0; i < n; i++) {
        if (solved[i]) continue;
        TypeParam *tp = fn->tparams.data[i];
        solved[i] = tp->constraint
                        ? ty_subst(ann_to_ty(tp->constraint), &fn->tparams, solved)
                        : T_unknown;
    }
    for (int i = 0; i < n; i++) {
        TypeParam *tp = fn->tparams.data[i];
        if (!tp->constraint) continue;
        Ty *want = ty_subst(ann_to_ty(tp->constraint), &fn->tparams, solved);
        if (!ty_is_subtype(solved[i], want))
            compile_error(line, col,
                          "Type '%s' does not satisfy constraint '%s' of type parameter '%s'; pass a type that satisfies the constraint",
                          ty_name(solved[i]), ty_name(want), tp->name);
    }
    return ty_subst(fn->info->retTy, &fn->tparams, solved);
}

// `String.fromCharCode`, `Number.isInteger` and friends: the builtin function
// a static member of a builtin resolves to, or 0.
static int static_builtin_id(int base, const char *prop) {
    if (base == B_STRING) {
        if (strcmp(prop, "raw") == 0) return B_STRINGRAW;
        if (strcmp(prop, "fromCharCode") == 0) return B_FROMCHARCODE;
        if (strcmp(prop, "fromCodePoint") == 0) return B_FROMCODEPOINT;
    }
    if (base == B_NUMBER) {
        if (strcmp(prop, "isInteger") == 0) return B_ISINTEGER;
        if (strcmp(prop, "isFinite") == 0) return B_ISFINITE;
        if (strcmp(prop, "isNaN") == 0) return B_ISNAN;
        if (strcmp(prop, "isSafeInteger") == 0) return B_ISSAFEINTEGER;
        // Number.parseInt and Number.parseFloat are the same functions as the
        // globals here, which is what they are in the reference too.
        if (strcmp(prop, "parseInt") == 0) return B_PARSEINT;
        if (strcmp(prop, "parseFloat") == 0) return B_PARSEFLOAT;
    }
    if (base == B_REGEXP) {
        if (strcmp(prop, "escape") == 0) return B_REGEXP_ESCAPE;
    }
    return 0;
}

// A name node standing for a builtin function that no scope declares.
static Node *builtin_name(Analyzer *A, int id, int line, int col) {
    const BuiltinInfo *info = NULL;
    for (int i = 0; i < N_BUILTINS; i++) {
        if (BUILTINS[i].id == id) info = &BUILTINS[i];
    }
    Sym *sym = (Sym *)arena_alloc(sizeof(Sym));
    memset(sym, 0, sizeof *sym);
    sym->name = (char *)(info ? info->name : "builtin");
    sym->kind = SYM_BUILTIN;
    sym->builtinId = id;
    sym->isConst = true;
    sym->ty = ty_fn(NULL, 0, info ? info->ret() : T_unknown, false, false);
    Node *n = synth_node(A, N_NAME, line, col);
    n->as.name.value = sym->name;
    n->as.name.sym = sym;
    n->t = sym->ty;
    return n;
}

static Node *analyze_call(Analyzer *A, Node *e) {
    NodeVec *args = &e->as.call.args;
    bool has_spread = false;
    for (int i = 0; i < args->len; i++) {
        args->data[i] = analyze_expr(A, args->data[i]);
        if (args->data[i]->kind == N_SPREAD) has_spread = true;
    }
    Ty **arg_tys = args->len ? (Ty **)arena_alloc(sizeof(Ty *) * (size_t)args->len) : NULL;
    for (int i = 0; i < args->len; i++) {
        Node *a = args->data[i];
        arg_tys[i] = a->kind == N_SPREAD ? T_unknown : (a->t ? a->t : T_unknown);
    }

    // A static method of `String` or `Number` is an ordinary builtin function.
    if (e->as.call.callee->kind == N_MEMBER) {
        Node *obj = e->as.call.callee->as.member.object;
        if (obj->kind == N_NAME && obj->as.name.sym &&
            obj->as.name.sym->kind == SYM_BUILTIN) {
            int id = static_builtin_id(obj->as.name.sym->builtinId,
                                       e->as.call.callee->as.member.prop);
            if (id) e->as.call.callee = builtin_name(A, id, e->line, e->col);
        }
    }

    if (e->as.call.callee->kind == N_MEMBER) {
        Node *callee = analyze_member(A, e->as.call.callee);
        e->as.call.callee = callee;
        MemberKind mk = callee->as.member.memberKind;
        if (mk == MK_BUILTIN) {
            reject_named_args(args, e->line, e->col);
            const MethodInfo *info = method_by_id(callee->as.member.methodId);
            // A host method is a runtime exception boundary: it can park a
            // Tandem exception and return a value the program never uses. If
            // the program has no other reason to check for one, the call's
            // result would be read as if the call had succeeded.
            if (info && info->family == FAM_HOST) A->hasThrow = true;
            const MethodArity *arity = method_arity(callee->as.member.methodId);
            if (arity && !has_spread) {
                if (args->len < arity->min || args->len > arity->max)
                    compile_error(e->line, e->col, "%s",
                                  arity_message(str_fmt("'%s'", callee->as.member.prop),
                                                arity->min, arity->max, args->len));
                for (int i = 0; arity->sig && arity->sig[i] && i < args->len; i++) {
                    Node *arg = args->data[i];
                    if (arg->kind == N_SPREAD) break;
                    Ty *at = arg->t ? arg->t : T_unknown;
                    if (sig_accepts(at, arity->sig[i])) continue;
                    // A conversion the caller can write is worth naming: a
                    // number argument refused here is what `Number(x)` is for,
                    // and the alternative this language does not have is the
                    // reference's silent coercion.
                    // An explicitly `any` binding keeps the runtime call. The
                    // caller has said the checker cannot see this value, and
                    // the runtime is where such a value is refused; refusing it
                    // here would take away the backstop for every program that
                    // takes an `any` and hands it straight to `Math`.
                    TypeAnn *declAnn = arg->kind == N_NAME && arg->as.name.sym
                                           ? arg->as.name.sym->ann
                                           : NULL;
                    bool dynamic = declAnn && declAnn->kind == ANN_PRIM &&
                                   declAnn->as.prim == PRIM_ANY;
                    if (arity->sig[i] == 'n' && !dynamic)
                        compile_error(arg->line, arg->col,
                                      "argument %d of '%s' expects %s but got %s; write "
                                      "Number(x) to convert it",
                                      i + 1, callee->as.member.prop,
                                      sig_expects(arity->sig[i]), ty_name(at));
                    compile_error(arg->line, arg->col,
                                  "argument %d of '%s' expects %s but got %s; pass a "
                                  "value of type %s",
                                  i + 1, callee->as.member.prop,
                                  sig_expects(arity->sig[i]), ty_name(at),
                                  sig_expects(arity->sig[i]));
                }
            }
            e->as.call.methodId = callee->as.member.methodId;
            Node *object = callee->as.member.object;
            // Element-preserving mutations are checked against the array's
            // element type: push, unshift and fill all store values into it.
            int mid = e->as.call.methodId;
            if ((mid == CG_M_BUF_PTR || mid == CG_M_MEM_VIEW ||
                 mid == CG_M_BUF_GET_PTR || mid == CG_M_BUF_SET_PTR) &&
                !A->unsafeDepth)
                compile_error(e->line, e->col,
                              "'%s' hands a machine address between memory and C: it is "
                              "only allowed inside an `unsafe { }` block",
                              callee->as.member.prop);
            Ty *ot = object->t ? object->t : T_unknown;
            Ty *elem = ot->k == TY_ARRAY
                           ? ot->elem
                           : (ot->k == TY_TUPLE ? ty_union(ot->elems, ot->nelems)
                                                : NULL);
            if ((mid == CG_M_ARR_PUSH || mid == CG_M_ARR_UNSHIFT ||
                 mid == CG_M_ARR_FILL) &&
                elem && elem->k != TY_UNKNOWN && elem->k != TY_NEVER) {
                for (int i = 0; i < args->len; i++) {
                    Node *arg = args->data[i];
                    if (arg->kind == N_SPREAD) continue;
                    Ty *at = arg->t ? arg->t : T_unknown;
                    if (!ty_is_subtype(at, elem))
                        compile_error(arg->line, arg->col,
                                      "array element expects %s but got %s; store a "
                                      "value of type %s, or change the array's element "
                                      "type to %s",
                                      ty_name(elem), ty_name(at), ty_name(elem),
                                      ty_name(at));
                }
            }
            e->t = info ? info->ret(object->t ? object->t : T_unknown, arg_tys, args->len)
                        : T_unknown;
            return e;
        }
        if (mk == MK_METHOD || mk == MK_STATIC_METHOD || mk == MK_ABSTRACT) {
            FnNode *fn = callee->as.member.fn;
            // An instance call hands the method its receiver. A member whose
            // first parameter is not the declaring class binds nothing there,
            // so there is no instance for the call to be about: refuse it
            // rather than run a body that cannot reach the object it was
            // called on. Native members take their receiver in C.
            if (mk != MK_STATIC_METHOD && fn->owner && !fn->owner->isNative &&
                !fn->recvParam)
                compile_error(e->line, e->col,
                              "'%s.%s' binds no receiver: declare its first parameter as '%s'",
                              fn->owner->name, fn->name,
                              str_fmt("self: %s", fn->owner->name));
            analyze_fn(A, fn);
            normalize_named_args(A, args, &fn->params, fn_label(fn), e->line, e->col);
            check_call_args(A, fn, args, has_spread, e->line, e->col, NULL);
            e->as.call.target = fn;
            e->as.call.methodSelf = true;
            Ty *ret = fn->tparams.len
                          ? solve_generic_call(fn, args, &e->as.call.targs, e->line, e->col)
                          : fn->info->retTy;
            ret = subst_member(callee->as.member.object->t, callee->as.member.owner, ret);
            e->t = fn->isGenerator ? T_coroutine
                   : fn->isAsync   ? ty_promise(ret)
                                   : ret;
            return e;
        }
        reject_named_args(args, e->line, e->col);
        Ty *ct = callee->t ? callee->t : T_unknown;
        // Nullish types are allowed: an optional chain can produce them and
        // the call short-circuits at run time.
        if (ct->k != TY_UNKNOWN && ct->k != TY_FN && ct->k != TY_OBJECT &&
            ct->k != TY_UNDEFINED && ct->k != TY_NULL && ct->k != TY_NEVER)
            compile_error(e->line, e->col,
                          "Type error: %s is not a function; call a function value, or "
                          "check the value you are calling",
                          ty_name(ct));
        if (ct->k == TY_FN) {
            check_value_call(A, ct, args, has_spread, callee_label(callee), e->line,
                             e->col);
            e->t = ct->gen ? T_coroutine : ct->async ? ty_promise(ct->ret) : ct->ret;
        } else {
            // The instance forms answer a boolean, and the shape they are
            // called in is a condition or an assert, both of which want one.
            e->t = (callee->kind == N_MEMBER &&
                    is_own_method_name(callee->as.member.prop))
                       ? T_boolean
                       : T_unknown;
        }
        return e;
    }

    A->externCallee = e->as.call.callee;
    Node *callee = analyze_expr(A, e->as.call.callee);
    A->externCallee = NULL;
    e->as.call.callee = callee;

    if (callee->kind == N_NAME) {
        Sym *sym = callee->as.name.sym;
        if (sym->kind == SYM_BUILTIN) {
            reject_named_args(args, e->line, e->col);
            const BuiltinInfo *info = NULL;
            for (int i = 0; i < N_BUILTINS; i++) {
                if (BUILTINS[i].id == sym->builtinId) info = &BUILTINS[i];
            }
            if (!has_spread && args->len < info->min)
                compile_error(e->line, e->col, "%s",
                              arity_message(str_fmt("'%s'", sym->name), info->min,
                                            info->max, args->len));
            e->as.call.builtinId = info->id;
            if ((info->id == B_CSTR || info->id == B_CSTR_FREE ||
                 info->id == B_CSTR_TEXT) &&
                !A->unsafeDepth)
                compile_error(e->line, e->col,
                              "'%s' converts to or from a C string: a `cstring` is only "
                              "allowed inside an `unsafe { }` block",
                              sym->name);
            if (info->id == B_STRING && args->len == 1 && args->data[0]->t &&
                args->data[0]->t->k == TY_ENUM &&
                args->data[0]->t->en->sym)
                return enum_name_lookup(A, args->data[0], args->data[0]->t->en);
            e->t = info->ret();
            return e;
        }
        FnNode *direct_fn = sym->kind == SYM_FN ? sym->fn : sym->constFn;
        if (direct_fn && direct_fn->isExtern && !A->unsafeDepth)
            compile_error(e->line, e->col,
                          "'%s' is a C function: a call into C is only allowed inside "
                          "an `unsafe { }` block",
                          sym->name);
        if (direct_fn && direct_fn->cabi) A->hasThrow = true;
        if (direct_fn && !has_spread && !e->as.call.optional && !sym->mutable_) {
            FnNode *fn = direct_fn;
            analyze_fn(A, fn);
            char *label = sym->kind == SYM_FN ? fn_label(fn) : str_fmt("'%s'", sym->name);
            normalize_named_args(A, args, &fn->params, label, e->line, e->col);
            // A declared function already has a name of its own; only a value
            // the caller name is passed here, so the checks can name it.
            check_call_args(A, fn, args, has_spread, e->line, e->col,
                            sym->kind == SYM_FN ? NULL : label);
            // A function that is only ever called directly has every call in
            // view, so the types of its unannotated parameters can be inferred
            // from the arguments. The write is recorded on the parameter's
            // symbol and joined in the analysis fixpoint.
            if (fn->info && !fn->info->escapes) {
                for (int i = 0;
                     i < fn->params.len && i < args->len; i++) {
                    Param *p = fn->params.data[i];
                    if (!p->sym || p->ann || p->def || p->rest) continue;
                    Node *arg = args->data[i];
                    vec_push(p->sym->writes,
                             arg->kind == N_SPREAD ? T_unknown
                                                   : (arg->t ? arg->t : T_unknown));
                }
            }
            e->as.call.target = fn;
            Ty *ret = fn->tparams.len
                          ? solve_generic_call(fn, args, &e->as.call.targs, e->line, e->col)
                          : fn->info->retTy;
            e->t = fn->isGenerator  ? T_coroutine
                   : fn->isAsync    ? ty_promise(ret)
                                    : ret;
            return e;
        }
        if (sym->ann && sym->ann->kind == ANN_FN && !has_spread) {
            TypeAnn *ann = sym->ann;
            for (int i = 0; i < ann->as.fn.nparams && i < args->len; i++) {
                TypeAnn *want = ann->as.fn.params[i];
                if (want) {
                    char *what = str_fmt("argument %d of '%s'", i + 1, sym->name);
                    args->data[i] = check(A, args->data[i], want, what, e->line, e->col);
                }
            }
            e->t = ann->as.fn.ret ? ann_to_ty(ann->as.fn.ret) : T_unknown;
            return e;
        }
    }

    reject_named_args(args, e->line, e->col);
    Ty *ct = callee->t ? callee->t : T_unknown;
    if (e->as.call.optional) {
        ct = strip_nullish(ct);
        // Statically nullish: the call short-circuits to undefined.
        if (ct->k == TY_NEVER) {
            e->t = T_undefined;
            return e;
        }
    }
    if (ct->k != TY_UNKNOWN && ct->k != TY_FN && ct->k != TY_OBJECT)
        compile_error(e->line, e->col,
                      "Type error: %s is not a function; call a function value, or "
                      "check the value you are calling",
                      ty_name(ct));
    if (ct->k == TY_FN)
        check_value_call(A, ct, args, has_spread, callee_label(callee), e->line, e->col);
    if (ct->k == TY_FN && ct->gen) e->t = T_coroutine;
    else if (ct->k == TY_FN && ct->async) e->t = ty_promise(ct->ret);
    else if (ct->k == TY_FN) e->t = ct->ret;
    else e->t = T_unknown;
    return e;
}

static Node *analyze_new(Analyzer *A, Node *e) {
    Node *callee = analyze_expr(A, e->as.newExpr.callee);
    e->as.newExpr.callee = callee;
    bool has_spread = false;
    for (int i = 0; i < e->as.newExpr.args.len; i++) {
        e->as.newExpr.args.data[i] = analyze_expr(A, e->as.newExpr.args.data[i]);
        if (e->as.newExpr.args.data[i]->kind == N_SPREAD) has_spread = true;
    }
    if (callee->kind == N_NAME && callee->as.name.sym &&
        callee->as.name.sym->kind == SYM_HOST) {
        const char *host = callee->as.name.sym->hostName;
        if (strcmp(host, "Map") == 0 || strcmp(host, "Set") == 0 ||
            strcmp(host, "URLSearchParams") == 0) {
            reject_named_args(&e->as.newExpr.args, e->line, e->col);
            // `new Map<string, number>()` keeps the two annotations so its
            // methods can check their key and value; a bare `new Map()` states
            // nothing and every member stays dynamic.
            if (strcmp(host, "Map") == 0 && e->as.newExpr.targs.len == 2) {
                e->t = ty_map(e->as.newExpr.targs.data[0], e->as.newExpr.targs.data[1]);
                return e;
            }
            e->t = T_object;
            return e;
        }
    }
    if (callee->kind == N_NAME && callee->as.name.sym &&
        callee->as.name.sym->kind == SYM_BUILTIN) {
        // `new RegExp(p, f)` builds the same object `RegExp(p, f)` does: the
        // constructor returns its own object, so `new` adds nothing.
        reject_named_args(&e->as.newExpr.args, e->line, e->col);
        const BuiltinInfo *info = NULL;
        for (int i = 0; i < N_BUILTINS; i++) {
            if (BUILTINS[i].id == callee->as.name.sym->builtinId) info = &BUILTINS[i];
        }
        if (info && !has_spread && e->as.newExpr.args.len < info->min)
            compile_error(e->line, e->col, "%s",
                          arity_message(str_fmt("'new %s'", info->name), info->min,
                                        info->max, e->as.newExpr.args.len));
        e->as.newExpr.builtinId = info->id;
        e->t = info->ret();
        return e;
    }
    if (callee->kind == N_NAME && callee->as.name.sym &&
        callee->as.name.sym->kind == SYM_CLASS) {
        ClassDecl *cls = callee->as.name.sym->cls;
        analyze_class(A, cls);
        if (cls->isAbstract)
            compile_error(e->line, e->col, "Cannot instantiate abstract class '%s'; extend it and instantiate the subclass",
                          cls->name);
        FnNode *ctor = NULL;
        for (ClassDecl *k = cls; !ctor && k; k = k->parent) ctor = k->ctor;
        if (ctor)
            check_access(A, ctor->owner, ctor->access, "constructor", e->line,
                         e->col);
        normalize_named_args(A, &e->as.newExpr.args, &cls->ctorFn->params,
                             str_fmt("constructor of class '%s'", cls->name),
                             e->line, e->col);
        check_call_args(A, cls->ctorFn, &e->as.newExpr.args, has_spread, e->line, e->col, NULL);
        e->as.newExpr.cls = cls;
        int n = cls->tparams.len;
        if (n == 0) {
            e->t = ty_class(cls);
            return e;
        }
        // Box<number>(1): explicit type arguments, and inference from the
        // constructor arguments for whatever is left.
        Ty **solved = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)n);
        for (int i = 0; i < n; i++) solved[i] = NULL;
        for (int i = 0; i < e->as.newExpr.targs.len && i < n; i++)
            solved[i] = ann_to_ty(e->as.newExpr.targs.data[i]);
        for (int i = 0; i < cls->ctorFn->params.len && i < e->as.newExpr.args.len; i++) {
            Param *p = cls->ctorFn->params.data[i];
            Node *arg = e->as.newExpr.args.data[i];
            if (!p->ann || p->rest || arg->kind == N_SPREAD) continue;
            ty_unify(ann_to_ty(p->ann), arg->t ? arg->t : T_unknown, &cls->tparams,
                     solved);
        }
        for (int i = 0; i < n; i++) {
            if (solved[i]) continue;
            TypeParam *tp = cls->tparams.data[i];
            solved[i] = tp->constraint
                            ? ty_subst(ann_to_ty(tp->constraint), &cls->tparams, solved)
                            : T_unknown;
        }
        for (int i = 0; i < n; i++) {
            TypeParam *tp = cls->tparams.data[i];
            if (!tp->constraint) continue;
            Ty *want = ty_subst(ann_to_ty(tp->constraint), &cls->tparams, solved);
            if (!ty_is_subtype(solved[i], want))
                compile_error(e->line, e->col,
                              "Type '%s' does not satisfy constraint '%s' of type parameter '%s'; pass a type that satisfies the constraint",
                              ty_name(solved[i]), ty_name(want), tp->name);
        }
        e->t = ty_class_args(cls, solved, n);
        return e;
    }
    e->as.newExpr.dynamic = true;
    A->hasDynamicNew = true;
    e->t = T_unknown;
    return e;
}

static Ty *obj_index_type(Ty *obj, Node *index, bool for_write, int line, int col) {
    if (!obj) return T_unknown;
    if (obj->k == TY_ARRAY) return obj->elem ? obj->elem : T_unknown;
    if (obj->k == TY_TUPLE) {
        // A constant in-range index knows its position exactly.
        if (index->kind == N_NUM) {
            int i = (int)index->as.num.value;
            if ((double)i == index->as.num.value && i >= 0 && i < obj->nelems)
                return obj->elems[i];
        }
        return obj->nelems ? ty_union(obj->elems, obj->nelems) : T_unknown;
    }
    if (obj->k != TY_OBJECT) return T_unknown;
    if (index->kind == N_STR) {
        Ty *field = obj_field(obj, index->as.str.value);
        if (field) return field;
        if (obj->index) return obj->index;
        if (obj->nobj > 0)
            compile_error(line, col,
                          "Property '%s' does not exist on object type %s; check the "
                          "spelling, or add it to the type",
                          index->as.str.value, ty_name(obj));
        return T_unknown;
    }
    if (obj->index) return obj->index;
    if (obj->nobj == 0) return T_unknown;
    if (for_write)
        compile_error(line, col,
                      "Cannot add properties to %s through a dynamic index; declare the property in the type, or use a Map", ty_name(obj));
    Ty **vals = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)obj->nobj);
    for (int i = 0; i < obj->nobj; i++) vals[i] = obj->objVals[i];
    return ty_union(vals, obj->nobj);
}

static Node *analyze_assign(Analyzer *A, Node *e) {
    Node *target = e->as.assign.target;

    if (target->kind == N_NAME) {
        Sym *sym = target->as.name.sym;
        target->t = narrow_current(A, sym);
        Node *stored;
        if (e->as.assign.op == OP_ASSIGN) {
            stored = analyze_expr(A, e->as.assign.value);
        } else if (e->as.assign.compound) {
            // Already rewritten by an earlier pass; do not wrap it again.
            stored = analyze_expr(A, e->as.assign.value);
        } else {
            Node *value = analyze_expr(A, e->as.assign.value);
            BinOp op = e->as.assign.op;
            Node *folded = fold_binary(A, op, target, value, e->line, e->col);
            if (folded) {
                stored = folded;
            } else {
                Node *bin = (Node *)arena_alloc(sizeof(Node));
                memset(bin, 0, sizeof *bin);
                bin->kind = N_BINARY;
                bin->line = e->line;
                bin->col = e->col;
                bin->mod = A->mod;
                bin->as.binary.op = op;
                bin->as.binary.left = target;
                bin->as.binary.right = value;
                bin->t = binary_type(op, target->t ? target->t : T_unknown,
                                     value->t ? value->t : T_unknown);
                stored = bin;
            }
            e->as.assign.compound = true;
        }
        char *what = str_fmt("'%s'", sym->name);
        Node *checked = check(A, stored, sym->ann, what, e->line, e->col);
        vec_push(sym->writes, checked->t ? checked->t : T_unknown);
        // The assigned type replaces any refinement from an earlier guard.
        if (narrowable(sym)) narrow_set(A, sym, checked->t ? checked->t : T_unknown);
        e->as.assign.value = checked;
        e->t = checked->t ? checked->t : T_unknown;
        return e;
    }

    if (target->kind == N_INDEX) {
        Node *object = analyze_expr(A, target->as.index.object);
        Node *index = analyze_expr(A, target->as.index.index);
        target->as.index.object = object;
        target->as.index.index = index;
        Ty *elemTy = obj_index_type(object->t, index, true, e->line, e->col);
        target->t = object->t && object->t->k == TY_STRING
                        ? T_string
                        : (object->t && (object->t->k == TY_OBJECT ||
                                         object->t->k == TY_ARRAY ||
                                         object->t->k == TY_TUPLE)
                               ? elemTy
                               : T_unknown);
        Node *stored;
        if (e->as.assign.op == OP_ASSIGN || e->as.assign.compound) {
            stored = analyze_expr(A, e->as.assign.value);
        } else {
            Node *value = analyze_expr(A, e->as.assign.value);
            BinOp op = e->as.assign.op;
            Node *bin = (Node *)arena_alloc(sizeof(Node));
            memset(bin, 0, sizeof *bin);
            bin->kind = N_BINARY;
            bin->line = e->line;
            bin->col = e->col;
            bin->mod = A->mod;
            bin->as.binary.op = op;
            bin->as.binary.left = target;
            bin->as.binary.right = value;
            bin->t = binary_type(op, target->t ? target->t : T_unknown,
                                 value->t ? value->t : T_unknown);
            stored = bin;
            e->as.assign.compound = true;
        }
        TypeAnn *elem_ann =
            object->kind == N_NAME ? object->as.name.sym->checkedArray : NULL;
        if (object->t && object->t->k == TY_OBJECT && elemTy) {
            Ty *have = stored->t ? stored->t : T_unknown;
            if (!ty_is_subtype(have, elemTy))
                compile_error(e->line, e->col,
                              "property expects %s but got %s; assign a value of type "
                              "%s, or change the field's type to %s",
                              ty_name(elemTy), ty_name(have), ty_name(elemTy),
                              ty_name(have));
        }
        if (object->t &&
            (object->t->k == TY_ARRAY || object->t->k == TY_TUPLE) && elemTy &&
            elemTy->k != TY_UNKNOWN && elemTy->k != TY_NEVER) {
            Ty *have = stored->t ? stored->t : T_unknown;
            if (!ty_is_subtype(have, elemTy))
                compile_error(e->line, e->col,
                              "array element expects %s but got %s; store a value of "
                              "type %s, or change the array's element type to %s",
                              ty_name(elemTy), ty_name(have), ty_name(elemTy),
                              ty_name(have));
        }
        Node *checked = check(A, stored, elem_ann, "array element", e->line, e->col);
        e->as.assign.value = checked;
        e->t = checked->t ? checked->t : T_unknown;
        return e;
    }

    // member target
    Node *object = analyze_expr(A, target->as.member.object);
    target->as.member.object = object;
    Ty *ot = object->t ? object->t : T_unknown;
    const char *prop = target->as.member.prop;
    bool is_static = false;
    ClassDecl *cls = member_class(object, &is_static);
    TypeAnn *ann = NULL;
    Ty *wantTy = NULL;
    char *what = NULL;
    Node *read = NULL;

    if (cls) {
        Member m = class_find_member(cls, prop, is_static, true);
        if (m.field)
            check_access(A, m.owner, m.field->access, prop, e->line, e->col);
        else if (m.fn)
            check_access(A, m.owner, m.fn->access, prop, e->line, e->col);
        switch (m.kind) {
            case MEM_FIELD:
                if (!is_static && m.field && m.field->overridden) {
                    target->as.member.memberKind = MK_DYNAMIC;
                    target->t = subst_member(ot, m.owner,
                                             m.field ? field_ty(m.field) : T_unknown);
                    ann = m.ann;
                    if (m.field && m.field->optional) {
                        ann = NULL;
                        wantTy = target->t;
                    }
                    break;
                }
                target->as.member.memberKind = is_static ? MK_STATIC_FIELD : MK_FIELD;
                target->as.member.fieldIndex = m.index;
                target->as.member.owner = m.owner;
                target->t = subst_member(ot, m.owner,
                                         m.field ? field_ty(m.field) : T_unknown);
                ann = m.ann;
                what = str_fmt("field '%s' of class '%s'", prop, m.owner->name);
                // An optional field also accepts undefined, which the plain
                // annotation cannot express: check against the union instead.
                if (m.field && m.field->optional) {
                    ann = NULL;
                    wantTy = target->t;
                }
                break;
            case MEM_SETTER:
                analyze_member_fn(A, m.owner, m.fn);
                target->as.member.memberKind = MK_SETTER;
                target->as.member.fn = m.fn;
                target->as.member.owner = m.owner;
                target->t = T_unknown;
                if (m.fn->params.len)
                    ann = m.fn->params.data[0]->ann;
                what = str_fmt("property '%s' of class '%s'", prop, m.owner->name);
                break;
            case MEM_GETTER:
                compile_error(e->line, e->col,
                              "Cannot assign to read-only property '%s' of class '%s'; add a setter, or remove the assignment",
                              prop, cls->name);
                break;
            case MEM_METHOD:
            case MEM_ABSTRACT:
                compile_error(e->line, e->col, "Cannot assign to method '%s' of class '%s'; call the method instead",
                              prop, cls->name);
                break;
            case MEM_NONE:
                compile_error(e->line, e->col,
                              is_static
                                  ? "Class '%s' has no static member '%s'; check the "
                                    "spelling, or declare a static member"
                                  : "Property '%s' does not exist on class '%s'; check "
                                    "the spelling, or declare it on the class",
                              is_static ? cls->name : prop,
                              is_static ? prop : cls->name);
                break;
        }
    } else if (ot->k == TY_OBJECT) {
        Ty *field = obj_field(ot, prop);
        if (!field) field = ot->index;
        if (!field && ot->nobj > 0)
            compile_error(e->line, e->col,
                          "Property '%s' does not exist on object type %s; check the "
                          "spelling, or add it to the type",
                          prop, ty_name(ot));
        target->as.member.memberKind = MK_DYNAMIC;
        target->t = field ? field : T_unknown;
        wantTy = field;
        what = str_fmt("property '%s'", prop);
    } else if (ot->k == TY_INTERFACE) {
        IfaceMember *im = iface_find_member(ot->iface, prop);
        if (!im)
            compile_error(e->line, e->col,
                          "Property '%s' does not exist on interface '%s'; check the "
                          "spelling, or declare it on the interface",
                          prop, ot->iface->name);
        if (im->isMethod)
            compile_error(e->line, e->col, "Cannot assign to method '%s' of interface '%s'; call the method instead",
                          prop, ot->iface->name);
        target->as.member.memberKind = MK_DYNAMIC;
        target->t = ann_to_ty(im->ann);
    } else {
        check_primitive_member(ot, prop, e->line, e->col);
        target->as.member.memberKind = MK_DYNAMIC;
        target->t = T_unknown;
    }

    Node *stored;
    if (e->as.assign.op == OP_ASSIGN) {
        stored = analyze_expr(A, e->as.assign.value);
    } else if (e->as.assign.compound) {
        stored = analyze_expr(A, e->as.assign.value);
    } else {
        Node *value = analyze_expr(A, e->as.assign.value);
        BinOp op = e->as.assign.op;
        if (cls) {
            // Read through the getter or field, write through the setter.
            read = (Node *)arena_alloc(sizeof(Node));
            memcpy(read, target, sizeof *read);
            read = analyze_member(A, read);
        }
        Node *bin = (Node *)arena_alloc(sizeof(Node));
        memset(bin, 0, sizeof *bin);
        bin->kind = N_BINARY;
        bin->line = e->line;
        bin->col = e->col;
        bin->mod = A->mod;
        bin->as.binary.op = op;
        bin->as.binary.left = read ? read : target;
        bin->as.binary.right = value;
        bin->t = binary_type(op, bin->as.binary.left->t ? bin->as.binary.left->t : T_unknown,
                             value->t ? value->t : T_unknown);
        stored = bin;
        e->as.assign.compound = true;
    }
    Node *checked = check(A, stored, ann, what ? what : prop, e->line, e->col);
    if (wantTy) {
        Ty *have = stored->t ? stored->t : T_unknown;
        if (!ty_is_subtype(have, wantTy))
            compile_error(e->line, e->col, "%s expects %s but got %s; %s", what,
                          ty_name(wantTy), ty_name(have),
                          type_fix(what, ty_name(wantTy), ty_name(have)));
    }
    e->as.assign.value = checked;
    e->t = checked->t ? checked->t : T_unknown;
    return e;
}

static Node *analyze_expr_inner(Analyzer *A, Node *e) {
    switch (e->kind) {
        case N_NUM:
            // An integral literal is the default integer width; one written
            // with a fraction or an exponent is the double, and one written
            // with a trailing `w` is an exact 64-bit word.
            e->t = e->as.num.isWord ? T_word : e->as.num.frac ? T_f64 : T_i64;
            return e;
        case N_STR:
            e->t = T_string;
            return e;
        case N_REGEX:
            // The regexp object's methods are resolved dynamically.
            e->t = T_object;
            return e;
        case N_BOOL:
            e->t = T_boolean;
            return e;
        case N_NULL:
            e->t = T_null;
            return e;
        case N_UNDEF:
            e->t = T_undefined;
            return e;

        case N_NAME: {
            Sym *sym = e->as.name.sym;
            if (sym->kind == SYM_MODULE) {
                if (sym->module && sym->module->isCAbiModule)
                    compile_error(e->line, e->col,
                                  "The external module '%s' is not a value: call one of its "
                                  "declared functions",
                                  sym->name);
                // A namespace used as a value becomes a plain object holding
                // the module's exports.
                e->t = T_object;
                return e;
            }
            if (sym->kind == SYM_INTERFACE)
                compile_error(e->line, e->col, "Cannot use an interface as a value; use a value that implements it");
            if (sym->kind == SYM_ALIAS)
                compile_error(e->line, e->col,
                              "Cannot use the type alias '%s' as a value; use a value of that type instead", sym->name);
            if (sym->constValue) return literal_node(A, sym->constValue, e->line, e->col);
            if (sym->kind == SYM_FN && sym->fn && sym->fn->isExtern &&
                A->externCallee != e)
                compile_error(e->line, e->col,
                              "'%s' is a C function: it has no Tandem value, so it can "
                              "only be called, directly, inside an `unsafe { }` block",
                              sym->name);
            if (sym->kind == SYM_FN && sym->fn) {
                analyze_fn(A, sym->fn);
                e->t = fn_type(sym->fn);
            } else {
                e->t = narrow_current(A, sym);
            }
            return e;
        }

        case N_ARRAY: {
            Ty **types = e->as.block.items.len
                             ? (Ty **)arena_alloc(sizeof(Ty *) *
                                                  (size_t)e->as.block.items.len)
                             : NULL;
            for (int i = 0; i < e->as.block.items.len; i++) {
                Node *el = analyze_expr(A, e->as.block.items.data[i]);
                e->as.block.items.data[i] = el;
                types[i] = el->kind == N_SPREAD ? T_unknown : (el->t ? el->t : T_unknown);
            }
            e->t = ty_array(e->as.block.items.len
                                ? ty_union(types, e->as.block.items.len)
                                : T_unknown);
            return e;
        }

        case N_TEMPLATE:
            for (int i = 0; i < e->as.templateLit.parts.len; i++)
                e->as.templateLit.parts.data[i] =
                    analyze_expr(A, e->as.templateLit.parts.data[i]);
            e->t = T_string;
            return e;

        case N_OBJECT: {
            int n = e->as.objectLit.values.len;
            char **keys = n ? (char **)arena_alloc(sizeof(char *) * (size_t)n) : NULL;
            Ty **vals = n ? (Ty **)arena_alloc(sizeof(Ty *) * (size_t)n) : NULL;
            int out = 0;
            bool inexact = false;
            for (int i = 0; i < n; i++) {
                Node *v = analyze_expr(A, e->as.objectLit.values.data[i]);
                e->as.objectLit.values.data[i] = v;
                char *key = e->as.objectLit.keys.data[i];
                if (!key) {
                    // An object spread. A known shape merges exactly; anything
                    // else makes the result "some object".
                    Node *src = v->kind == N_SPREAD ? v->as.spread.arg : v;
                    Ty *st = src->t ? src->t : T_unknown;
                    if (st->k == TY_OBJECT && st->nobj > 0 && !inexact) {
                        for (int j = 0; j < st->nobj; j++) {
                            keys[out] = st->objKeys[j];
                            vals[out] = st->objVals[j];
                            out++;
                        }
                    } else {
                        inexact = true;
                    }
                    continue;
                }
                keys[out] = key;
                vals[out] = v->t ? v->t : T_unknown;
                out++;
            }
            e->t = inexact ? T_object : ty_object(keys, vals, out);
            return e;
        }

        case N_SPREAD:
            e->as.spread.arg = analyze_expr(A, e->as.spread.arg);
            e->t = T_unknown;
            return e;

        case N_NAMED_ARG:
            e->as.namedArg.value = analyze_expr(A, e->as.namedArg.value);
            e->t = e->as.namedArg.value->t;
            return e;

        case N_REST: {
            Node *src = analyze_expr(A, e->as.rest.source);
            e->as.rest.source = src;
            Ty *st = src->t ? src->t : T_unknown;
            if (e->as.rest.object) {
                e->t = T_object;
            } else {
                e->t = st->k == TY_ARRAY ? ty_array(st->elem) : ty_array(T_unknown);
            }
            return e;
        }

        // A pattern's iterator is a runtime value the checker does not name,
        // but a slot's type is the element the source would have at that index:
        // that is what an array or tuple pattern binds today, and a program that
        // reads the slot must go on seeing the element type.
        case N_PAT_ITER:
            e->as.patIter.source = analyze_expr(A, e->as.patIter.source);
            e->t = T_unknown;
            return e;
        case N_PAT_SLOT: {
            e->as.patSlot.iter = analyze_expr(A, e->as.patSlot.iter);
            Node *src = analyze_expr(A, e->as.patSlot.source);
            e->as.patSlot.source = src;
            e->as.patSlot.index = analyze_expr(A, e->as.patSlot.index);
            Ty *st = src->t ? src->t : T_unknown;
            if (st->k == TY_ARRAY || st->k == TY_TUPLE)
                e->t = obj_index_type(st, e->as.patSlot.index, false, e->line, e->col);
            else if (st->k == TY_STRING)
                e->t = T_string;
            else
                e->t = T_unknown;
            return e;
        }

        case N_BORROW:
            e->as.borrow.expr = analyze_expr(A, e->as.borrow.expr);
            e->t = e->as.borrow.expr->t ? e->as.borrow.expr->t : T_unknown;
            return e;

        case N_FN:
            analyze_fn(A, e->as.fnExpr.fn);
            e->t = fn_type(e->as.fnExpr.fn);
            return e;

        case N_CALL:
            return analyze_call(A, e);

        case N_MEMBER:
            return analyze_member(A, e);

        case N_INDEX: {
            Node *object = analyze_expr(A, e->as.index.object);
            Node *index = analyze_expr(A, e->as.index.index);
            e->as.index.object = object;
            e->as.index.index = index;
            Ty *ot = object->t ? object->t : T_unknown;
            if (e->as.index.optional) {
                ot = strip_nullish(ot);
                if (ot->k == TY_NEVER) {
                    e->t = T_undefined;
                    return e;
                }
            }
            if (object->kind == N_NAME && object->as.name.sym &&
                object->as.name.sym->kind == SYM_HOST &&
                strcmp(object->as.name.sym->hostName, "env") == 0) {
                Ty *options[2] = {T_string, T_undefined};
                e->t = ty_union(options, 2);
                return e;
            }
            if (ot->k == TY_ENUM) {
                Ty *it = index->t ? index->t : T_unknown;
                // By name reads the number, by number reads the name back.
                e->t = it->k == TY_STRING ? T_f64
                      : it->k == TY_NUMBER || it->k == TY_ENUM ? T_string
                                                               : T_unknown;
                return e;
            }
            e->t = ot->k == TY_STRING
                       ? T_string
                       : obj_index_type(object->t, index, false, e->line, e->col);
            return e;
        }

        case N_AS: {
            Node *inner = analyze_expr(A, e->as.asExpr.expr);
            e->as.asExpr.expr = inner;
            Ty *want = ann_to_ty(e->as.asExpr.ann);
            Ty *have = inner->t ? inner->t : T_unknown;
            // A pointer and a word are the same 64-bit address; the conversion
            // is exact and only exists inside the unsafe boundary.
            if (want->k == TY_PTR) {
                if (have->k != TY_WORD && have->k != TY_PTR &&
                    have->k != TY_UNKNOWN && have->k != TY_PARAM)
                    compile_error(e->line, e->col,
                                  "Type error: only an exact word converts to ptr; a "
                                  "pointer-sized address must be written as a word");
                if (!A->unsafeDepth)
                    compile_error(e->line, e->col,
                                  "Type error: converting a word to a pointer is only "
                                  "allowed inside an `unsafe { }` block");
                e->t = T_ptr;
                return e;
            }
            if (have->k == TY_PTR) {
                if (want->k != TY_WORD)
                    compile_error(e->line, e->col,
                                  "Type error: a pointer converts only to a word; a %s "
                                  "cannot hold an address exactly, use `as word` first",
                                  ty_name(want));
                if (!A->unsafeDepth)
                    compile_error(e->line, e->col,
                                  "Type error: converting a pointer to a word is only "
                                  "allowed inside an `unsafe { }` block");
                e->t = T_word;
                return e;
            }
            // A word conversion is explicit and exact in both directions: a
            // number becomes a word when it is a whole value in range, and a
            // word becomes a number only when that representation holds it.
            if (want->k == TY_WORD) {
                if (have->k != TY_WORD && have->k != TY_NUMBER &&
                    have->k != TY_UNKNOWN && have->k != TY_PARAM &&
                    have->k != TY_UNKNOWN)
                    compile_error(e->line, e->col,
                                  "Type error: cannot convert %s to word; convert a "
                                  "number with `as word`",
                                  ty_name(have));
                e->t = T_word;
                return e;
            }
            if (have->k == TY_WORD && want->k == TY_NUMBER) {
                uint64_t wv = 0;
                if (word_const_of(inner, &wv)) {
                    double d = (double)wv;
                    bool exact =
                        d < 18446744073709551616.0 && (uint64_t)d == wv;
                    const char *tname =
                        want->bits == 0 ? "f64"
                        : want->bits == 8 ? (want->signedInt ? "i8" : "u8")
                        : want->bits == 16 ? (want->signedInt ? "i16" : "u16")
                        : want->bits == 32 ? (want->signedInt ? "i32" : "u32")
                                           : (want->signedInt ? "i64" : "u64");
                    if (!exact)
                        compile_error(e->line, e->col,
                                      "Type error: the word %llu cannot be held "
                                      "exactly by %s",
                                      (unsigned long long)wv, tname);
                    bool in_range = true;
                    if (want->bits != 0) {
                        if (want->signedInt) {
                            double hi = want->bits == 8 ? 127.0
                                      : want->bits == 16 ? 32767.0
                                      : want->bits == 32 ? 2147483647.0
                                                         : 9223372036854775807.0;
                            in_range = d <= hi;
                        } else {
                            double hi = want->bits == 8 ? 255.0
                                      : want->bits == 16 ? 65535.0
                                      : want->bits == 32 ? 4294967295.0
                                                         : 18446744073709551615.0;
                            in_range = d <= hi;
                        }
                    }
                    if (!in_range)
                        compile_error(e->line, e->col,
                                      "Type error: the word %llu is out of range "
                                      "for %s",
                                      (unsigned long long)wv, tname);
                }
                e->t = want;
                return e;
            }
            // An assertion is trusted: for a class or an interface it only
            // changes what the checker believes. A primitive has to change
            // representation, so that one is enforced there and then.
            if (want->k == TY_NUMBER || want->k == TY_STRING ||
                want->k == TY_BOOLEAN) {
                // Only a value the checker already knows has that
                // representation can skip the check: `any` is exactly where an
                // assertion earns its keep.
                if (have->k != want->k)
                    e->as.asExpr.expr = check(A, inner, e->as.asExpr.ann,
                                              "an assertion", e->line, e->col);
            }
            e->t = want;
            return e;
        }

        case N_OPT_CHAIN: {
            Node *inner = analyze_expr(A, e->as.optChain.expr);
            e->as.optChain.expr = inner;
            Ty *options[2] = {inner->t ? inner->t : T_unknown, T_undefined};
            e->t = ty_union(options, 2);
            return e;
        }

        case N_IMPORT_EXPR: {
            e->as.importExpr.spec = analyze_expr(A, e->as.importExpr.spec);
            e->t = ty_promise(T_object);
            return e;
        }

        case N_UNARY: {
            Node *arg = analyze_expr(A, e->as.unary.arg);
            if (e->as.unary.op == OP_DELETE) {
                e->as.unary.arg = arg;
                e->t = T_boolean;
                return e;
            }
            Node *folded = fold_unary(A, e->as.unary.op, arg, e->line, e->col);
            if (folded) return folded;
            e->as.unary.arg = arg;
            Ty *at = arg->t ? arg->t : T_unknown;
            if (at->k == TY_WORD && e->as.unary.op == OP_NEG)
                compile_error(e->line, e->col,
                              "Type error: cannot negate a word; a word is unsigned, "
                              "write `0w - w` or a two's-complement literal");
            if (e->as.unary.op == OP_NOT) {
                e->t = T_boolean;
            } else if (e->as.unary.op == OP_TYPEOF) {
                e->t = T_string;
            } else if (e->as.unary.op == OP_NEG && at->k == TY_NUMBER &&
                       at->bits != 0) {
                if (at->signedInt) e->t = at;
                else if (at->bits == 8) e->t = T_i16;
                else if (at->bits == 16) e->t = T_i32;
                else if (at->bits == 32) e->t = T_i64;
                else e->t = T_f64;
            } else if (e->as.unary.op == OP_BNOT && at->k == TY_WORD) {
                e->t = T_word;
            } else if (e->as.unary.op == OP_BNOT &&
                       (at->k == TY_UNKNOWN || at->k == TY_PARAM)) {
                e->t = T_unknown;
            } else if (e->as.unary.op == OP_BNOT && at->k == TY_NUMBER &&
                       at->bits != 0) {
                e->t = T_i64;
            } else if ((e->as.unary.op == OP_INC || e->as.unary.op == OP_DEC) &&
                       at->k == TY_NUMBER) {
                e->t = at;
            } else {
                e->t = T_f64;
            }
            return e;
        }

        case N_POSTFIX: {
            e->as.postfix.arg = analyze_expr(A, e->as.postfix.arg);
            Ty *pt = e->as.postfix.arg->t ? e->as.postfix.arg->t : T_unknown;
            e->t = pt->k == TY_NUMBER ? pt : T_f64;
            return e;
        }

        case N_BINARY: {
            Node *left = analyze_expr(A, e->as.binary.left);
            Node *right = analyze_expr(A, e->as.binary.right);
            Node *folded = fold_binary(A, e->as.binary.op, left, right, e->line, e->col);
            if (folded) {
                // Division answers the double even when the folded value is
                // whole: `let x: i64 = 8 / 2` is still a double in an integer
                // slot, which is part of what `/` means.
                if (e->as.binary.op == OP_DIV && folded->kind == N_NUM) {
                    folded->as.num.frac = true;
                    folded->t = T_f64;
                }
                return folded;
            }
            check_operands(A, e->as.binary.op, left, right, e->line, e->col);
            e->as.binary.left = left;
            e->as.binary.right = right;
            e->t = binary_type(e->as.binary.op, left->t ? left->t : T_unknown,
                               right->t ? right->t : T_unknown);
            return e;
        }

        case N_LOGICAL: {
            Node *left = analyze_expr(A, e->as.logical.left);
            ConstValue *known = const_of(left);
            if (known && e->as.logical.op == OP_NULLISH) {
                bool nullish = known->k == CV_NULL || known->k == CV_UNDEF;
                if (!nullish) return left;
                Node *right = analyze_expr(A, e->as.logical.right);
                e->as.logical.left = left;
                e->as.logical.right = right;
                return right;
            }
            if (known) {
                bool truthy = truthy_const(known);
                if (e->as.logical.op == OP_AND && !truthy) return left;
                if (e->as.logical.op == OP_OR && truthy) return left;
                Node *right = analyze_expr(A, e->as.logical.right);
                e->as.logical.left = left;
                e->as.logical.right = right;
                e->t = right->t ? right->t : T_unknown;
                return e;
            }
            int mark = A->narrows.len;
            if (e->as.logical.op == OP_AND) narrow_cond(A, left, true);
            else if (e->as.logical.op == OP_OR) narrow_cond(A, left, false);
            Node *right = analyze_expr(A, e->as.logical.right);
            A->narrows.len = mark;
            e->as.logical.left = left;
            e->as.logical.right = right;
            e->t = ty_join(left->t ? left->t : T_unknown, right->t ? right->t : T_unknown);
            return e;
        }

        case N_TERNARY: {
            Node *cond = analyze_expr(A, e->as.ternary.cond);
            ConstValue *known = const_of(cond);
            if (known) return analyze_expr(A, truthy_const(known) ? e->as.ternary.then
                                                                  : e->as.ternary.els);
            int mark = A->narrows.len;
            narrow_cond(A, cond, true);
            Node *then = analyze_expr(A, e->as.ternary.then);
            A->narrows.len = mark;
            narrow_cond(A, cond, false);
            Node *els = analyze_expr(A, e->as.ternary.els);
            A->narrows.len = mark;
            e->as.ternary.cond = cond;
            e->as.ternary.then = then;
            e->as.ternary.els = els;
            e->t = ty_join(then->t ? then->t : T_unknown, els->t ? els->t : T_unknown);
            return e;
        }

        case N_ASSIGN:
            return analyze_assign(A, e);

        case N_AWAIT: {
            A->hasThrow = true; // a rejected await is a catchable exception
            e->as.awaitExpr.arg = analyze_expr(A, e->as.awaitExpr.arg);
            Ty *at = e->as.awaitExpr.arg->t;
            e->t = at && at->k == TY_PROMISE ? at->elem : T_unknown;
            return e;
        }

        case N_YIELD:
            if (e->as.yieldExpr.arg)
                e->as.yieldExpr.arg = analyze_expr(A, e->as.yieldExpr.arg);
            e->t = T_unknown;
            return e;

        case N_CHECK: {
            Node *inner = analyze_expr(A, e->as.check.expr);
            e->as.check.expr = inner;
            // The first pass often inserts a check before a variable's type
            // has converged (for example an object assigned to an interface).
            // Once the type proves the annotation, the check is redundant:
            // drop it, exactly like a check that was never needed.
            Ty *t = inner->t ? inner->t : T_unknown;
            if (ann_is_subtype(t, e->as.check.ann)) return inner;
            e->t = ann_to_ty(e->as.check.ann);
            ann_table_intern(&A->anns, e->as.check.ann);
            return e;
        }

        case N_NEW:
            return analyze_new(A, e);

        case N_THIS: {
            ClassDecl *cls = e->as.thisExpr.cls;
            if (e->as.thisExpr.isSuper) {
                e->t = T_object;
            } else if (e->as.thisExpr.isStatic || !cls) {
                e->t = T_object;
            } else {
                e->t = ty_class(cls);
            }
            return e;
        }

        case N_SUPER_CALL: {
            ClassDecl *cls = e->as.superCall.cls;
            analyze_class(A, cls->parent);
            bool has_spread = false;
            for (int i = 0; i < e->as.superCall.args.len; i++) {
                e->as.superCall.args.data[i] = analyze_expr(A, e->as.superCall.args.data[i]);
                if (e->as.superCall.args.data[i]->kind == N_SPREAD) has_spread = true;
            }
            normalize_named_args(A, &e->as.superCall.args,
                                 &cls->parent->ctorFn->params,
                                 str_fmt("constructor of class '%s'",
                                         cls->parent->name),
                                 e->line, e->col);
            check_call_args(A, cls->parent->ctorFn, &e->as.superCall.args, has_spread,
                            e->line, e->col, NULL);
            e->as.superCall.target = cls->parent->ctorFn;
            e->t = T_undefined;
            return e;
        }

        case N_INSTANCEOF: {
            e->as.instanceOf.value = analyze_expr(A, e->as.instanceOf.value);
            Node *cls_expr = analyze_expr(A, e->as.instanceOf.clsExpr);
            e->as.instanceOf.clsExpr = cls_expr;
            Sym *cls_sym = cls_expr->kind == N_NAME ? cls_expr->as.name.sym : NULL;
            bool builtin_class =
                cls_sym && cls_sym->kind == SYM_HOST &&
                (strcmp(cls_sym->hostName, "Map") == 0 ||
                 strcmp(cls_sym->hostName, "Set") == 0 ||
                 strcmp(cls_sym->hostName, "URLSearchParams") == 0);
            if (!cls_sym || (cls_sym->kind != SYM_CLASS && !builtin_class))
                compile_error(e->line, e->col,
                              "'is' expects a class on the right-hand side; write a class name on the right of 'is'");
            if (cls_sym->kind == SYM_CLASS) e->as.instanceOf.cls = cls_sym->cls;
            e->t = T_boolean;
            return e;
        }

        default:
            return e;
    }
}

static Node *analyze_expr(Analyzer *A, Node *e) {
    DEPTH_GUARD(e->line, e->col);
    Node *n = analyze_expr_inner(A, e);
    DEPTH_LEAVE();
    return n;
}

// ---- entry point ---------------------------------------------------------

// ---- ownership of manually managed buffers -------------------------------
//
// `memory.alloc` creates an owned buffer and `memory.free` consumes it. This
// pass follows each variable through the analysed body and reports the two
// mistakes that can be proven locally: a use after free and a double free.
// It is flow-sensitive (branches join, loops are conservative) and tracks
// variables, not objects: an alias made before a free is not followed.

// What is known about a variable that has held a manual buffer: it still owns
// one, it was freed, or its ownership was moved elsewhere. `shared`/`mut`
// count live borrows of that owner; `sticky` marks a borrow stored in a
// variable, which lives to the end of the block instead of the statement.
enum { OWN_NONE, OWN_LIVE, OWN_FREED, OWN_MOVED };

typedef struct {
    int sym;
    int state;
    int shared;
    bool mut;
    bool sticky;
} OwnEntry;

typedef struct {
    OwnEntry *items;
    int len;
    int cap;
} OwnState;

static OwnEntry *own_find(OwnState *st, int sym) {
    for (int i = 0; i < st->len; i++)
        if (st->items[i].sym == sym) return &st->items[i];
    return NULL;
}

static const OwnEntry *own_find_c(const OwnState *st, int sym) {
    for (int i = 0; i < st->len; i++)
        if (st->items[i].sym == sym) return &st->items[i];
    return NULL;
}

static OwnEntry *own_add(OwnState *st, int sym) {
    if (st->len == st->cap) {
        int old = st->cap;
        st->cap = old ? old * 2 : 8;
        st->items = (OwnEntry *)arena_realloc(
            st->items, sizeof(OwnEntry) * (size_t)old,
            sizeof(OwnEntry) * (size_t)st->cap);
    }
    OwnEntry *e = &st->items[st->len++];
    memset(e, 0, sizeof *e);
    e->sym = sym;
    e->state = OWN_NONE;
    return e;
}

static int own_state(const OwnState *st, int sym) {
    const OwnEntry *e = own_find_c(st, sym);
    return e ? e->state : OWN_NONE;
}

static void own_set(OwnState *st, int sym, int state) {
    OwnEntry *e = own_find(st, sym);
    if (!e) e = own_add(st, sym);
    e->state = state;
}

// A borrow of an owner: shared (counted) or exclusive (`mut`).
static void own_borrow(OwnState *st, int sym, bool mut, bool sticky) {
    OwnEntry *e = own_find(st, sym);
    if (!e) e = own_add(st, sym);
    if (mut)
        e->mut = true;
    else
        e->shared++;
    if (sticky) e->sticky = true;
}

static OwnState own_copy(const OwnState *src) {
    OwnState out = {NULL, 0, 0};
    for (int i = 0; i < src->len; i++) {
        OwnEntry *e = own_add(&out, src->items[i].sym);
        *e = src->items[i];
    }
    return out;
}

// After a branch a variable keeps a state only when every path agrees on it.
// Disagreement (freed on one path, live on another) is unknown, which is
// conservative: a later use is not reported, and the runtime still checks it.
// Borrows take the union: if any path may still hold one, it is live.
static OwnState own_join(const OwnState *a, const OwnState *b) {
    OwnState out = {NULL, 0, 0};
    for (int i = 0; i < a->len; i++) {
        const OwnEntry *ea = &a->items[i];
        const OwnEntry *eb = own_find_c(b, ea->sym);
        int state = eb && eb->state == ea->state ? ea->state : OWN_NONE;
        int shared = eb && eb->shared > ea->shared ? eb->shared : ea->shared;
        bool mut = ea->mut || (eb && eb->mut);
        bool sticky = ea->sticky || (eb && eb->sticky);
        if (state == OWN_NONE && !shared && !mut) continue;
        OwnEntry *e = own_add(&out, ea->sym);
        e->state = state;
        e->shared = shared;
        e->mut = mut;
        e->sticky = sticky;
    }
    for (int i = 0; i < b->len; i++) {
        if (own_find_c(a, b->items[i].sym)) continue;
        const OwnEntry *eb = &b->items[i];
        if (eb->state == OWN_NONE && !eb->shared && !eb->mut) continue;
        *own_add(&out, eb->sym) = *eb;
    }
    return out;
}

// Temporary borrows end with their statement; stored ones live to the end of
// the block.
static void own_release_temporaries(OwnState *st) {
    for (int i = 0; i < st->len; i++) {
        if (st->items[i].sticky) continue;
        st->items[i].shared = 0;
        st->items[i].mut = false;
    }
}

// At the end of a block every borrow made in it ends. Restore the borrow
// fields of the block's entry state, keeping the ownership states reached
// inside.
static void own_restore_borrows(OwnState *st, const OwnState *saved) {
    for (int i = 0; i < st->len; i++) {
        OwnEntry *e = &st->items[i];
        const OwnEntry *s = own_find_c(saved, e->sym);
        e->shared = s ? s->shared : 0;
        e->mut = s ? s->mut : false;
        e->sticky = s ? s->sticky : false;
    }
    for (int i = 0; i < saved->len; i++) {
        if (own_find_c(st, saved->items[i].sym)) continue;
        OwnEntry *e = own_add(st, saved->items[i].sym);
        e->shared = saved->items[i].shared;
        e->mut = saved->items[i].mut;
        e->sticky = saved->items[i].sticky;
    }
}

// A plain read of an owner conflicts with an exclusive borrow.
static void own_check_access(OwnState *st, Node *e) {
    if (!e || e->kind != N_NAME || !e->as.name.sym) return;
    const OwnEntry *ent = own_find_c(st, e->as.name.sym->id);
    if (ent && ent->mut)
        compile_error(e->line, e->col,
                      "Cannot use '%s': it is mutably borrowed; finish the borrow before reading it", e->as.name.value);
}

// Moving or freeing an owner conflicts with any live borrow.
static void own_check_no_borrow(OwnState *st, Node *e, const char *what) {
    if (!e || e->kind != N_NAME || !e->as.name.sym) return;
    const OwnEntry *ent = own_find_c(st, e->as.name.sym->id);
    if (ent && (ent->shared || ent->mut))
        compile_error(e->line, e->col, "Cannot %s '%s': it is borrowed; wait for the borrow to end first", what,
                      e->as.name.value);
}

// An exclusive borrow needs the owner to be completely unborrowed.
static void own_check_can_borrow_mut(OwnState *st, Node *e) {
    if (!e || e->kind != N_NAME || !e->as.name.sym) return;
    const OwnEntry *ent = own_find_c(st, e->as.name.sym->id);
    if (ent && (ent->shared || ent->mut))
        compile_error(e->line, e->col,
                      "Cannot borrow '%s' mutably: it is already borrowed; release the existing borrow first",
                      e->as.name.value);
}

// A borrow stored in a variable lives to the end of the block.
static void own_make_sticky(OwnState *st, int sym) {
    OwnEntry *e = own_find(st, sym);
    if (e) e->sticky = true;
}

static void own_check_fn(FnNode *fn);
static void own_check_class(ClassDecl *cls);
static void own_stmt(OwnState *st, Node *s);

// Deferred statements run at the end of their block, so replay them there in
// reverse registration order against the state the block exits with.
static void own_apply_defers(OwnState *st, NodeVec *defers) {
    for (int i = defers->len - 1; i >= 0; i--)
        own_stmt(st, defers->data[i]);
}

// Storing a value into a variable: a live buffer moves (the target becomes
// the owner and the source is unusable), a fresh allocation is owned by the
// target, anything else leaves the target untracked.
static void own_assign(OwnState *st, int target, Node *value) {
    if (value && value->kind == N_BORROW && value->as.borrow.expr->kind == N_NAME &&
        value->as.borrow.expr->as.name.sym) {
        // The borrow own_expr(value) just recorded is now held by a variable.
        own_make_sticky(st, value->as.borrow.expr->as.name.sym->id);
        own_set(st, target, OWN_NONE);
        return;
    }
    if (value && value->kind == N_NAME && value->as.name.sym &&
        own_state(st, value->as.name.sym->id) == OWN_LIVE) {
        own_set(st, value->as.name.sym->id, OWN_MOVED);
        own_set(st, target, OWN_LIVE);
        return;
    }
    if (value && value->kind == N_CALL &&
        value->as.call.methodId == CG_M_MEM_ALLOC) {
        own_set(st, target, OWN_LIVE);
        return;
    }
    own_set(st, target, OWN_NONE);
}

// Passing a buffer to a Tandem function transfers ownership unless it is
// passed as a borrow: the callee may keep or free an owned argument.
static void own_move(OwnState *st, Node *value) {
    if (!value || value->kind != N_NAME || !value->as.name.sym) return;
    own_check_no_borrow(st, value, "move");
    if (own_state(st, value->as.name.sym->id) == OWN_LIVE)
        own_set(st, value->as.name.sym->id, OWN_MOVED);
}

// The memory builtins borrow their buffer: read/size/readString shared,
// write/writeString exclusive. An explicit borrow argument already carries
// its own kind.
static void own_implicit_borrow(OwnState *st, Node *arg, bool mut) {
    if (!arg) return;
    if (arg->kind == N_BORROW) {
        if (mut && !arg->as.borrow.mutable)
            own_check_can_borrow_mut(st, arg->as.borrow.expr);
        return;
    }
    if (arg->kind != N_NAME || !arg->as.name.sym) return;
    if (mut) {
        own_check_can_borrow_mut(st, arg);
        own_borrow(st, arg->as.name.sym->id, true, false);
    } else {
        own_borrow(st, arg->as.name.sym->id, false, false);
    }
}

static void own_expr(OwnState *st, Node *e) {
    if (!e) return;
    switch (e->kind) {
        case N_NAME: {
            if (!e->as.name.sym) return;
            int state = own_state(st, e->as.name.sym->id);
            if (state == OWN_FREED)
                compile_error(e->line, e->col,
                              "Use after free: '%s' has already been freed; remove the earlier free, or use a different value",
                              e->as.name.value);
            if (state == OWN_MOVED)
                compile_error(e->line, e->col,
                              "Use after move: '%s' has already been moved; remove the earlier move, or clone the value",
                              e->as.name.value);
            own_check_access(st, e);
            return;
        }
        case N_CALL: {
            if (e->as.call.methodId == CG_M_MEM_FREE && e->as.call.args.len == 1 &&
                e->as.call.args.data[0]->kind == N_NAME) {
                Node *arg = e->as.call.args.data[0];
                Sym *sym = arg->as.name.sym;
                if (sym) {
                    own_check_no_borrow(st, arg, "free");
                    int state = own_state(st, sym->id);
                    if (state == OWN_FREED)
                        compile_error(arg->line, arg->col,
                                      "Double free: '%s' has already been freed; remove the second free",
                                      arg->as.name.value);
                    if (state == OWN_MOVED)
                        compile_error(arg->line, arg->col,
                                      "Use after move: '%s' has already been moved; remove the earlier move, or clone the value",
                                      arg->as.name.value);
                    own_set(st, sym->id, OWN_FREED);
                }
                return;
            }
            own_expr(st, e->as.call.callee);
            // A direct Tandem call takes ownership of its arguments; builtins
            // and host methods only borrow (memory.read, println, ...).
            bool moves = e->as.call.target && e->as.call.methodId == 0 &&
                         e->as.call.builtinId == 0;
            for (int i = 0; i < e->as.call.args.len; i++) {
                Node *arg = e->as.call.args.data[i];
                own_expr(st, arg);
                if (i == 0) {
                    int id = e->as.call.methodId;
                    if (id == CG_M_MEM_READ || id == CG_M_MEM_READ_STRING ||
                        id == CG_M_MEM_SIZE)
                        own_implicit_borrow(st, arg, false);
                    else if (id == CG_M_MEM_WRITE || id == CG_M_MEM_WRITE_STRING)
                        own_implicit_borrow(st, arg, true);
                }
                if (moves) own_move(st, arg);
            }
            return;
        }
        case N_ASSIGN: {
            Node *target = e->as.assign.target;
            if (e->as.assign.op != OP_ASSIGN) own_expr(st, target);
            own_expr(st, e->as.assign.value);
            if (target->kind == N_NAME && target->as.name.sym) {
                if (e->as.assign.op == OP_ASSIGN)
                    own_assign(st, target->as.name.sym->id, e->as.assign.value);
                else
                    own_set(st, target->as.name.sym->id, OWN_NONE);
            } else if (e->as.assign.op == OP_ASSIGN) {
                own_expr(st, target);
            }
            return;
        }
        case N_FN:
            own_check_fn(e->as.fnExpr.fn);
            return;
        case N_ARRAY:
            for (int i = 0; i < e->as.block.items.len; i++)
                own_expr(st, e->as.block.items.data[i]);
            return;
        case N_OBJECT:
            for (int i = 0; i < e->as.objectLit.values.len; i++)
                own_expr(st, e->as.objectLit.values.data[i]);
            return;
        case N_TEMPLATE:
            for (int i = 0; i < e->as.templateLit.parts.len; i++)
                own_expr(st, e->as.templateLit.parts.data[i]);
            return;
        case N_SPREAD: own_expr(st, e->as.spread.arg); return;
        case N_REST: own_expr(st, e->as.rest.source); return;
        case N_PAT_ITER: own_expr(st, e->as.patIter.source); return;
        case N_PAT_SLOT:
            own_expr(st, e->as.patSlot.iter);
            own_expr(st, e->as.patSlot.source);
            return;
        case N_NAMED_ARG: own_expr(st, e->as.namedArg.value); return;
        // A borrow reads the buffer but does not take ownership.
        case N_BORROW: {
            Node *inner = e->as.borrow.expr;
            own_expr(st, inner);
            if (inner->kind == N_NAME && inner->as.name.sym) {
                int sym = inner->as.name.sym->id;
                if (e->as.borrow.mutable) {
                    own_check_can_borrow_mut(st, inner);
                    own_borrow(st, sym, true, false);
                } else {
                    own_borrow(st, sym, false, false);
                }
            }
            return;
        }
        case N_OPT_CHAIN:
            own_expr(st, e->as.optChain.expr);
            return;
        case N_IMPORT_EXPR: own_expr(st, e->as.importExpr.spec); return;
        case N_MEMBER: own_expr(st, e->as.member.object); return;
        case N_INDEX:
            own_expr(st, e->as.index.object);
            own_expr(st, e->as.index.index);
            return;
        case N_UNARY: own_expr(st, e->as.unary.arg); return;
        case N_POSTFIX: own_expr(st, e->as.postfix.arg); return;
        case N_BINARY:
            own_expr(st, e->as.binary.left);
            own_expr(st, e->as.binary.right);
            return;
        case N_LOGICAL:
            own_expr(st, e->as.logical.left);
            own_expr(st, e->as.logical.right);
            return;
        case N_TERNARY:
            own_expr(st, e->as.ternary.cond);
            own_expr(st, e->as.ternary.then);
            own_expr(st, e->as.ternary.els);
            return;
        case N_AWAIT: own_expr(st, e->as.awaitExpr.arg); return;
        case N_YIELD: own_expr(st, e->as.yieldExpr.arg); return;
        case N_CHECK: own_expr(st, e->as.check.expr); return;
        case N_NEW:
            own_expr(st, e->as.newExpr.callee);
            for (int i = 0; i < e->as.newExpr.args.len; i++)
                own_expr(st, e->as.newExpr.args.data[i]);
            return;
        case N_SUPER_CALL:
            for (int i = 0; i < e->as.superCall.args.len; i++)
                own_expr(st, e->as.superCall.args.data[i]);
            return;
        case N_INSTANCEOF:
            own_expr(st, e->as.instanceOf.value);
            own_expr(st, e->as.instanceOf.clsExpr);
            return;
        default:
            return;
    }
}

static void own_stmt(OwnState *st, Node *s) {
    if (!s) return;
    switch (s->kind) {
        case N_BLOCK: {
            OwnState saved = own_copy(st);
            NodeVec defers = {NULL, 0, 0};
            for (int i = 0; i < s->as.block.items.len; i++) {
                Node *item = s->as.block.items.data[i];
                if (item->kind == N_DEFER) {
                    vec_push(defers, item->as.deferStmt.body);
                    continue;
                }
                own_stmt(st, item);
                own_release_temporaries(st);
            }
            // Borrows made in this block end here; deferred bodies run after.
            own_restore_borrows(st, &saved);
            own_apply_defers(st, &defers);
            own_restore_borrows(st, &saved);
            return;
        }
        case N_DEFER:
            // A braceless body is its own scope: the statement runs right
            // after it, so apply it now. Inside a block, N_BLOCK collects it
            // and runs it at the block's exit instead.
            own_stmt(st, s->as.deferStmt.body);
            return;
        case N_EXPR_STMT: own_expr(st, s->as.exprStmt.expr); return;
        case N_DESTRUCTURE:
            for (int i = 0; i < s->as.destructure.items.len; i++)
                own_stmt(st, s->as.destructure.items.data[i]);
            return;
        case N_DECL:
            own_expr(st, s->as.decl.init);
            if (s->as.decl.sym) {
                if (s->as.decl.init)
                    own_assign(st, s->as.decl.sym->id, s->as.decl.init);
                else
                    own_set(st, s->as.decl.sym->id, OWN_NONE);
            }
            return;
        case N_FN_DECL: own_check_fn(s->as.fnDecl.fn); return;
        case N_CLASS_DECL: own_check_class(s->as.classDecl.cls); return;
        case N_IF: {
            own_expr(st, s->as.ifs.cond);
            OwnState a = own_copy(st);
            own_stmt(&a, s->as.ifs.then);
            OwnState b = own_copy(st);
            if (s->as.ifs.els) own_stmt(&b, s->as.ifs.els);
            *st = own_join(&a, &b);
            return;
        }
        case N_WHILE: {
            own_expr(st, s->as.whileLoop.cond);
            OwnState saved = own_copy(st);
            OwnState body = own_copy(st);
            own_stmt(&body, s->as.whileLoop.body);
            *st = saved; // the body may run zero times
            return;
        }
        case N_DO_WHILE: {
            OwnState saved = own_copy(st);
            own_stmt(st, s->as.doWhile.body);
            own_expr(st, s->as.doWhile.cond);
            *st = saved; // and may run again
            return;
        }
        case N_FOR: {
            own_stmt(st, s->as.forLoop.init);
            own_expr(st, s->as.forLoop.cond);
            OwnState saved = own_copy(st);
            OwnState body = own_copy(st);
            own_stmt(&body, s->as.forLoop.body);
            own_expr(&body, s->as.forLoop.update);
            *st = saved;
            return;
        }
        case N_FOR_OF: {
            own_expr(st, s->as.forOf.iter);
            OwnState saved = own_copy(st);
            OwnState body = own_copy(st);
            if (s->as.forOf.sym) own_set(&body, s->as.forOf.sym->id, OWN_NONE);
            own_stmt(&body, s->as.forOf.body);
            *st = saved;
            return;
        }
        case N_SWITCH: {
            own_expr(st, s->as.switchStmt.disc);
            OwnState base = own_copy(st);
            OwnState joined = own_copy(&base);
            for (int i = 0; i < s->as.switchStmt.cases.len; i++) {
                Node *clause = s->as.switchStmt.cases.data[i];
                OwnState c = own_copy(&base);
                if (clause->as.caseClause.test)
                    own_expr(&c, clause->as.caseClause.test);
                for (int k = 0; k < clause->as.caseClause.body.len; k++)
                    own_stmt(&c, clause->as.caseClause.body.data[k]);
                joined = own_join(&joined, &c);
            }
            *st = joined;
            return;
        }
        case N_LABEL:
            own_stmt(st, s->as.label.stmt);
            return;
        case N_RETURN:
            own_expr(st, s->as.ret.arg);
            own_move(st, s->as.ret.arg);
            return;
        case N_THROW: own_expr(st, s->as.throwStmt.arg); return;
        case N_TRY: {
            OwnState base = own_copy(st);
            OwnState a = own_copy(&base);
            own_stmt(&a, s->as.tryStmt.body);
            OwnState b = own_copy(&base);
            if (s->as.tryStmt.handler) own_stmt(&b, s->as.tryStmt.handler);
            OwnState joined = own_join(&a, &b);
            if (s->as.tryStmt.finalizer) own_stmt(&joined, s->as.tryStmt.finalizer);
            *st = joined;
            return;
        }
        default:
            return;
    }
}

static void own_check_fn(FnNode *fn) {
    if (!fn || !fn->body || fn->isAbstract) return;
    OwnState st = {NULL, 0, 0};
    for (int i = 0; i < fn->params.len; i++) {
        if (fn->params.data[i]->sym)
            own_set(&st, fn->params.data[i]->sym->id, OWN_NONE);
    }
    own_stmt(&st, fn->body);
}

static void own_check_fn_once(FnNode *fn, IntMap *seen) {
    if (!fn || !fn->info) return;
    if (imap_get(seen, fn->info->id)) return;
    imap_put(seen, fn->info->id, (void *)1);
    own_check_fn(fn);
}

static void own_check_class(ClassDecl *cls) {
    if (!cls) return;
    IntMap seen;
    memset(&seen, 0, sizeof seen);
    own_check_fn_once(cls->ctorFn, &seen);
    own_check_fn_once(cls->fieldInitFn, &seen);
    own_check_fn_once(cls->staticInitFn, &seen);
    for (int i = 0; i < cls->methods.len; i++)
        own_check_fn_once(cls->methods.data[i], &seen);
    free(seen.keys);
    free(seen.vals);
}

void analyze(Program *prog, Analyzed *out) {
    types_init();

    Resolver R;
    memset(&R, 0, sizeof R);
    R.prog = prog;
    R.nextId = 1;
    resolve_all(&R);

    Analyzer A;
    memset(&A, 0, sizeof A);
    A.prog = prog;
    // Function ids are unique for the whole analysis. A function is normally
    // analysed in the first pass, but if one is first reached in a later pass
    // it must not reuse an id from an earlier one.
    A.nextFnId = 1;
    A.pass = 0;
    for (int pass = 0; pass < 8; pass++) {
        A.pass = pass;
        if (pass > 0) ann_table_free(&A.anns);
        ann_table_init(&A.anns);
        A.functions.len = 0;
        for (int i = 0; i < R.syms.len; i++) {
            R.syms.data[i]->writes.len = 0;
            R.syms.data[i]->constValue = NULL;
        }
        for (int i = 0; i < prog->modules.len; i++) {
            Module *m = prog->modules.data[i];
            A.mod = m;
            g_err_file = m->path;
            StmtsResult result = analyze_stmts(&A, &m->body);
            m->body = result.body;
        }
        bool changed = false;
        for (int i = 0; i < R.syms.len; i++) {
            Sym *s = R.syms.data[i];
            if (s->ann || s->kind == SYM_FN || s->kind == SYM_BUILTIN ||
                s->kind == SYM_HOST || s->kind == SYM_CLASS ||
                s->kind == SYM_INTERFACE || s->kind == SYM_MODULE)
                continue;
            Ty *next = s->writes.len ? ty_union(s->writes.data, s->writes.len) : T_unknown;
            if (!ty_same(next, s->ty)) {
                s->ty = next;
                changed = true;
            }
        }
        // A variable whose writes include an expression that reads the
        // variable itself, such as `total = total + i`, never escapes
        // `unknown`: the first pass sees `unknown + number`, which is
        // `unknown`, and every later pass starts from the same place. Seed the
        // type from the declaration initialiser so the fixpoint can climb.
        //
        // Only the first pass is seeded. Later passes start from the type the
        // previous round converged to, and the loop keeps going until nothing
        // changes, so the answer is a real fixpoint and a use that the seed
        // made look narrower than it is gets re-analysed with the converged
        // type.
        if (pass == 0) {
            for (int i = 0; i < R.syms.len; i++) {
                Sym *s = R.syms.data[i];
                if (!s->seedTy || s->ann) continue;
                if (s->kind == SYM_FN || s->kind == SYM_BUILTIN ||
                    s->kind == SYM_HOST || s->kind == SYM_PARAM ||
                    s->kind == SYM_CLASS || s->kind == SYM_INTERFACE ||
                    s->kind == SYM_MODULE)
                    continue;
                if (!ty_same(s->seedTy, s->ty)) {
                    s->ty = s->seedTy;
                    changed = true;
                }
            }
        }
        if (!changed && pass > 0) break;
    }

    // Ownership of manual buffers: a final flow-sensitive pass over the
    // analysed tree, per module and per function.
    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        g_err_file = m->path;
        OwnState st = {NULL, 0, 0};
        Node body;
        memset(&body, 0, sizeof body);
        body.kind = N_BLOCK;
        body.as.block.items = m->body;
        own_stmt(&st, &body);
    }

    out->prog = prog;
    out->anns = A.anns;
    out->functions = A.functions;
    out->syms = R.syms;
    out->hasThrow = A.hasThrow;
    out->hasDynamicNew = A.hasDynamicNew;
}
