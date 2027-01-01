// Static types used by the analyser and the code generator.
//
// These describe what the compiler can prove about an expression. `unknown`
// means "could be anything", `never` means "no value at all".

#include <limits.h>

#include "ast.h"

static Ty ty_unknown_v = {.k = TY_UNKNOWN};
static Ty ty_never_v = {.k = TY_NEVER};
// One object per named numeric type. The integer widths differ only in these
// two fields, so the checker's arithmetic rules read them rather than switching
// on a kind per width. `bits == 0` is the double.
static Ty ty_i8_v = {.k = TY_NUMBER, .bits = 8, .signedInt = true};
static Ty ty_u8_v = {.k = TY_NUMBER, .bits = 8, .signedInt = false};
static Ty ty_i16_v = {.k = TY_NUMBER, .bits = 16, .signedInt = true};
static Ty ty_u16_v = {.k = TY_NUMBER, .bits = 16, .signedInt = false};
static Ty ty_i32_v = {.k = TY_NUMBER, .bits = 32, .signedInt = true};
static Ty ty_u32_v = {.k = TY_NUMBER, .bits = 32, .signedInt = false};
static Ty ty_i64_v = {.k = TY_NUMBER, .bits = 64, .signedInt = true};
static Ty ty_u64_v = {.k = TY_NUMBER, .bits = 64, .signedInt = false};
static Ty ty_f64_v = {.k = TY_NUMBER, .bits = 0, .signedInt = true};
static Ty ty_char_v = {.k = TY_CHAR};
static Ty ty_string_v = {.k = TY_STRING};
static Ty ty_boolean_v = {.k = TY_BOOLEAN};
static Ty ty_null_v = {.k = TY_NULL};
static Ty ty_undefined_v = {.k = TY_UNDEFINED};
static Ty ty_coroutine_v = {.k = TY_COROUTINE};
static Ty ty_object_v = {.k = TY_OBJECT};
static Ty ty_cstring_v = {.k = TY_CSTRING};
static Ty ty_ptr_v = {.k = TY_PTR};
static Ty ty_word_v = {.k = TY_WORD};
static Ty ty_buffer_v = {.k = TY_BUFFER};

Ty *T_unknown = &ty_unknown_v;
Ty *T_never = &ty_never_v;
Ty *T_i8 = &ty_i8_v;
Ty *T_u8 = &ty_u8_v;
Ty *T_i16 = &ty_i16_v;
Ty *T_u16 = &ty_u16_v;
Ty *T_i32 = &ty_i32_v;
Ty *T_u32 = &ty_u32_v;
Ty *T_i64 = &ty_i64_v;
Ty *T_u64 = &ty_u64_v;
Ty *T_f64 = &ty_f64_v;
Ty *T_char = &ty_char_v;
Ty *T_string = &ty_string_v;
Ty *T_boolean = &ty_boolean_v;
Ty *T_null = &ty_null_v;
Ty *T_undefined = &ty_undefined_v;
Ty *T_coroutine = &ty_coroutine_v;
Ty *T_object = &ty_object_v;
Ty *T_cstring = &ty_cstring_v;
Ty *T_ptr = &ty_ptr_v;
Ty *T_word = &ty_word_v;
Ty *T_buffer = &ty_buffer_v;

void types_init(void) {}

const char *op_text(BinOp op) {
    switch (op) {
        case OP_ADD: return "+";
        case OP_SUB: return "-";
        case OP_MUL: return "*";
        case OP_DIV: return "/";
        case OP_MOD: return "%";
        case OP_LT: return "<";
        case OP_GT: return ">";
        case OP_LE: return "<=";
        case OP_GE: return ">=";
        case OP_EQ: return "==";
        case OP_NE: return "!=";
        case OP_SEQ: return "===";
        case OP_SNE: return "!==";
        case OP_AND: return "&&";
        case OP_OR: return "||";
        case OP_NULLISH: return "??";
        case OP_BAND: return "&";
        case OP_BOR: return "|";
        case OP_BXOR: return "^";
        case OP_SHL: return "<<";
        case OP_SHR: return ">>";
        case OP_USHR: return ">>>";
        case OP_IN: return "in";
        case OP_ASSIGN: return "=";
    }
    return "?";
}

static Ty *ty_new(TyKind k) {
    Ty *t = (Ty *)arena_alloc(sizeof(Ty));
    memset(t, 0, sizeof *t);
    t->k = k;
    return t;
}

Ty *ty_array(Ty *elem) {
    Ty *t = ty_new(TY_ARRAY);
    t->elem = elem;
    return t;
}

Ty *ty_tuple(Ty **elems, int n) {
    Ty *t = ty_new(TY_TUPLE);
    t->elems = elems;
    t->nelems = n;
    return t;
}

Ty *ty_promise(Ty *of) {
    Ty *t = ty_new(TY_PROMISE);
    t->elem = of;
    return t;
}

Ty *ty_fn(Ty **params, int nparams, Ty *ret, bool gen, bool async) {
    Ty *t = ty_new(TY_FN);
    t->params = params;
    t->nparams = nparams;
    t->ret = ret;
    t->gen = gen;
    t->async = async;
    // A type built without a signature says nothing about how many arguments
    // the call takes, so it accepts any: `fn_type` and annotation-built types
    // tighten these two to the count they know.
    t->maxArgs = INT_MAX;
    return t;
}

// A `new Map<K, V>()` instance. It is a plain object at run time; the two
// annotations are what let `get`, `set`, `has` and `delete` check their key.
Ty *ty_map(TypeAnn *key, TypeAnn *val) {
    Ty *t = ty_new(TY_OBJECT);
    t->mapKeyAnn = key;
    t->mapValAnn = val;
    return t;
}

Ty *ty_class(ClassDecl *cls) {
    if (!cls->ty) {
        cls->ty = ty_new(TY_CLASS);
        cls->ty->cls = cls;
    }
    return cls->ty;
}

// An enum's type. One per declaration: two enums with the same members are
// still different types, and a plain number is not one of them.
Ty *ty_enum(EnumDecl *decl) {
    if (!decl->ty) {
        decl->ty = ty_new(TY_ENUM);
        decl->ty->en = decl;
    }
    return decl->ty;
}

// An object literal's type: its exact shape. Keys are sorted so structural
// equality is a linear comparison; a duplicate key keeps the last value, which
// matches the literal's run-time behaviour (the later property wins).
Ty *ty_object(char **keys, Ty **vals, int n) {
    char **ks = n ? (char **)arena_alloc(sizeof(char *) * (size_t)n) : NULL;
    Ty **vs = n ? (Ty **)arena_alloc(sizeof(Ty *) * (size_t)n) : NULL;
    for (int i = 0; i < n; i++) {
        int j = i;
        while (j > 0 && strcmp(ks[j - 1], keys[i]) > 0) {
            ks[j] = ks[j - 1];
            vs[j] = vs[j - 1];
            j--;
        }
        ks[j] = keys[i];
        vs[j] = vals[i];
    }
    int out = 0;
    for (int i = 0; i < n; i++) {
        if (i + 1 < n && strcmp(ks[i], ks[i + 1]) == 0) continue; // keep the last
        ks[out] = ks[i];
        vs[out] = vs[i];
        out++;
    }
    Ty *t = ty_new(TY_OBJECT);
    t->objKeys = ks;
    t->objVals = vs;
    t->nobj = out;
    return t;
}

// An index-signature object (`Record<string, T>`): every key reads and writes
// T, and a key that is not there is still undefined at run time.
Ty *ty_record(Ty *value) {
    Ty *t = ty_new(TY_OBJECT);
    t->index = value ? value : T_unknown;
    return t;
}

Ty *obj_field(Ty *obj, const char *key) {
    if (!obj || obj->k != TY_OBJECT) return NULL;
    for (int i = 0; i < obj->nobj; i++) {
        if (strcmp(obj->objKeys[i], key) == 0) return obj->objVals[i];
    }
    return NULL;
}

Ty *ty_interface(IfaceDecl *iface) {
    if (!iface->ty) {
        iface->ty = ty_new(TY_INTERFACE);
        iface->ty->iface = iface;
    }
    return iface->ty;
}

Ty *ty_param(TypeParam *tp) {
    if (!tp->ty) {
        Ty *t = ty_new(TY_PARAM);
        t->tp = tp;
        tp->ty = t;
    }
    return tp->ty;
}

// A generic class or interface type with its arguments, e.g. Box<number>.
Ty *ty_class_args(ClassDecl *cls, Ty **targs, int ntargs) {
    if (ntargs == 0) return ty_class(cls);
    Ty *t = ty_new(TY_CLASS);
    t->cls = cls;
    t->targs = targs;
    t->ntargs = ntargs;
    return t;
}

static Ty *ty_interface_args(IfaceDecl *iface, Ty **targs, int ntargs) {
    if (ntargs == 0) return ty_interface(iface);
    Ty *t = ty_new(TY_INTERFACE);
    t->iface = iface;
    t->targs = targs;
    t->ntargs = ntargs;
    return t;
}

// Replaces the type parameters `tps` by `args` throughout `t`. Used when a
// member or a call is seen through a generic instantiation.
Ty *ty_subst(Ty *t, TypeParamVec *tps, Ty **args) {
    if (!t || tps->len == 0 || !args) return t;
    if (t->k == TY_PARAM) {
        for (int i = 0; i < tps->len; i++) {
            if (tps->data[i] == t->tp) return args[i] ? args[i] : T_unknown;
        }
        return t;
    }
    switch (t->k) {
        case TY_ARRAY:
            return ty_array(ty_subst(t->elem, tps, args));
        case TY_TUPLE: {
            Ty **elems = t->nelems
                             ? (Ty **)arena_alloc(sizeof(Ty *) * (size_t)t->nelems)
                             : NULL;
            for (int i = 0; i < t->nelems; i++)
                elems[i] = ty_subst(t->elems[i], tps, args);
            return ty_tuple(elems, t->nelems);
        }
        case TY_PROMISE:
            return ty_promise(ty_subst(t->elem, tps, args));
        case TY_UNION: {
            Ty **options = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)t->noptions);
            for (int i = 0; i < t->noptions; i++)
                options[i] = ty_subst(t->options[i], tps, args);
            return ty_union(options, t->noptions);
        }
        case TY_FN: {
            Ty **params = t->nparams
                              ? (Ty **)arena_alloc(sizeof(Ty *) * (size_t)t->nparams)
                              : NULL;
            for (int i = 0; i < t->nparams; i++)
                params[i] = t->params[i] ? ty_subst(t->params[i], tps, args) : NULL;
            return ty_fn(params, t->nparams, ty_subst(t->ret, tps, args), t->gen,
                         t->async);
        }
        case TY_OBJECT: {
            Ty **vals = t->nobj ? (Ty **)arena_alloc(sizeof(Ty *) * (size_t)t->nobj) : NULL;
            for (int i = 0; i < t->nobj; i++) vals[i] = ty_subst(t->objVals[i], tps, args);
            Ty *out = ty_object(t->objKeys, vals, t->nobj);
            out->index = t->index ? ty_subst(t->index, tps, args) : NULL;
            return out;
        }
        case TY_CLASS:
        case TY_INTERFACE: {
            if (t->ntargs == 0) return t;
            Ty **targs = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)t->ntargs);
            for (int i = 0; i < t->ntargs; i++) targs[i] = ty_subst(t->targs[i], tps, args);
            if (t->k == TY_CLASS)
                return ty_class_args(t->cls, targs, t->ntargs);
            return ty_interface_args(t->iface, targs, t->ntargs);
        }
        default:
            return t;
    }
}

bool ty_same(Ty *a, Ty *b) {
    if (a->k != b->k) return false;
    switch (a->k) {
        case TY_ARRAY:
            return ty_same(a->elem, b->elem);
        case TY_TUPLE:
            if (a->nelems != b->nelems) return false;
            for (int i = 0; i < a->nelems; i++) {
                if (!ty_same(a->elems[i], b->elems[i])) return false;
            }
            return true;
        case TY_PROMISE:
            return ty_same(a->elem, b->elem);
        case TY_UNION: {
            if (a->noptions != b->noptions) return false;
            for (int i = 0; i < a->noptions; i++) {
                bool found = false;
                for (int j = 0; j < b->noptions; j++) {
                    if (ty_same(a->options[i], b->options[j])) {
                        found = true;
                        break;
                    }
                }
                if (!found) return false;
            }
            return true;
        }
        case TY_FN: {
            if (a->nparams != b->nparams) return false;
            for (int i = 0; i < a->nparams; i++) {
                Ty *p = a->params[i];
                Ty *q = b->params[i];
                if (p == NULL || q == NULL) {
                    if (p != q) return false;
                } else if (!ty_same(p, q)) {
                    return false;
                }
            }
            return ty_same(a->ret, b->ret) && a->gen == b->gen &&
                   a->async == b->async;
        }
        case TY_CLASS:
        case TY_INTERFACE: {
            bool same_entity = a->k == TY_CLASS ? a->cls == b->cls : a->iface == b->iface;
            if (!same_entity) return false;
            if (a->ntargs != b->ntargs) return false;
            for (int i = 0; i < a->ntargs; i++) {
                if (!ty_same(a->targs[i], b->targs[i])) return false;
            }
            return true;
        }
        case TY_ENUM:
            return a->en == b->en;
        case TY_PARAM:
            return a->tp == b->tp;
        case TY_OBJECT: {
            if (a->nobj != b->nobj) return false;
            for (int i = 0; i < a->nobj; i++) {
                if (strcmp(a->objKeys[i], b->objKeys[i]) != 0) return false;
                if (!ty_same(a->objVals[i], b->objVals[i])) return false;
            }
            if ((a->index == NULL) != (b->index == NULL)) return false;
            if (a->index && !ty_same(a->index, b->index)) return false;
            return true;
        }
        default:
            return true;
    }
}

Ty *ty_union(Ty **options, int n) {
    Ty **flat = NULL;
    int count = 0, cap = 0;
    for (int i = 0; i < n; i++) {
        Ty *o = options[i];
        if (o->k == TY_UNKNOWN) return T_unknown;
        if (o->k == TY_NEVER) continue;
        Ty **inner = o->k == TY_UNION ? o->options : &o;
        int inner_n = o->k == TY_UNION ? o->noptions : 1;
        for (int j = 0; j < inner_n; j++) {
            Ty *cand = inner[j];
            bool dup = false;
            for (int k = 0; k < count; k++) {
                if (ty_same(flat[k], cand)) {
                    dup = true;
                    break;
                }
            }
            if (dup) continue;
            if (count == cap) {
                cap = cap ? cap * 2 : 4;
                flat = (Ty **)arena_realloc(flat, (size_t)count * sizeof(Ty *),
                                            (size_t)cap * sizeof(Ty *));
            }
            flat[count++] = cand;
        }
    }
    if (count == 0) return T_never;
    if (count == 1) return flat[0];
    Ty *t = ty_new(TY_UNION);
    t->options = flat;
    t->noptions = count;
    return t;
}

Ty *ty_join(Ty *a, Ty *b) {
    if (a->k == TY_UNKNOWN || b->k == TY_UNKNOWN) return T_unknown;
    if (a->k == TY_NEVER) return b;
    if (b->k == TY_NEVER) return a;
    if (a->k == TY_TUPLE && b->k == TY_TUPLE && a->nelems == b->nelems) {
        Ty **elems = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)a->nelems);
        for (int i = 0; i < a->nelems; i++) elems[i] = ty_join(a->elems[i], b->elems[i]);
        return ty_tuple(elems, a->nelems);
    }
    if (a->k == TY_OBJECT && b->k == TY_OBJECT) {
        if (a->index || b->index) {
            // An index signature covers every key, so the join keeps one and
            // joins into it the values either shape can produce.
            Ty *idx = a->index ? a->index : b->index;
            if (a->index && b->index) idx = ty_join(a->index, b->index);
            for (int i = 0; i < a->nobj; i++) idx = ty_join(idx, a->objVals[i]);
            for (int i = 0; i < b->nobj; i++) idx = ty_join(idx, b->objVals[i]);
            return ty_record(idx);
        }
        // The same shape joins field by field; different shapes only share
        // "some object", the type every object satisfies.
        if (a->nobj == 0 || b->nobj == 0) return T_object;
        if (a->nobj != b->nobj) return T_object;
        Ty **vals = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)a->nobj);
        for (int i = 0; i < a->nobj; i++) {
            if (strcmp(a->objKeys[i], b->objKeys[i]) != 0) return T_object;
            vals[i] = ty_join(a->objVals[i], b->objVals[i]);
        }
        return ty_object(a->objKeys, vals, a->nobj);
    }
    Ty *options[2] = {a, b};
    return ty_union(options, 2);
}

// Solves type parameters by structural unification: `want` may contain
// TY_PARAM nodes, `have` is the argument's type. Solved entries are joined
// when a parameter appears more than once.
void ty_unify(Ty *want, Ty *have, TypeParamVec *tps, Ty **solved) {
    if (!want || !have) return;
    if (want->k == TY_PARAM) {
        for (int i = 0; i < tps->len; i++) {
            if (tps->data[i] != want->tp) continue;
            if (!solved[i])
                solved[i] = have;
            else if (!ty_same(solved[i], have))
                solved[i] = ty_join(solved[i], have);
            return;
        }
        return;
    }
    if (have->k == TY_UNKNOWN) return;
    switch (want->k) {
        case TY_ARRAY:
            if (have->k == TY_ARRAY) ty_unify(want->elem, have->elem, tps, solved);
            return;
        case TY_TUPLE:
            if (have->k == TY_TUPLE && have->nelems == want->nelems) {
                for (int i = 0; i < want->nelems; i++)
                    ty_unify(want->elems[i], have->elems[i], tps, solved);
            } else if (have->k == TY_ARRAY) {
                for (int i = 0; i < want->nelems; i++)
                    ty_unify(want->elems[i], have->elem, tps, solved);
            }
            return;
        case TY_PROMISE:
            if (have->k == TY_PROMISE) ty_unify(want->elem, have->elem, tps, solved);
            return;
        case TY_FN:
            if (have->k == TY_FN) {
                for (int i = 0; i < want->nparams && i < have->nparams; i++)
                    ty_unify(want->params[i], have->params[i], tps, solved);
                ty_unify(want->ret, have->ret, tps, solved);
            }
            return;
        case TY_UNION:
            for (int i = 0; i < want->noptions; i++)
                ty_unify(want->options[i], have, tps, solved);
            return;
        case TY_OBJECT:
            if (have->k == TY_OBJECT) {
                for (int i = 0; i < want->nobj; i++) {
                    Ty *h = obj_field(have, want->objKeys[i]);
                    if (h) ty_unify(want->objVals[i], h, tps, solved);
                }
                if (want->index) {
                    Ty *h = have->index;
                    for (int i = 0; i < have->nobj; i++)
                        h = h ? ty_join(h, have->objVals[i]) : have->objVals[i];
                    if (h) ty_unify(want->index, h, tps, solved);
                }
            }
            return;
        case TY_CLASS:
        case TY_INTERFACE:
            if (have->k == want->k && have->ntargs == want->ntargs &&
                (want->k == TY_CLASS ? have->cls == want->cls
                                     : have->iface == want->iface)) {
                for (int i = 0; i < want->ntargs; i++)
                    ty_unify(want->targs[i], have->targs[i], tps, solved);
            }
            return;
        default:
            return;
    }
}

// Is every value of type `a` usable where `b` is expected? A permissive check:
// unknown on either side is accepted, since neither proves anything.
bool ty_is_subtype(Ty *a, Ty *b) {
    if (!a || !b) return true;
    if (a->k == TY_NEVER) return true;
    if (a->k == TY_UNKNOWN || b->k == TY_UNKNOWN) return true;
    if (a->k == TY_UNION) {
        for (int i = 0; i < a->noptions; i++) {
            if (!ty_is_subtype(a->options[i], b)) return false;
        }
        return true;
    }
    if (b->k == TY_UNION) {
        for (int i = 0; i < b->noptions; i++) {
            if (ty_is_subtype(a, b->options[i])) return true;
        }
        return false;
    }
    if (a->k == TY_CLASS && b->k == TY_INTERFACE)
        return class_implements(a->cls, b->iface);
    // An enum value is a number: it may be used wherever a number is wanted.
    // The reverse is not true, which is what keeps `Color` distinct.
    // Numeric widening: an integer fits a wider one of the same signedness, a
    // signed one of the next width, and any integer fits the double. Narrowing
    // loses values, so the checker makes it a cast rather than an assignment.
    if (a->k == TY_NUMBER && b->k == TY_NUMBER) {
        if (a->bits == 0) return b->bits == 0;
        if (b->bits == 0) return true;
        if (a->bits >= b->bits) return a->bits == b->bits && a->signedInt == b->signedInt;
        if (a->signedInt == b->signedInt) return true;
        return a->bits < b->bits;
    }
    if (a->k == TY_ENUM && b->k == TY_NUMBER) return true;
    if (a->k == TY_CHAR && b->k == TY_STRING) return true;
    if (a->k == TY_PARAM || b->k == TY_PARAM) return true; // unresolvable, accept
    // A tuple is a fixed-length array: each position must fit the element.
    if (a->k == TY_TUPLE && b->k == TY_ARRAY) {
        for (int i = 0; i < a->nelems; i++) {
            if (!ty_is_subtype(a->elems[i], b->elem)) return false;
        }
        return true;
    }
    if (a->k == TY_ARRAY && b->k == TY_TUPLE) {
        for (int i = 0; i < b->nelems; i++) {
            if (!ty_is_subtype(a->elem, b->elems[i])) return false;
        }
        return true;
    }
    if (a->k != b->k) return false;
    switch (a->k) {
        case TY_ARRAY:
        case TY_PROMISE:
            return ty_is_subtype(a->elem, b->elem);
        case TY_TUPLE:
            if (a->nelems != b->nelems) return false;
            for (int i = 0; i < a->nelems; i++) {
                if (!ty_is_subtype(a->elems[i], b->elems[i])) return false;
            }
            return true;
        case TY_FN:
            // JavaScript-style arity tolerance: a function that takes fewer
            // parameters can stand in where one taking more is expected. The
            // extra arguments are simply ignored by the callee.
            if (a->nparams > b->nparams) return false;
            for (int i = 0; i < a->nparams; i++) {
                if (a->params[i] && b->params[i] &&
                    !ty_is_subtype(b->params[i], a->params[i]))
                    return false;
            }
            return ty_is_subtype(a->ret, b->ret);
        case TY_CLASS:
            if (!class_is_subclass(a->cls, b->cls)) return false;
            if (a->ntargs && b->ntargs) {
                if (a->ntargs != b->ntargs) return false;
                for (int i = 0; i < a->ntargs; i++) {
                    if (!ty_same(a->targs[i], b->targs[i])) return false;
                }
            }
            return true;
        case TY_INTERFACE:
            return a->iface == b->iface &&
                   ((a->ntargs == 0 || b->ntargs == 0) || ty_same(a, b));
        case TY_OBJECT:
            for (int i = 0; i < b->nobj; i++) {
                Ty *have = obj_field(a, b->objKeys[i]);
                if (have) {
                    if (!ty_is_subtype(have, b->objVals[i])) return false;
                    continue;
                }
                if (!a->index) return false;
                // An unknown index proves nothing about a concrete member.
                if (a->index->k == TY_UNKNOWN && b->objVals[i]->k != TY_UNKNOWN)
                    return false;
                if (!ty_is_subtype(a->index, b->objVals[i])) return false;
            }
            if (b->index) {
                if (a->index) {
                    if (a->index->k == TY_UNKNOWN && b->index->k != TY_UNKNOWN)
                        return false;
                    if (!ty_is_subtype(a->index, b->index)) return false;
                } else if (a->nobj == 0) {
                    // "Some object": its members are unknown, so the values
                    // still need the run-time check.
                    return false;
                }
                for (int i = 0; i < a->nobj; i++) {
                    if (!ty_is_subtype(a->objVals[i], b->index)) return false;
                }
            }
            return true;
        default:
            return true;
    }
}

// What a numeric type is called: the width and signedness it was declared with,
// or `f64` for the double.
static const char *num_type_name(Ty *t) {
    if (t->bits == 0) return "f64";
    if (t->bits == 8) return t->signedInt ? "i8" : "u8";
    if (t->bits == 16) return t->signedInt ? "i16" : "u16";
    if (t->bits == 32) return t->signedInt ? "i32" : "u32";
    return t->signedInt ? "i64" : "u64";
}

const char *ty_name(Ty *t) {
    switch (t->k) {
        case TY_UNKNOWN: return "unknown";
        case TY_NEVER: return "undefined";
        case TY_NUMBER: return num_type_name(t);
        case TY_CHAR: return "char";
        case TY_STRING: return "string";
        case TY_BOOLEAN: return "boolean";
        case TY_NULL: return "null";
        case TY_UNDEFINED: return "undefined";
        case TY_ARRAY: return "array";
        case TY_TUPLE: {
            Buf b;
            buf_init(&b);
            buf_char(&b, '[');
            for (int i = 0; i < t->nelems; i++) {
                if (i) buf_str(&b, ", ");
                buf_str(&b, ty_name(t->elems[i]));
            }
            buf_char(&b, ']');
            char *out = arena_strdup(b.data ? b.data : "");
            free(b.data);
            return out;
        }
        case TY_ENUM: return t->en->name;
        case TY_FN: return "function";
        case TY_COROUTINE: return "coroutine";
        case TY_CSTRING: return "cstring";
        case TY_PTR: return "ptr";
        case TY_WORD: return "word";
        case TY_BUFFER: return "buffer";
        case TY_PROMISE: return "promise";
        case TY_OBJECT: {
            if (t->nobj == 0 && !t->index) return "object";
            Buf b;
            buf_init(&b);
            if (t->nobj == 0) {
                buf_str(&b, "Record<string, ");
                buf_str(&b, ty_name(t->index));
                buf_char(&b, '>');
                char *out = arena_strdup(b.data);
                free(b.data);
                return out;
            }
            buf_char(&b, '{');
            for (int i = 0; i < t->nobj; i++) {
                if (i) buf_str(&b, ", ");
                buf_str(&b, t->objKeys[i]);
                buf_str(&b, ": ");
                buf_str(&b, ty_name(t->objVals[i]));
            }
            if (t->index) {
                if (t->nobj) buf_str(&b, ", ");
                buf_str(&b, "[key: string]: ");
                buf_str(&b, ty_name(t->index));
            }
            buf_char(&b, '}');
            char *out = arena_strdup(b.data ? b.data : "");
            free(b.data);
            return out;
        }
        case TY_PARAM:
            return t->tp->name;
        case TY_CLASS:
        case TY_INTERFACE: {
            const char *base = t->k == TY_CLASS ? t->cls->name : t->iface->name;
            if (t->ntargs == 0) return base;
            Buf b;
            buf_init(&b);
            buf_str(&b, base);
            buf_char(&b, '<');
            for (int i = 0; i < t->ntargs; i++) {
                if (i) buf_str(&b, ", ");
                buf_str(&b, ty_name(t->targs[i]));
            }
            buf_char(&b, '>');
            char *out = arena_strdup(b.data);
            free(b.data);
            return out;
        }
        case TY_UNION: {
            Buf b;
            buf_init(&b);
            for (int i = 0; i < t->noptions; i++) {
                if (i) buf_str(&b, " | ");
                buf_str(&b, ty_name(t->options[i]));
            }
            char *out = arena_strdup(b.data ? b.data : "");
            free(b.data);
            return out;
        }
    }
    return "unknown";
}

// ---- class relationships -------------------------------------------------

bool class_is_subclass(ClassDecl *c, ClassDecl *base) {
    for (; c; c = c->parent) {
        if (c == base) return true;
    }
    return false;
}

bool class_implements(ClassDecl *c, IfaceDecl *iface) {
    for (; c; c = c->parent) {
        for (int i = 0; i < c->ifaces.len; i++) {
            if (c->ifaces.data[i] == iface) return true;
        }
    }
    return false;
}

// ---- annotations ---------------------------------------------------------

TypeAnn *ann_prim(PrimName name) {
    TypeAnn *ann = (TypeAnn *)arena_alloc(sizeof(TypeAnn));
    memset(ann, 0, sizeof *ann);
    ann->kind = ANN_PRIM;
    ann->as.prim = name;
    return ann;
}

Ty *ann_to_ty(TypeAnn *ann) {
    if (!ann) return T_unknown;
    switch (ann->kind) {
        case ANN_PRIM:
            switch (ann->as.prim) {
                case PRIM_I8: return T_i8;
                case PRIM_U8: return T_u8;
                case PRIM_I16: return T_i16;
                case PRIM_U16: return T_u16;
                case PRIM_I32: return T_i32;
                case PRIM_U32: return T_u32;
                case PRIM_I64: return T_i64;
                case PRIM_U64: return T_u64;
                case PRIM_F64: return T_f64;
                case PRIM_CHAR: return T_char;
                case PRIM_STRING: return T_string;
                case PRIM_BOOLEAN: return T_boolean;
                case PRIM_VOID:
                case PRIM_UNDEFINED: return T_undefined;
                case PRIM_NULL: return T_null;
                case PRIM_CSTRING: return T_cstring;
                case PRIM_PTR: return T_ptr;
                case PRIM_WORD: return T_word;
                case PRIM_BUFFER: return T_buffer;
                default: return T_unknown;
            }
        case ANN_ENUM:
            return ty_enum(ann->as.en.decl);
        case ANN_ARRAY:
            return ty_array(ann_to_ty(ann->as.array.of));
        case ANN_TUPLE: {
            int n = ann->as.tuple.n;
            Ty **elems = n ? (Ty **)arena_alloc(sizeof(Ty *) * (size_t)n) : NULL;
            for (int i = 0; i < n; i++)
                elems[i] = ann_to_ty(ann->as.tuple.elems[i]);
            return ty_tuple(elems, n);
        }
        case ANN_UNION: {
            Ty **options = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)ann->as.uni.n);
            for (int i = 0; i < ann->as.uni.n; i++)
                options[i] = ann_to_ty(ann->as.uni.options[i]);
            return ty_union(options, ann->as.uni.n);
        }
        case ANN_FN: {
            int n = ann->as.fn.nparams;
            Ty **params = n ? (Ty **)arena_alloc(sizeof(Ty *) * (size_t)n) : NULL;
            for (int i = 0; i < n; i++) {
                TypeAnn *p = ann->as.fn.params[i];
                params[i] = p ? ann_to_ty(p) : NULL;
            }
            return ty_fn(params, n, ann_to_ty(ann->as.fn.ret), false, false);
        }
        case ANN_NAMED:
            if (ann->as.named.tparam) return ty_param(ann->as.named.tparam);
            if (ann->as.named.record) {
                Ty *value = ann->as.named.targs.len > 1
                                ? ann_to_ty(ann->as.named.targs.data[1])
                                : T_unknown;
                return ty_record(value);
            }
            if (ann->as.named.cls) {
                int n = ann->as.named.targs.len;
                if (n) {
                    Ty **targs = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)n);
                    for (int i = 0; i < n; i++)
                        targs[i] = ann_to_ty(ann->as.named.targs.data[i]);
                    return ty_class_args(ann->as.named.cls, targs, n);
                }
                return ty_class(ann->as.named.cls);
            }
            if (ann->as.named.iface) {
                int n = ann->as.named.targs.len;
                if (n) {
                    Ty **targs = (Ty **)arena_alloc(sizeof(Ty *) * (size_t)n);
                    for (int i = 0; i < n; i++)
                        targs[i] = ann_to_ty(ann->as.named.targs.data[i]);
                    return ty_interface_args(ann->as.named.iface, targs, n);
                }
                return ty_interface(ann->as.named.iface);
            }
            return T_unknown;
    }
    return T_unknown;
}

static const char *prim_name(PrimName name) {
    switch (name) {
        case PRIM_I8: return "i8";
        case PRIM_U8: return "u8";
        case PRIM_I16: return "i16";
        case PRIM_U16: return "u16";
        case PRIM_I32: return "i32";
        case PRIM_U32: return "u32";
        case PRIM_I64: return "i64";
        case PRIM_U64: return "u64";
        case PRIM_F64: return "f64";
        case PRIM_CHAR: return "char";
        case PRIM_STRING: return "string";
        case PRIM_BOOLEAN: return "boolean";
        case PRIM_ANY: return "any";
        case PRIM_VOID: return "void";
        case PRIM_NULL: return "null";
        case PRIM_UNDEFINED: return "undefined";
        case PRIM_UNKNOWN: return "unknown";
        case PRIM_CSTRING: return "cstring";
        case PRIM_PTR: return "ptr";
        case PRIM_WORD: return "word";
        case PRIM_BUFFER: return "buffer";
    }
    return "unknown";
}

char *ann_to_string(TypeAnn *ann) {
    if (!ann) return arena_strdup("any");
    switch (ann->kind) {
        case ANN_PRIM:
            return arena_strdup(prim_name(ann->as.prim));
        case ANN_ENUM:
            return arena_strdup(ann->as.en.decl->name);
        case ANN_ARRAY:
            return str_fmt("%s[]", ann_to_string(ann->as.array.of));
        case ANN_TUPLE: {
            Buf b;
            buf_init(&b);
            buf_char(&b, '[');
            for (int i = 0; i < ann->as.tuple.n; i++) {
                if (i) buf_str(&b, ", ");
                buf_str(&b, ann_to_string(ann->as.tuple.elems[i]));
            }
            buf_char(&b, ']');
            char *out = arena_strdup(b.data ? b.data : "");
            free(b.data);
            return out;
        }
        case ANN_UNION: {
            Buf b;
            buf_init(&b);
            for (int i = 0; i < ann->as.uni.n; i++) {
                if (i) buf_str(&b, " | ");
                buf_str(&b, ann_to_string(ann->as.uni.options[i]));
            }
            char *out = arena_strdup(b.data ? b.data : "");
            free(b.data);
            return out;
        }
        case ANN_FN: {
            if (ann->as.fn.nparams == 0 && !ann->as.fn.ret)
                return arena_strdup("fn");
            Buf b;
            buf_init(&b);
            buf_char(&b, '(');
            for (int i = 0; i < ann->as.fn.nparams; i++) {
                if (i) buf_str(&b, ", ");
                buf_str(&b, ann_to_string(ann->as.fn.params[i]));
            }
            buf_str(&b, ") => ");
            buf_str(&b, ann_to_string(ann->as.fn.ret));
            char *out = arena_strdup(b.data);
            free(b.data);
            return out;
        }
        case ANN_NAMED: {
            if (ann->as.named.targs.len == 0)
                return arena_strdup(ann->as.named.name);
            Buf b;
            buf_init(&b);
            buf_str(&b, ann->as.named.name);
            buf_char(&b, '<');
            for (int i = 0; i < ann->as.named.targs.len; i++) {
                if (i) buf_str(&b, ", ");
                buf_str(&b, ann_to_string(ann->as.named.targs.data[i]));
            }
            buf_char(&b, '>');
            char *out = arena_strdup(b.data);
            free(b.data);
            return out;
        }
    }
    return arena_strdup("any");
}

bool ann_is_voidish(TypeAnn *ann) {
    return ann->kind == ANN_PRIM &&
           (ann->as.prim == PRIM_ANY || ann->as.prim == PRIM_UNKNOWN ||
            ann->as.prim == PRIM_VOID || ann->as.prim == PRIM_UNDEFINED);
}

enum { MATCH_YES, MATCH_NO, MATCH_MAYBE };

// The named type a numeric or char primitive annotation asks for, or NULL when
// the primitive is not one of those.
static Ty *prim_numeric_ty(PrimName name) {
    switch (name) {
        case PRIM_I8: return T_i8;
        case PRIM_U8: return T_u8;
        case PRIM_I16: return T_i16;
        case PRIM_U16: return T_u16;
        case PRIM_I32: return T_i32;
        case PRIM_U32: return T_u32;
        case PRIM_I64: return T_i64;
        case PRIM_U64: return T_u64;
        case PRIM_F64: return T_f64;
        case PRIM_CHAR: return T_char;
        default: return NULL;
    }
}

static int prim_matches(Ty *ty, PrimName name) {
    if (name == PRIM_ANY || name == PRIM_UNKNOWN) return MATCH_YES;
    // An enum value is a number; the reverse is not true, which is what keeps
    // the enum distinct at the annotation it is checked against.
    if (ty->k == TY_ENUM && (name == PRIM_I64 || name == PRIM_F64))
        return MATCH_MAYBE; // a number of unknown width
    if (ty->k == TY_UNKNOWN || ty->k == TY_PARAM) return MATCH_MAYBE;
    if (ty->k == TY_NEVER) return MATCH_YES;
    if (ty->k == TY_UNION) {
        bool any_no = false, all_yes = true;
        for (int i = 0; i < ty->noptions; i++) {
            int r = prim_matches(ty->options[i], name);
            if (r == MATCH_NO) any_no = true;
            if (r != MATCH_YES) all_yes = false;
        }
        if (!any_no) return MATCH_MAYBE;
        return all_yes ? MATCH_NO : MATCH_MAYBE;
    }
    Ty *named = prim_numeric_ty(name);
    if (named) {
        if (ty->k != TY_NUMBER && ty->k != TY_CHAR) return MATCH_NO;
        if (ty == named) return MATCH_YES;
        if (ty->k == TY_NUMBER && ty_is_subtype(ty, named)) return MATCH_YES;
        // Two numeric types overlap in value, so a narrowing is a runtime range
        // check at the boundary rather than a compile-time refusal.
        if (ty->k == TY_NUMBER && named->k == TY_NUMBER) return MATCH_MAYBE;
        return MATCH_NO;
    }
    if (name == PRIM_STRING && ty->k == TY_CHAR) return MATCH_YES;
    TyKind want;
    switch (name) {
        case PRIM_STRING: want = TY_STRING; break;
        case PRIM_BOOLEAN: want = TY_BOOLEAN; break;
        case PRIM_NULL: want = TY_NULL; break;
        case PRIM_VOID:
        case PRIM_UNDEFINED: want = TY_UNDEFINED; break;
        case PRIM_CSTRING: want = TY_CSTRING; break;
        case PRIM_PTR: want = TY_PTR; break;
        case PRIM_WORD: want = TY_WORD; break;
        case PRIM_BUFFER: want = TY_BUFFER; break;
        default: return MATCH_YES;
    }
    return ty->k == want ? MATCH_YES : MATCH_NO;
}

// Does an object literal's shape satisfy every member of an interface?
// Methods are compared as function types, properties by subtype.
static bool obj_satisfies_iface(Ty *obj, IfaceDecl *iface) {
    for (int i = 0; i < iface->members.len; i++) {
        IfaceMember *want = iface->members.data[i];
        Ty *have = obj_field(obj, want->name);
        // An index signature supplies any member name.
        if (!have) have = obj->index;
        if (!have) {
            if (want->optional) continue;
            return false;
        }
        if (want->isMethod) {
            // A callback with fewer parameters satisfies a method type with
            // more: the missing ones are simply never read.
            if (have->k != TY_FN || have->nparams > want->params.len) return false;
            for (int j = 0; j < have->nparams; j++) {
                Ty *need = ann_to_ty(want->params.data[j]->ann);
                if (have->params[j] && !ty_is_subtype(need, have->params[j]))
                    return false;
            }
            if (want->ret && !ty_is_subtype(have->ret, ann_to_ty(want->ret)))
                return false;
        } else if (!ty_is_subtype(have, ann_to_ty(want->ann))) {
            return false;
        }
    }
    return true;
}

// Can every value of static type `ty` satisfy the annotation?
// Is this annotation the word `void`? Not `undefined`, which is a value type
// and compares strictly: `void` says the value is dropped at the call site.
static bool ann_return_void(TypeAnn *ann) {
    return ann && ann->kind == ANN_PRIM && ann->as.prim == PRIM_VOID;
}

bool ann_is_subtype(Ty *ty, TypeAnn *ann) {
    if (!ann) return true;
    if (ann->kind == ANN_PRIM) return prim_matches(ty, ann->as.prim) == MATCH_YES;
    // A type parameter has no runtime representation: nothing to check.
    if (ann->kind == ANN_NAMED && ann->as.named.tparam) return true;
    // An alias is exactly what it names.
    if (ann->kind == ANN_NAMED && ann->as.named.aliasTy)
        return ty_is_subtype(ty, ann->as.named.aliasTy);
    if (ty->k == TY_UNKNOWN) return false;
    if (ty->k == TY_NEVER) return true;
    if (ty->k == TY_UNION) {
        for (int i = 0; i < ty->noptions; i++) {
            if (!ann_is_subtype(ty->options[i], ann)) return false;
        }
        return true;
    }
    if (ann->kind == ANN_UNION) {
        for (int i = 0; i < ann->as.uni.n; i++) {
            if (ann_is_subtype(ty, ann->as.uni.options[i])) return true;
        }
        return false;
    }
    // Only an enum value satisfies an enum annotation. A plain number is the
    // case the type exists to reject.
    if (ann->kind == ANN_ENUM) return ty->k == TY_ENUM;
    if (ann->kind == ANN_ARRAY) {
        if (ty->k == TY_ARRAY) return ann_is_subtype(ty->elem, ann->as.array.of);
        if (ty->k == TY_TUPLE) {
            for (int i = 0; i < ty->nelems; i++) {
                if (!ann_is_subtype(ty->elems[i], ann->as.array.of)) return false;
            }
            return true;
        }
        return false;
    }
    if (ann->kind == ANN_TUPLE) {
        if (ty->k == TY_TUPLE) {
            if (ty->nelems != ann->as.tuple.n) return false;
            for (int i = 0; i < ty->nelems; i++) {
                if (!ann_is_subtype(ty->elems[i], ann->as.tuple.elems[i])) return false;
            }
            return true;
        }
        // An array's length is not part of its type, so a `number[]` cannot be
        // shown to be a `[number, number]`: it may hold two elements or none,
        // and the element type says nothing about how many. A tuple *literal*
        // satisfies a tuple annotation by way of check_array_literal, which
        // counts its elements; there is no other array-shaped value that can.
        return false;
    }
    if (ann->kind == ANN_NAMED) {
        if (ann->as.named.record) {
            // A Record is a plain object map at run time: every field it has
            // must fit the index value type. A bare "some object" still needs
            // the run-time check, since its members are unknown here.
            if (ty->k != TY_OBJECT) return false;
            TypeAnn *value =
                ann->as.named.targs.len > 1 ? ann->as.named.targs.data[1] : NULL;
            if (!value) return true;
            if (ty->index) return ann_is_subtype(ty->index, value);
            for (int i = 0; i < ty->nobj; i++) {
                if (!ann_is_subtype(ty->objVals[i], value)) return false;
            }
            return ty->nobj > 0;
        }
        if (ann->as.named.cls) {
            return ty->k == TY_CLASS &&
                   class_is_subclass(ty->cls, ann->as.named.cls);
        }
        if (ann->as.named.iface) {
            if (ty->k == TY_CLASS) return class_implements(ty->cls, ann->as.named.iface);
            if (ty->k == TY_INTERFACE) return ty->iface == ann->as.named.iface;
            // An object literal satisfies an interface structurally; its
            // members are looked up by name at run time, which a map supports.
            if (ty->k == TY_OBJECT) return obj_satisfies_iface(ty, ann->as.named.iface);
            return false;
        }
        return false;
    }
    // function annotation
    if (ty->k != TY_FN) return false;
    if (ann->as.fn.nparams == 0 && !ann->as.fn.ret) return true;
    // A callback may declare fewer parameters than the type expects.
    if (ty->nparams > ann->as.fn.nparams) return false;
    for (int i = 0; i < ty->nparams; i++) {
        TypeAnn *want = ann->as.fn.params[i];
        Ty *have = ty->params[i];
        if (want && have && !ann_is_subtype(have, want)) return false;
        if (want && !have) return false;
    }
    // A `void` return discards whatever the function produces, so a function
    // that returns something satisfies it: `(n) => n * 2` is a
    // `(n: number) => void`. `undefined` spelled out is a value type and keeps
    // the strict comparison, which is the difference between the two words --
    // and the two spellings are one `Ty` (both are `T_undefined` in
    // `ann_to_ty`), so this distinction lives entirely in the annotation.
    if (ann->as.fn.ret && !ann_return_void(ann->as.fn.ret) &&
        !ann_is_subtype(ty->ret, ann->as.fn.ret))
        return false;
    return true;
}

// Is it provable that no value of static type `ty` can satisfy the annotation?
// Whether no value can be both `a` and `b`. Only the cases the checker can
// prove are answered; anything structural and different stays "maybe".
static bool ty_disjoint(Ty *a, Ty *b) {
    if (!a || !b) return false;
    if (a->k == TY_UNKNOWN || b->k == TY_UNKNOWN || a->k == TY_NEVER ||
        b->k == TY_NEVER || a->k == TY_PARAM || b->k == TY_PARAM)
        return false;
    if (a->k == TY_UNION) {
        for (int i = 0; i < a->noptions; i++)
            if (!ty_disjoint(a->options[i], b)) return false;
        return true;
    }
    if (b->k == TY_UNION) {
        for (int i = 0; i < b->noptions; i++)
            if (!ty_disjoint(a, b->options[i])) return false;
        return true;
    }
    if (a->k == TY_ENUM && b->k == TY_NUMBER) return false;
    if (a->k == TY_ENUM && b->k == TY_ENUM) return a->en != b->en;
    if (a->k != b->k) {
        // Primitives never overlap; structures might.
        bool ap = a->k == TY_NUMBER || a->k == TY_STRING || a->k == TY_BOOLEAN ||
                  a->k == TY_NULL || a->k == TY_UNDEFINED;
        bool bp = b->k == TY_NUMBER || b->k == TY_STRING || b->k == TY_BOOLEAN ||
                  b->k == TY_NULL || b->k == TY_UNDEFINED;
        return ap && bp;
    }
    return false;
}


// Whether a value of this type may be a number: the numeric widths, a union
// whose every option is one, and the unconstrained types the checker cannot
// pin down. A char is not a number, so it answers no.
bool ty_is_numeric(Ty *ty) {
    if (!ty) return true;
    if (ty->k == TY_UNKNOWN || ty->k == TY_NEVER || ty->k == TY_NUMBER) return true;
    if (ty->k == TY_UNION) {
        for (int i = 0; i < ty->noptions; i++)
            if (!ty_is_numeric(ty->options[i])) return false;
        return true;
    }
    return false;
}

bool ann_is_disjoint(Ty *ty, TypeAnn *ann) {
    if (!ann) return false;
    if (ann->kind == ANN_NAMED && ann->as.named.tparam) return false;
    // An alias is exactly what it names.
    if (ann->kind == ANN_NAMED && ann->as.named.aliasTy)
        return ty_disjoint(ty, ann->as.named.aliasTy);
    if (ty->k == TY_UNKNOWN || ty->k == TY_NEVER) return false;
    if (ty->k == TY_UNION) {
        for (int i = 0; i < ty->noptions; i++) {
            if (!ann_is_disjoint(ty->options[i], ann)) return false;
        }
        return true;
    }
    if (ann->kind == ANN_UNION) {
        for (int i = 0; i < ann->as.uni.n; i++) {
            if (!ann_is_disjoint(ty, ann->as.uni.options[i])) return false;
        }
        return true;
    }
    if (ann->kind == ANN_PRIM) return prim_matches(ty, ann->as.prim) == MATCH_NO;
    // Nothing but an enum value is that enum, so any other known type is a
    // mistake worth reporting where it is written.
    if (ann->kind == ANN_ENUM) return ty->k != TY_ENUM;
    if (ann->kind == ANN_ARRAY) {
        if (ty->k == TY_TUPLE) return false;
        if (ty->k != TY_ARRAY) return true;
        return ann_is_disjoint(ty->elem, ann->as.array.of);
    }
    if (ann->kind == ANN_TUPLE) {
        if (ty->k == TY_TUPLE) {
            if (ty->nelems != ann->as.tuple.n) return true;
            for (int i = 0; i < ty->nelems; i++) {
                if (ann_is_disjoint(ty->elems[i], ann->as.tuple.elems[i])) return true;
            }
            return false;
        }
        if (ty->k == TY_ARRAY) {
            for (int i = 0; i < ann->as.tuple.n; i++) {
                if (ann_is_disjoint(ty->elem, ann->as.tuple.elems[i])) return true;
            }
            return false;
        }
        return true;
    }
    if (ann->kind == ANN_NAMED) {
        if (ann->as.named.record) {
            switch (ty->k) {
                case TY_NUMBER:
                case TY_STRING:
                case TY_BOOLEAN:
                case TY_NULL:
                case TY_UNDEFINED:
                case TY_ARRAY:
                case TY_FN:
                case TY_COROUTINE:
                case TY_PROMISE:
                    return true;
                default:
                    return false;
            }
        }
        if (ann->as.named.cls) {
            if (ty->k == TY_CLASS) {
                ClassDecl *want = ann->as.named.cls;
                return !class_is_subclass(ty->cls, want) &&
                       !class_is_subclass(want, ty->cls);
            }
            // An interface-typed value might still be an instance of the class.
            if (ty->k == TY_INTERFACE) return false;
            return true;
        }
        if (ann->as.named.iface) {
            // A subclass may implement the interface, so this is never provable.
            if (ty->k == TY_CLASS || ty->k == TY_INTERFACE) return false;
            return true;
        }
        return false;
    }
    // function annotation
    if (ty->k != TY_FN) return true;
    if (ann->as.fn.nparams == 0 && !ann->as.fn.ret) return false;
    // Fewer parameters is fine: the extra expected ones are ignored.
    if (ty->nparams > ann->as.fn.nparams) return true;
    for (int i = 0; i < ty->nparams; i++) {
        TypeAnn *want = ann->as.fn.params[i];
        Ty *have = ty->params[i];
        if (want && have && ann_is_disjoint(have, want)) return true;
    }
    // A `void` return discards the value, so a function returning something is
    // not *provably* wrong here either -- otherwise a callback that returns a
    // number is rejected as a type error rather than accepted.
    if (ann->as.fn.ret && !ann_return_void(ann->as.fn.ret) &&
        ann_is_disjoint(ty->ret, ann->as.fn.ret))
        return true;
    return false;
}

// ---- annotation table for the runtime ------------------------------------

void ann_table_init(AnnTable *t) {
    t->nodes.len = 0;
    t->params.len = 0;
    strmap_init(&t->index);
}

void ann_table_free(AnnTable *t) {
    free(t->index.keys);
    free(t->index.vals);
    strmap_init(&t->index);
}

static int prim_code(PrimName name) {
    switch (name) {
        case PRIM_I8: return A_I8;
        case PRIM_U8: return A_U8;
        case PRIM_I16: return A_I16;
        case PRIM_U16: return A_U16;
        case PRIM_I32: return A_I32;
        case PRIM_U32: return A_U32;
        case PRIM_I64: return A_I64;
        case PRIM_U64: return A_U64;
        case PRIM_F64: return A_NUMBER;
        case PRIM_CHAR: return A_CHAR;
        case PRIM_STRING: return A_STRING;
        case PRIM_BOOLEAN: return A_BOOLEAN;
        case PRIM_VOID: return A_VOID;
        case PRIM_NULL: return A_NULL;
        case PRIM_UNDEFINED: return A_UNDEFINED;
        case PRIM_CSTRING: return A_CSTRING;
        case PRIM_PTR: return A_PTR;
        case PRIM_WORD: return A_WORD;
        case PRIM_BUFFER: return A_BUFFER;
        default: return A_ANY;
    }
}

// Index into tandem_anns; -1 means "anything".
int ann_table_intern(AnnTable *t, TypeAnn *ann) {
    if (!ann) return -1;
    if (ann->kind == ANN_PRIM &&
        (ann->as.prim == PRIM_ANY || ann->as.prim == PRIM_UNKNOWN))
        return -1;
    // Type parameters are erased: there is nothing to check at run time.
    if (ann->kind == ANN_NAMED && ann->as.named.tparam) return -1;
    // A `type` alias interns as what it names, so a run-time check through an
    // alias is the check that was written out.
    if (ann->kind == ANN_NAMED && ann->as.named.alias &&
        ann->as.named.targs.len == 0)
        return ann_table_intern(t, ann->as.named.alias->ann);
    char *key = ann_to_string(ann);
    int hit = strmap_get(&t->index, key);
    if (hit >= 0) return hit;
    AnnNode node = {0, 0, 0, 0};
    switch (ann->kind) {
        case ANN_PRIM:
            node.kind = prim_code(ann->as.prim);
            break;
        case ANN_ENUM:
            // A run-time check can only prove the value is a number; which
            // members exist is a compile-time fact.
            node.kind = A_NUMBER;
            break;
        case ANN_ARRAY:
            node.kind = A_ARRAY;
            node.a = ann_table_intern(t, ann->as.array.of);
            break;
        case ANN_TUPLE: {
            // At run time a tuple is just an array; each element is checked
            // against the union of the tuple's positions.
            TypeAnn uni;
            memset(&uni, 0, sizeof uni);
            uni.kind = ANN_UNION;
            uni.as.uni.options = ann->as.tuple.elems;
            uni.as.uni.n = ann->as.tuple.n;
            node.kind = A_ARRAY;
            node.a = ann->as.tuple.n ? ann_table_intern(t, &uni) : -1;
            break;
        }
        case ANN_UNION: {
            // Options are stored as a contiguous block of index references.
            // Reserve the block first: interning an option may append nodes of
            // its own, which would otherwise land inside the block.
            int first = t->nodes.len;
            for (int i = 0; i < ann->as.uni.n; i++) {
                AnnNode ref = {0, 0, 0, 0};
                vec_push(t->nodes, ref);
            }
            for (int i = 0; i < ann->as.uni.n; i++) {
                int idx = ann_table_intern(t, ann->as.uni.options[i]);
                t->nodes.data[first + i].a = idx;
            }
            node.kind = A_UNION;
            node.a = first;
            node.b = ann->as.uni.n;
            break;
        }
        case ANN_FN: {
            int offset = t->params.len;
            for (int i = 0; i < ann->as.fn.nparams; i++) {
                int idx = ann_table_intern(t, ann->as.fn.params[i]);
                vec_push(t->params, idx);
            }
            node.kind = A_FN;
            node.a = offset;
            node.b = ann->as.fn.nparams;
            node.pad = ann->as.fn.ret ? ann_table_intern(t, ann->as.fn.ret) : -1;
            break;
        }
        case ANN_NAMED:
            if (ann->as.named.record) {
                node.kind = A_OBJECT;
                node.a = ann->as.named.targs.len > 1
                             ? ann_table_intern(t, ann->as.named.targs.data[1])
                             : -1;
            } else if (ann->as.named.cls) {
                node.kind = A_CLASS;
                node.a = ann->as.named.cls->classId;
            } else if (ann->as.named.iface) {
                node.kind = A_INTERFACE;
                node.a = ann->as.named.iface->id;
            } else {
                return -1;
            }
            break;
    }
    int at = t->nodes.len;
    vec_push(t->nodes, node);
    strmap_put(&t->index, key, at);
    return at;
}

// ---- C types -------------------------------------------------------------

const char *ctype_name(CType *t) {
    switch (t->k) {
        case CT_VOID: return "void";
        case CT_BOOL: return "bool";
        case CT_I8: return "i8";
        case CT_U8: return "u8";
        case CT_I16: return "i16";
        case CT_U16: return "u16";
        case CT_I32: return "i32";
        case CT_U32: return "u32";
        case CT_I64: return "i64";
        case CT_U64: return "u64";
        case CT_F32: return "f32";
        case CT_F64: return "f64";
        case CT_CSTRING: return "cstring";
        case CT_PTR: return "ptr";
    }
    return "void";
}

Ty *ctype_tandem_ty(CType *t) {
    switch (t->k) {
        case CT_VOID: return T_undefined;
        case CT_BOOL: return T_boolean;
        case CT_CSTRING: return T_cstring;
        case CT_PTR: return T_ptr;
        case CT_I8: return T_i8;
        case CT_U8: return T_u8;
        case CT_I16: return T_i16;
        case CT_U16: return T_u16;
        case CT_I32: return T_i32;
        case CT_U32: return T_u32;
        case CT_I64: return T_i64;
        case CT_U64: return T_u64;
        default: return T_f64;
    }
}
