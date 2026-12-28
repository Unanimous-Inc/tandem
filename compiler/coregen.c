// no-std core code generation.
//
// A program that declares the core tier is compiled without the Tandem runtime:
// no collector, no strings, no arrays, no host objects, and no runtime objects
// on the clang command line. The module this file emits is the whole program;
// its entry point is the C main, and `fn main(): i64` (when present) supplies
// the process's exit status.
//
// Values here are ordinary machine values (i64 for every integer width, double
// for f64, i1 for bool). That is a different representation from the boxed
// NaN-tagged Value the full runtime uses, and that is the point: core has no
// heap and no runtime to agree with.

#include "ast.h"
#include "builtins.h"

typedef enum { CORE_I64, CORE_F64, CORE_BOOL, CORE_VOID } CoreTy;

typedef struct {
    int symId;
    char *slot; // local: alloca name; global: @g<id>
    CoreTy ty;
    bool global;
} CoreBinding;

typedef struct {
    Buf entry;
    Buf body;
    int tmp;
    int lbl;
    CoreBinding *locals;
    int nlocals, caplocals;
    CoreBinding *globals;
    int nglobals, capglobals;
    CoreTy retTy;
    bool terminated;
    char **break_lbl;
    char **cont_lbl;
    int nloops, caploops;
    int tier;
    bool uses_io;
    Module *mod;
} CG;

typedef struct {
    char *v;
    CoreTy ty;
} Val;

static const char *tier_name(int t) {
    return t == TIER_CORE ? "core" : t == TIER_ALLOC ? "alloc" : "std";
}

static const char *ll_ty(CoreTy t) {
    switch (t) {
        case CORE_I64: return "i64";
        case CORE_F64: return "double";
        case CORE_BOOL: return "i1";
        case CORE_VOID: return "void";
    }
    return "i64";
}

static void tier_error(CG *g, Node *at, int need, const char *what) {
    compile_error(at ? at->line : 0, at ? at->col : 0,
                  "%s needs the %s tier, and this program links only the %s tier "
                  "(no-std); add #![tier = \"%s\"] or build without --no-std",
                  what, tier_name(need), tier_name(g->tier), tier_name(need));
}

static bool core_lookup_ty(Ty *t, CoreTy *out) {
    if (!t) return false;
    if (t->k == TY_BOOLEAN) {
        *out = CORE_BOOL;
        return true;
    }
    if (t->k == TY_NUMBER) {
        *out = t->bits == 0 ? CORE_F64 : CORE_I64;
        return true;
    }
    if (t->k == TY_NEVER) {
        *out = CORE_VOID;
        return true;
    }
    return false;
}

static int ty_tier(Ty *t) {
    if (!t) return TIER_ALLOC;
    switch (t->k) {
        case TY_STRING:
        case TY_ARRAY:
        case TY_TUPLE:
        case TY_OBJECT:
        case TY_CLASS:
        case TY_INTERFACE:
        case TY_ENUM:
        case TY_FN:
        case TY_COROUTINE:
        case TY_PROMISE:
        case TY_PARAM:
            return TIER_ALLOC;
        case TY_CSTRING:
        case TY_PTR:
            return TIER_STD;
        default:
            return TIER_ALLOC;
    }
}

static CoreTy need_ty(CG *g, Ty *t, Node *at, const char *what) {
    CoreTy ct;
    if (core_lookup_ty(t, &ct)) return ct;
    char *msg = str_fmt("%s ('%s')", what, t ? ty_name(t) : "unknown");
    tier_error(g, at, ty_tier(t), msg);
    return CORE_I64;
}

static CoreTy type_of(CG *g, Node *n, const char *what) {
    return need_ty(g, n->t, n, what);
}

static char *fresh(CG *g) { return str_fmt("%%t%d", g->tmp++); }

static char *fresh_label(CG *g) { return str_fmt("L%d", g->lbl++); }

static void line(CG *g, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(&g->body, fmt, ap);
    va_end(ap);
    buf_str(&g->body, "\n");
}

static CoreBinding *local_find(CG *g, int id) {
    for (int i = g->nlocals - 1; i >= 0; i--)
        if (g->locals[i].symId == id) return &g->locals[i];
    return NULL;
}

static CoreBinding *global_find(CG *g, int id) {
    for (int i = 0; i < g->nglobals; i++)
        if (g->globals[i].symId == id) return &g->globals[i];
    return NULL;
}

static void local_add(CG *g, int id, char *slot, CoreTy ty) {
    if (g->nlocals == g->caplocals) {
        int old = g->caplocals;
        g->caplocals = old ? old * 2 : 16;
        g->locals = (CoreBinding *)realloc(g->locals, (size_t)g->caplocals * sizeof(CoreBinding));
    }
    g->locals[g->nlocals++] = (CoreBinding){id, slot, ty, false};
}

static void global_add(CG *g, int id, CoreTy ty) {
    if (g->nglobals == g->capglobals) {
        int old = g->capglobals;
        g->capglobals = old ? old * 2 : 16;
        g->globals = (CoreBinding *)realloc(g->globals, (size_t)g->capglobals * sizeof(CoreBinding));
    }
    char *slot = str_fmt("@g%d", id);
    g->globals[g->nglobals++] = (CoreBinding){id, slot, ty, true};
}

static char *coerce(CG *g, char *v, CoreTy from, CoreTy to) {
    if (from == to) return v;
    const char *t = fresh(g);
    if (from == CORE_BOOL && to == CORE_I64) {
        line(g, "  %s = zext i1 %s to i64", t, v);
        return (char *)t;
    }
    if (from == CORE_BOOL && to == CORE_F64) {
        char *z = coerce(g, v, CORE_BOOL, CORE_I64);
        return coerce(g, z, CORE_I64, CORE_F64);
    }
    if (from == CORE_I64 && to == CORE_F64) {
        line(g, "  %s = sitofp i64 %s to double", t, v);
        return (char *)t;
    }
    if (from == CORE_F64 && to == CORE_I64) {
        line(g, "  %s = fptosi double %s to i64", t, v);
        return (char *)t;
    }
    if (from == CORE_I64 && to == CORE_BOOL) {
        line(g, "  %s = icmp ne i64 %s, 0", t, v);
        return (char *)t;
    }
    if (from == CORE_F64 && to == CORE_BOOL) {
        line(g, "  %s = fcmp one double %s, 0.0", t, v);
        return (char *)t;
    }
    fatal_error("no core conversion from %s to %s", ll_ty(from), ll_ty(to));
    return v;
}

static Val val(char *v, CoreTy ty) {
    Val r = {v, ty};
    return r;
}

static Val as_bool(CG *g, Val v) {
    return val(coerce(g, v.v, v.ty, CORE_BOOL), CORE_BOOL);
}

static Val as_ty(CG *g, Val v, CoreTy to) {
    return val(coerce(g, v.v, v.ty, to), to);
}

static char *load_binding(CG *g, CoreBinding *b) {
    char *t = fresh(g);
    line(g, "  %s = load %s, ptr %s, align 8", t, ll_ty(b->ty), b->slot);
    return t;
}

static void store_binding(CG *g, CoreBinding *b, char *v) {
    line(g, "  store %s %s, ptr %s, align 8", ll_ty(b->ty), v, b->slot);
}

static char *double_bits(double d) {
    uint64_t bits = 0;
    memcpy(&bits, &d, sizeof bits);
    return str_fmt("0x%016llX", (unsigned long long)bits);
}

static const BuiltinInfo *builtin_by_id(int id) {
    for (int i = 0; i < N_BUILTINS; i++)
        if (BUILTINS[i].id == id) return &BUILTINS[i];
    return NULL;
}

static int builtin_tier(int id) {
    switch (id) {
        case B_PRINT:
        case B_PRINTLN:
        case B_DELAY:
        case B_SETTIMEOUT:
        case B_SETINTERVAL:
        case B_CLEARTIMEOUT:
        case B_CLEARINTERVAL:
        case B_REGEXP:
        case B_REGEXP_ESCAPE:
        case B_CSTR:
        case B_CSTR_FREE:
        case B_CSTR_TEXT:
        case B_ENCODEURI:
        case B_ENCODEURICOMPONENT:
        case B_DECODEURI:
        case B_DECODEURICOMPONENT:
            return TIER_STD;
        case B_READBYTE:
        case B_WRITEBYTE:
            return TIER_CORE;
        default:
            return TIER_ALLOC;
    }
}

static void refuse_builtin(CG *g, Node *n, int id) {
    const BuiltinInfo *b = builtin_by_id(id);
    const char *name = b ? b->name : "this builtin";
    if (builtin_tier(id) > g->tier) tier_error(g, n, builtin_tier(id), name);
    compile_error(n->line, n->col, "'%s' is not available in the core tier; move this module to the alloc tier with '#![tier = \"alloc\"]'", name);
}

static Val emit_expr(CG *g, Node *n);
static bool emit_stmt(CG *g, Node *n);

static CoreTy fn_ret_ty(CG *g, FnNode *fn) {
    Ty *t = fn->ret ? ann_to_ty(fn->ret) : NULL;
    if (!t && fn->info) t = fn->info->retTy;
    if (fn->ret && fn->ret->kind == ANN_PRIM && fn->ret->as.prim == PRIM_VOID)
        return CORE_VOID;
    return need_ty(g, t, (Node *)NULL, "a function's return type");
}

static CoreTy param_ty(CG *g, Param *p) {
    Ty *t = p->ann ? ann_to_ty(p->ann) : (p->sym ? p->sym->ty : NULL);
    if (!t) compile_error(p->line, p->col, "a core parameter needs a scalar type; annotate it with a scalar type such as i64 or f64");
    return need_ty(g, t, (Node *)NULL, "a parameter's type");
}

static void fn_symbol(FnNode *fn, char *buf, size_t cap) {
    snprintf(buf, cap, "t_fn_%d", fn->info ? fn->info->id : fn->line);
}

static Val emit_call(CG *g, Node *n) {
    NodeVec *args = &n->as.call.args;
    if (n->as.call.builtinId == B_READBYTE || n->as.call.builtinId == B_WRITEBYTE) {
        bool write = n->as.call.builtinId == B_WRITEBYTE;
        if (args->len != (write ? 1 : 0))
            compile_error(n->line, n->col, "%s takes %d argument%s", write ? "writeByte" : "readByte",
                          write ? 1 : 0, write ? "" : "s");
        g->uses_io = true;
        char *t = fresh(g);
        if (write) {
            Val a = as_ty(g, emit_expr(g, args->data[0]), CORE_I64);
            line(g, "  %s = call i64 @t_core_write_byte(i64 %s)", t, a.v);
        } else {
            line(g, "  %s = call i64 @t_core_read_byte()", t);
        }
        return val(t, CORE_I64);
    }
    FnNode *target = n->as.call.target;
    if (!target && n->as.call.callee && n->as.call.callee->kind == N_NAME) {
        Sym *s = n->as.call.callee->as.name.sym;
        if (s && (s->kind == SYM_FN || s->constFn)) target = s->fn ? s->fn : s->constFn;
    }
    if (n->as.call.builtinId) refuse_builtin(g, n, n->as.call.builtinId);
    if (!target && n->as.call.callee && n->as.call.callee->kind == N_NAME) {
        Sym *s = n->as.call.callee->as.name.sym;
        if (s && s->kind == SYM_HOST)
            tier_error(g, n, TIER_STD, s->hostName ? s->hostName : s->name);
        if (s && s->kind == SYM_BUILTIN) refuse_builtin(g, n, s->builtinId);
    }
    if (!target && n->as.call.callee && n->as.call.callee->kind == N_MEMBER) {
        Node *m = n->as.call.callee;
        Ty *recv = m->as.member.object ? m->as.member.object->t : NULL;
        if (recv && (recv->k == TY_STRING || recv->k == TY_ARRAY || recv->k == TY_OBJECT ||
                     recv->k == TY_CLASS || recv->k == TY_INTERFACE || recv->k == TY_TUPLE))
            tier_error(g, n, TIER_ALLOC, str_fmt("'%s'", m->as.member.prop));
        if (recv && recv->k == TY_NUMBER)
            tier_error(g, n, TIER_ALLOC, str_fmt("'%s'", m->as.member.prop));
        tier_error(g, n, TIER_STD, str_fmt("'%s'", m->as.member.prop));
    }
    if (!target) {
        if (n->as.call.callee && n->as.call.callee->kind == N_NAME) {
            Sym *s = n->as.call.callee->as.name.sym;
            if (s && s->kind == SYM_FN) target = s->fn;
        }
        if (!target) tier_error(g, n, TIER_ALLOC, "a call through a value");
    }
    if (target->params.len != args->len)
        compile_error(n->line, n->col,
                      "the core tier needs every parameter passed explicitly to '%s' "
                      "(default and rest parameters need the alloc tier); pass every "
                      "parameter explicitly, or move this module to the alloc tier",
                      target->name);
    int argc = args->len;
    char **vals = argc ? (char **)calloc((size_t)argc, sizeof(char *)) : NULL;
    CoreTy *tys = argc ? (CoreTy *)calloc((size_t)argc, sizeof(CoreTy)) : NULL;
    for (int i = 0; i < argc; i++) {
        Param *p = target->params.data[i];
        CoreTy want = param_ty(g, p);
        Val av = emit_expr(g, args->data[i]);
        if (av.ty == CORE_VOID) compile_error(args->data[i]->line, args->data[i]->col,
                                            "a void expression cannot be an argument; call it as a statement, or return a value");
        av = as_ty(g, av, want);
        vals[i] = av.v;
        tys[i] = want;
    }
    (void)tys;
    CoreTy ret = fn_ret_ty(g, target);
    char fn_name[64];
    fn_symbol(target, fn_name, sizeof fn_name);
    Buf argbuf;
    buf_init(&argbuf);
    for (int i = 0; i < argc; i++) {
        Param *p = target->params.data[i];
        CoreTy want = param_ty(g, p);
        if (i) buf_str(&argbuf, ", ");
        buf_printf(&argbuf, "%s %s", ll_ty(want), vals[i]);
    }
    if (ret == CORE_VOID) {
        line(g, "  call void @%s(%s)", fn_name, argbuf.data ? argbuf.data : "");
        free(argbuf.data);
        free(vals);
        free(tys);
        return val("", CORE_VOID);
    }
    char *t = fresh(g);
    line(g, "  %s = call %s @%s(%s)", t, ll_ty(ret), fn_name, argbuf.data ? argbuf.data : "");
    free(argbuf.data);
    free(vals);
    free(tys);
    return val(t, ret);
}

static void assign_binding(CG *g, CoreBinding *b, Val v) {
    if (v.ty == CORE_VOID) fatal_error("cannot assign a void value");
    v = as_ty(g, v, b->ty);
    store_binding(g, b, v.v);
}

static char *target_slot(CG *g, Node *n, CoreBinding **out) {
    if (n->kind != N_NAME) {
        tier_error(g, n, TIER_ALLOC, "this assignment target");
        return NULL;
    }
    Sym *s = n->as.name.sym;
    if (!s) fatal_error("coregen: unresolved assignment target");
    CoreBinding *b = local_find(g, s->id);
    if (!b) b = global_find(g, s->id);
    if (!b) fatal_error("coregen: no storage for '%s'", s->name);
    *out = b;
    return b->slot;
}

static Val emit_lvalue_assign(CG *g, Node *target, Val value) {
    CoreBinding *b = NULL;
    target_slot(g, target, &b);
    assign_binding(g, b, value);
    return as_ty(g, value, b->ty);
}

static Val emit_expr(CG *g, Node *n) {
    switch (n->kind) {
        case N_NUM: {
            CoreTy ty = CORE_F64;
            if (n->t) {
                CoreTy ct;
                if (core_lookup_ty(n->t, &ct) && (ct == CORE_I64 || ct == CORE_F64)) ty = ct;
            } else if (!n->as.num.frac) {
                ty = CORE_I64;
            }
            if (ty == CORE_I64) {
                long long iv = (long long)n->as.num.value;
                return val(str_fmt("%lld", iv), CORE_I64);
            }
            return val(double_bits(n->as.num.value), CORE_F64);
        }
        case N_BOOL:
            return val(n->as.boolean.value ? "true" : "false", CORE_BOOL);
        case N_NAME: {
            Sym *s = n->as.name.sym;
            if (!s) fatal_error("coregen: unresolved name");
            if (s->kind == SYM_FN || s->kind == SYM_CLASS || s->kind == SYM_MODULE ||
                s->kind == SYM_INTERFACE || s->kind == SYM_ALIAS)
                tier_error(g, n, TIER_ALLOC, str_fmt("'%s' as a value", s->name));
            if (s->kind == SYM_HOST)
                tier_error(g, n, TIER_STD, s->hostName ? s->hostName : s->name);
            if (s->kind == SYM_BUILTIN) refuse_builtin(g, n, s->builtinId);
            CoreBinding *b = local_find(g, s->id);
            if (!b) b = global_find(g, s->id);
            if (!b) {
                if (s->constValue) {
                    // A folded constant with no storage.
                    if (s->constValue->k == CV_NUM) {
                        if (s->constValue->num == (double)(long long)s->constValue->num &&
                            s->ty && s->ty->k == TY_NUMBER && s->ty->bits > 0)
                            return val(str_fmt("%lld", (long long)s->constValue->num), CORE_I64);
                        return val(double_bits(s->constValue->num), CORE_F64);
                    }
                    if (s->constValue->k == CV_BOOL)
                        return val(s->constValue->boolean ? "true" : "false", CORE_BOOL);
                }
                compile_error(n->line, n->col, "'%s' has no core storage; give it a scalar type, or move this module to the alloc tier", s->name);
            }
            return val(load_binding(g, b), b->ty);
        }
        case N_STR:
        case N_TEMPLATE:
            tier_error(g, n, TIER_ALLOC, "a string");
            break;
        case N_ARRAY:
            tier_error(g, n, TIER_ALLOC, "an array literal");
            break;
        case N_OBJECT:
            tier_error(g, n, TIER_ALLOC, "an object literal");
            break;
        case N_FN:
            tier_error(g, n, TIER_ALLOC, "a function value");
            break;
        case N_NEW:
            tier_error(g, n, n->as.newExpr.builtinId ? TIER_ALLOC : TIER_ALLOC,
                       "'new'");
            break;
        case N_NULL:
        case N_UNDEF:
            tier_error(g, n, TIER_ALLOC, "'null' or 'undefined'");
            break;
        case N_CALL:
            return emit_call(g, n);
        case N_MEMBER:
            tier_error(g, n, TIER_ALLOC, str_fmt("'.%s'", n->as.member.prop));
            break;
        case N_INDEX:
            tier_error(g, n, TIER_ALLOC, "indexing");
            break;
        case N_UNARY: {
            UnOp op = n->as.unary.op;
            if (op == OP_TYPEOF) tier_error(g, n, TIER_ALLOC, "'typeof'");
            if (op == OP_DELETE) tier_error(g, n, TIER_ALLOC, "'delete'");
            if (op == OP_INC || op == OP_DEC) {
                CoreBinding *b = NULL;
                target_slot(g, n->as.unary.arg, &b);
                Val old = val(load_binding(g, b), b->ty);
                CoreTy ty = old.ty;
                if (ty == CORE_F64) {
                    char *t = fresh(g);
                    line(g, "  %s = fadd double %s, 1.0", t, old.v);
                    store_binding(g, b, t);
                    return val(t, ty);
                }
                char *t = fresh(g);
                line(g, "  %s = %s i64 %s, 1", t, op == OP_INC ? "add" : "sub", old.v);
                store_binding(g, b, t);
                return val(t, ty);
            }
            Val a = emit_expr(g, n->as.unary.arg);
            if (op == OP_NOT) {
                Val b = as_bool(g, a);
                char *t = fresh(g);
                line(g, "  %s = xor i1 %s, true", t, b.v);
                return val(t, CORE_BOOL);
            }
            char *t = fresh(g);
            if (op == OP_NEG) {
                if (a.ty == CORE_F64) {
                    line(g, "  %s = fneg double %s", t, a.v);
                    return val(t, CORE_F64);
                }
                a = as_ty(g, a, CORE_I64);
                line(g, "  %s = sub i64 0, %s", t, a.v);
                return val(t, CORE_I64);
            }
            if (op == OP_BNOT) {
                a = as_ty(g, a, CORE_I64);
                line(g, "  %s = xor i64 %s, -1", t, a.v);
                return val(t, CORE_I64);
            }
            tier_error(g, n, TIER_ALLOC, "this unary operator");
            break;
        }
        case N_POSTFIX: {
            CoreBinding *b = NULL;
            target_slot(g, n->as.postfix.arg, &b);
            Val old = val(load_binding(g, b), b->ty);
            char *nv = fresh(g);
            if (old.ty == CORE_F64) {
                line(g, "  %s = %s double %s, 1.0", nv,
                     n->as.postfix.op == OP_INC ? "fadd" : "fsub", old.v);
            } else {
                line(g, "  %s = %s i64 %s, 1", nv,
                     n->as.postfix.op == OP_INC ? "add" : "sub", old.v);
            }
            store_binding(g, b, nv);
            return old;
        }
        case N_BINARY: {
            BinOp op = n->as.binary.op;
            Val l = emit_expr(g, n->as.binary.left);
            Val r = emit_expr(g, n->as.binary.right);
            if (l.ty == CORE_VOID || r.ty == CORE_VOID)
                tier_error(g, n, TIER_ALLOC, "an operator on void");
            bool cmp = op == OP_LT || op == OP_GT || op == OP_LE || op == OP_GE ||
                       op == OP_EQ || op == OP_NE || op == OP_SEQ || op == OP_SNE;
            if (cmp) {
                bool eq_op = op == OP_EQ || op == OP_NE || op == OP_SEQ || op == OP_SNE;
                CoreTy common = (l.ty == CORE_F64 || r.ty == CORE_F64) ? CORE_F64
                                : (l.ty == CORE_BOOL && r.ty == CORE_BOOL && eq_op) ? CORE_BOOL
                                                                                  : CORE_I64;
                l = as_ty(g, l, common);
                r = as_ty(g, r, common);
                char *t = fresh(g);
                if (common == CORE_F64) {
                    const char *pred = op == OP_LT ? "olt" : op == OP_GT ? "ogt"
                                       : op == OP_LE ? "ole" : op == OP_GE ? "oge"
                                       : (op == OP_NE || op == OP_SNE) ? "one" : "oeq";
                    line(g, "  %s = fcmp %s double %s, %s", t, pred, l.v, r.v);
                } else {
                    const char *pred = op == OP_LT ? "slt" : op == OP_GT ? "sgt"
                                       : op == OP_LE ? "sle" : op == OP_GE ? "sge"
                                       : (op == OP_NE || op == OP_SNE) ? "ne" : "eq";
                    line(g, "  %s = icmp %s %s %s, %s", t, pred, ll_ty(common), l.v, r.v);
                }
                return val(t, CORE_BOOL);
            }
            CoreTy res;
            if (n->t && core_lookup_ty(n->t, &res) && (res == CORE_I64 || res == CORE_F64)) {
                // as typed
            } else {
                res = (l.ty == CORE_F64 || r.ty == CORE_F64) ? CORE_F64 : CORE_I64;
            }
            l = as_ty(g, l, res);
            r = as_ty(g, r, res);
            char *t = fresh(g);
            if (res == CORE_F64) {
                const char *ins = op == OP_ADD ? "fadd" : op == OP_SUB ? "fsub"
                                  : op == OP_MUL ? "fmul" : op == OP_DIV ? "fdiv"
                                  : op == OP_MOD ? "frem" : NULL;
                if (!ins) tier_error(g, n, TIER_ALLOC, "this operator on a double");
                line(g, "  %s = %s double %s, %s", t, ins, l.v, r.v);
            } else {
                const char *ins = op == OP_ADD ? "add" : op == OP_SUB ? "sub"
                                  : op == OP_MUL ? "mul" : op == OP_DIV ? "sdiv"
                                  : op == OP_MOD ? "srem" : op == OP_BAND ? "and"
                                  : op == OP_BOR ? "or" : op == OP_BXOR ? "xor"
                                  : op == OP_SHL ? "shl" : op == OP_SHR ? "ashr"
                                  : op == OP_USHR ? "lshr" : NULL;
                if (!ins) tier_error(g, n, TIER_ALLOC, "this operator");
                line(g, "  %s = %s i64 %s, %s", t, ins, l.v, r.v);
            }
            return val(t, res);
        }
        case N_LOGICAL: {
            BinOp op = n->as.logical.op;
            if (op != OP_AND && op != OP_OR)
                tier_error(g, n, TIER_ALLOC, "this logical operator");
            Val l = as_bool(g, emit_expr(g, n->as.logical.left));
            char *slot = fresh(g);
            Buf *old = g->body.data ? NULL : NULL;
            (void)old;
            buf_printf(&g->entry, "  %s = alloca i1, align 1\n", slot);
            line(g, "  store i1 %s, ptr %s, align 1", l.v, slot);
            char *rhs = fresh_label(g), *end = fresh_label(g);
            if (op == OP_AND)
                line(g, "  br i1 %s, label %%%s, label %%%s", l.v, rhs, end);
            else
                line(g, "  br i1 %s, label %%%s, label %%%s", l.v, end, rhs);
            line(g, "%s:", rhs);
            Val r = as_bool(g, emit_expr(g, n->as.logical.right));
            line(g, "  store i1 %s, ptr %s, align 1", r.v, slot);
            line(g, "  br label %%%s", end);
            line(g, "%s:", end);
            char *t = fresh(g);
            line(g, "  %s = load i1, ptr %s, align 1", t, slot);
            return val(t, CORE_BOOL);
        }
        case N_TERNARY: {
            Val c = as_bool(g, emit_expr(g, n->as.ternary.cond));
            CoreTy rt = type_of(g, n, "a conditional expression");
            char *slot = fresh(g);
            buf_printf(&g->entry, "  %s = alloca %s, align 8\n", slot, ll_ty(rt));
            char *lthen = fresh_label(g), *lelse = fresh_label(g), *lend = fresh_label(g);
            line(g, "  br i1 %s, label %%%s, label %%%s", c.v, lthen, lelse);
            line(g, "%s:", lthen);
            Val a = as_ty(g, emit_expr(g, n->as.ternary.then), rt);
            line(g, "  store %s %s, ptr %s, align 8", ll_ty(rt), a.v, slot);
            line(g, "  br label %%%s", lend);
            line(g, "%s:", lelse);
            Val b = as_ty(g, emit_expr(g, n->as.ternary.els), rt);
            line(g, "  store %s %s, ptr %s, align 8", ll_ty(rt), b.v, slot);
            line(g, "  br label %%%s", lend);
            line(g, "%s:", lend);
            char *t = fresh(g);
            line(g, "  %s = load %s, ptr %s, align 8", t, ll_ty(rt), slot);
            return val(t, rt);
        }
        case N_ASSIGN: {
            if (n->as.assign.op != OP_ASSIGN && !n->as.assign.compound)
                tier_error(g, n, TIER_ALLOC, "this compound assignment");
            Val v = emit_expr(g, n->as.assign.value);
            return emit_lvalue_assign(g, n->as.assign.target, v);
        }
        case N_AS: {
            Val v = emit_expr(g, n->as.asExpr.expr);
            CoreTy want;
            Ty *t = n->as.asExpr.ann ? ann_to_ty(n->as.asExpr.ann) : NULL;
            if (t && core_lookup_ty(t, &want) && want != CORE_VOID) return as_ty(g, v, want);
            return v;
        }
        case N_OPT_CHAIN:
            tier_error(g, n, TIER_ALLOC, "optional chaining");
            break;
        default:
            break;
    }
    compile_error(n->line, n->col,
                  "this expression is not part of the core tier (no-std); it needs "
                  "the alloc tier");
    return val("", CORE_VOID);
}

static bool emit_block(CG *g, NodeVec *items) {
    for (int i = 0; i < items->len; i++) {
        if (emit_stmt(g, items->data[i])) return true;
    }
    return false;
}

static void push_loop(CG *g, char *brk, char *cont) {
    if (g->nloops == g->caploops) {
        int old = g->caploops;
        g->caploops = old ? old * 2 : 8;
        g->break_lbl = (char **)realloc(g->break_lbl, (size_t)g->caploops * sizeof(char *));
        g->cont_lbl = (char **)realloc(g->cont_lbl, (size_t)g->caploops * sizeof(char *));
    }
    g->break_lbl[g->nloops] = brk;
    g->cont_lbl[g->nloops] = cont;
    g->nloops++;
}

static void pop_loop(CG *g) { g->nloops--; }

static bool emit_if(CG *g, Node *n) {
    Val c = as_bool(g, emit_expr(g, n->as.ifs.cond));
    char *lthen = fresh_label(g), *lelse = fresh_label(g), *lend = fresh_label(g);
    line(g, "  br i1 %s, label %%%s, label %%%s", c.v, lthen,
         n->as.ifs.els ? lelse : lend);
    line(g, "%s:", lthen);
    bool tterm = emit_stmt(g, n->as.ifs.then);
    if (!tterm) line(g, "  br label %%%s", lend);
    bool eterm = false;
    if (n->as.ifs.els) {
        line(g, "%s:", lelse);
        eterm = emit_stmt(g, n->as.ifs.els);
        if (!eterm) line(g, "  br label %%%s", lend);
    }
    if (tterm && eterm) return true;
    line(g, "%s:", lend);
    return false;
}

static bool emit_loop_while(CG *g, Node *n) {
    char *lcond = fresh_label(g), *lbody = fresh_label(g), *lend = fresh_label(g);
    line(g, "  br label %%%s", lcond);
    line(g, "%s:", lcond);
    Val c = as_bool(g, emit_expr(g, n->as.whileLoop.cond));
    line(g, "  br i1 %s, label %%%s, label %%%s", c.v, lbody, lend);
    line(g, "%s:", lbody);
    push_loop(g, lend, lcond);
    bool term = emit_stmt(g, n->as.whileLoop.body);
    pop_loop(g);
    if (!term) line(g, "  br label %%%s", lcond);
    line(g, "%s:", lend);
    return false;
}

static bool emit_loop_dowhile(CG *g, Node *n) {
    char *lbody = fresh_label(g), *lcond = fresh_label(g), *lend = fresh_label(g);
    line(g, "  br label %%%s", lbody);
    line(g, "%s:", lbody);
    push_loop(g, lend, lcond);
    bool term = emit_stmt(g, n->as.doWhile.body);
    pop_loop(g);
    line(g, "%s:", lcond);
    if (!term) {
        Val c = as_bool(g, emit_expr(g, n->as.doWhile.cond));
        line(g, "  br i1 %s, label %%%s, label %%%s", c.v, lbody, lend);
    }
    line(g, "%s:", lend);
    return false;
}

static bool emit_loop_for(CG *g, Node *n) {
    char *linit = fresh_label(g), *lcond = fresh_label(g), *lbody = fresh_label(g),
         *lupdate = fresh_label(g), *lend = fresh_label(g);
    line(g, "  br label %%%s", linit);
    line(g, "%s:", linit);
    if (n->as.forLoop.init) {
        if (emit_stmt(g, n->as.forLoop.init)) return true;
    }
    line(g, "  br label %%%s", lcond);
    line(g, "%s:", lcond);
    if (n->as.forLoop.cond) {
        Val c = as_bool(g, emit_expr(g, n->as.forLoop.cond));
        line(g, "  br i1 %s, label %%%s, label %%%s", c.v, lbody, lend);
    } else {
        line(g, "  br label %%%s", lbody);
    }
    line(g, "%s:", lbody);
    push_loop(g, lend, lupdate);
    bool term = emit_stmt(g, n->as.forLoop.body);
    pop_loop(g);
    if (!term) line(g, "  br label %%%s", lupdate);
    line(g, "%s:", lupdate);
    if (n->as.forLoop.update) emit_expr(g, n->as.forLoop.update);
    line(g, "  br label %%%s", lcond);
    line(g, "%s:", lend);
    return false;
}

static bool emit_stmt(CG *g, Node *n) {
    switch (n->kind) {
        case N_EMPTY:
            return false;
        case N_BLOCK:
            return emit_block(g, &n->as.block.items);
        case N_EXPR_STMT:
            emit_expr(g, n->as.exprStmt.expr);
            return false;
        case N_DECL: {
            Sym *s = n->as.decl.sym;
            CoreTy ty;
            Ty *t = n->as.decl.ann ? ann_to_ty(n->as.decl.ann) : (s ? s->ty : NULL);
            if (!t) t = n->as.decl.init ? n->as.decl.init->t : NULL;
            ty = need_ty(g, t, n, "a variable's type");
            char *slot = fresh(g);
            buf_printf(&g->entry, "  %s = alloca %s, align 8\n", slot, ll_ty(ty));
            local_add(g, s->id, slot, ty);
            CoreBinding *b = local_find(g, s->id);
            if (n->as.decl.init) {
                Val v = emit_expr(g, n->as.decl.init);
                assign_binding(g, b, v);
            } else {
                if (ty == CORE_F64) store_binding(g, b, "0.0");
                else if (ty == CORE_BOOL) store_binding(g, b, "false");
                else store_binding(g, b, "0");
            }
            return false;
        }
        case N_FN_DECL:
            tier_error(g, n, TIER_ALLOC, "a nested function");
            return false;
        case N_IF:
            return emit_if(g, n);
        case N_WHILE:
            return emit_loop_while(g, n);
        case N_DO_WHILE:
            return emit_loop_dowhile(g, n);
        case N_FOR:
            return emit_loop_for(g, n);
        case N_BREAK:
        case N_CONTINUE: {
            if (n->as.jump.label)
                compile_error(n->line, n->col, "labelled break/continue is not available in the core tier; use an unlabelled 'break' or 'continue', or move this module to the alloc tier");
            if (g->nloops == 0) compile_error(n->line, n->col, "'break'/'continue' outside a loop; move it inside a loop");
            char *which = n->kind == N_BREAK ? g->break_lbl[g->nloops - 1]
                                             : g->cont_lbl[g->nloops - 1];
            line(g, "  br label %%%s", which);
            return true;
        }
        case N_RETURN: {
            if (g->retTy == CORE_VOID) {
                line(g, "  ret void");
                return true;
            }
            Node *arg = n->as.ret.arg;
            if (!arg) compile_error(n->line, n->col, "a non-void function must return a value");
            Val v = as_ty(g, emit_expr(g, arg), g->retTy);
            line(g, "  ret %s %s", ll_ty(g->retTy), v.v);
            return true;
        }
        case N_THROW:
            tier_error(g, n, TIER_ALLOC, "'throw'");
            return false;
        case N_TRY:
            tier_error(g, n, TIER_ALLOC, "'try'");
            return false;
        case N_FOR_OF:
            tier_error(g, n, TIER_ALLOC, "'for ... of'");
            return false;
        case N_SWITCH:
            compile_error(n->line, n->col, "'switch' is not implemented in the core tier; use an if/else chain, or move this module to the alloc tier");
            return false;
        case N_DESTRUCTURE:
            tier_error(g, n, TIER_ALLOC, "destructuring");
            return false;
        case N_DEFER:
            tier_error(g, n, TIER_ALLOC, "'defer'");
            return false;
        case N_LABEL:
            compile_error(n->line, n->col, "a labelled statement is not available in the core tier; remove the label, or move this module to the alloc tier");
            return false;
        case N_CLASS_DECL:
        case N_IFACE_DECL:
        case N_TYPE_ALIAS:
        case N_EXTERN_DECL:
            tier_error(g, n, TIER_ALLOC, "this declaration");
            return false;
        default:
            break;
    }
    compile_error(n->line, n->col,
                  "this statement is not part of the core tier (no-std); it needs the alloc tier");
    return false;
}

// ---- functions -----------------------------------------------------------

static bool ends_with_terminator(CG *g);

static void emit_function(CG *g, FnNode *fn, char *decl_buf, Buf *out, FnNode **mainfn) {
    (void)decl_buf;
    (void)mainfn;
    g->nlocals = 0;
    g->tmp = 0;
    g->lbl = 0;
    g->nloops = 0;
    buf_init(&g->entry);
    buf_init(&g->body);
    g->terminated = false;
    g->retTy = fn_ret_ty(g, fn);

    Buf params;
    buf_init(&params);
    for (int i = 0; i < fn->params.len; i++) {
        Param *p = fn->params.data[i];
        if (p->rest || p->def) {
            compile_error(p->line ? p->line : fn->line, p->col ? p->col : fn->col,
                          "'%s' uses a default or rest parameter, which needs the alloc tier; pass every argument explicitly, or move this module to the alloc tier",
                          fn->name);
        }
        CoreTy ty = param_ty(g, p);
        if (i) buf_str(&params, ", ");
        buf_printf(&params, "%s %%p%d_%d", ll_ty(ty), fn->info ? fn->info->id : fn->line, i);
        char *slot = fresh(g);
        buf_printf(&g->entry, "  %s = alloca %s, align 8\n", slot, ll_ty(ty));
        local_add(g, p->sym->id, slot, ty);
        CoreBinding *b = local_find(g, p->sym->id);
        store_binding(g, b, str_fmt("%%p%d_%d", fn->info ? fn->info->id : fn->line, i));
    }

    emit_stmt(g, fn->body);

    char fn_name[64];
    fn_symbol(fn, fn_name, sizeof fn_name);
    buf_printf(out, "define %s @%s(%s) {\n", ll_ty(g->retTy), fn_name,
               params.data ? params.data : "");
    buf_str(out, "entry:\n");
    buf_add(out, g->entry.data ? g->entry.data : "", g->entry.len);
    buf_add(out, g->body.data ? g->body.data : "", g->body.len);
    if (!g->terminated && g->body.len == 0) {
        // fallthrough handled below
    }
    // Every emitted function ends with a terminator; a body that falls off
    // the end returns zero (or void).
    if (!ends_with_terminator(g)) {
        if (g->retTy == CORE_VOID) buf_str(out, "  ret void\n");
        else buf_printf(out, "  ret %s %s\n", ll_ty(g->retTy),
                        g->retTy == CORE_F64 ? "0.0" : g->retTy == CORE_BOOL ? "false" : "0");
    }
    buf_str(out, "}\n\n");
    free(params.data);
    free(g->entry.data);
    free(g->body.data);
}

static bool ends_with_terminator(CG *g) {
    const char *s = g->body.data;
    if (!s || !*s) return false;
    // Find the last non-empty line and see whether it is a terminator.
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == ' ')) n--;
    size_t start = n;
    while (start > 0 && s[start - 1] != '\n') start--;
    const char *l = s + start;
    while (*l == ' ' || *l == '\t') l++;
    return l[0] == 'r' || l[0] == 'b' || l[0] == 'u'; // ret/branch/unreachable
}

void generate_core_ir(Analyzed *a, Buf *out, int tier) {
    Program *prog = a->prog;
    Module *m = prog->mainModule;
    CG g;
    memset(&g, 0, sizeof g);
    g.tier = tier;
    g.mod = m;
    if (tier != TIER_CORE)
        compile_error(0, 0,
                      "the alloc tier is not implemented in this build: only core and std "
                      "are available; choose the core or std tier");
    module_init_order(prog);

    // Collect top-level functions and globals first, so calls can name
    // functions defined later and functions can reference globals. Imported
    // core modules are part of the same IR, in dependency order.
    FnNode *mainfn = NULL;
    for (int i = 0; i < m->body.len; i++) {
        Node *st = m->body.data[i];
        if (st->kind == N_FN_DECL && strcmp(st->as.fnDecl.fn->name, "main") == 0)
            mainfn = st->as.fnDecl.fn;
    }
    for (int mi = 0; mi < prog->initOrder.len; mi++) {
        Module *mm = prog->initOrder.data[mi];
        for (int i = 0; i < mm->body.len; i++) {
            Node *st = mm->body.data[i];
            if (st->kind != N_DECL) continue;
            Sym *s = st->as.decl.sym;
            Ty *t = st->as.decl.ann ? ann_to_ty(st->as.decl.ann)
                                    : (st->as.decl.init ? st->as.decl.init->t : NULL);
            if (!t) t = st->as.decl.sym ? st->as.decl.sym->ty : NULL;
            CoreTy ct = need_ty(&g, t, st, "a variable's type");
            global_add(&g, s->id, ct);
        }
    }

#if defined(__APPLE__) && defined(__aarch64__)
#  ifdef __ENVIRONMENT_OS_VERSION_MIN_REQUIRED__
    unsigned v = (unsigned)__ENVIRONMENT_OS_VERSION_MIN_REQUIRED__;
    buf_printf(out, "target triple = \"arm64-apple-macosx%u.%u.%u\"\n\n",
               v / 10000, (v / 100) % 100, v % 100);
#  else
    buf_str(out, "target triple = \"arm64-apple-macosx\"\n\n");
#  endif
#else
    buf_str(out, "target triple = \"x86_64-pc-linux-gnu\"\n\n");
#endif

    // Globals.
    for (int i = 0; i < g.nglobals; i++) {
        CoreBinding *b = &g.globals[i];
        buf_printf(out, "%s = global %s zeroinitializer\n", b->slot, ll_ty(b->ty));
    }
    if (g.nglobals) buf_str(out, "\n");

    // Function definitions. LLVM treats a definition as its own declaration,
    // and a call to a function defined later resolves at the end of the module.
    for (int mi = 0; mi < prog->initOrder.len; mi++) {
        Module *mm = prog->initOrder.data[mi];
        for (int i = 0; i < mm->body.len; i++) {
            Node *st = mm->body.data[i];
            if (st->kind == N_FN_DECL)
                emit_function(&g, st->as.fnDecl.fn, NULL, out, &mainfn);
        }
    }

    // The C entry: top-level statements, then `main` when the program declares
    // one; an integer return from main is the exit status.
    g.nlocals = 0;
    g.tmp = 0;
    g.lbl = 0;
    g.nloops = 0;
    buf_init(&g.entry);
    buf_init(&g.body);
    g.retTy = CORE_VOID;
    g.terminated = false;
    bool term = false;
    for (int mi = 0; mi < prog->initOrder.len && !term; mi++) {
        Module *mm = prog->initOrder.data[mi];
        for (int i = 0; i < mm->body.len && !term; i++) {
            Node *st = mm->body.data[i];
            if (st->kind == N_FN_DECL) continue;
            if (st->kind == N_DECL) {
                Sym *s = st->as.decl.sym;
                CoreBinding *b = global_find(&g, s->id);
                if (st->as.decl.init) {
                    Val v = emit_expr(&g, st->as.decl.init);
                    assign_binding(&g, b, v);
                }
                continue;
            }
            if (st->kind == N_EXTERN_DECL || st->kind == N_CLASS_DECL ||
                st->kind == N_IFACE_DECL || st->kind == N_TYPE_ALIAS)
                tier_error(&g, st, TIER_ALLOC, "this declaration");
            term = emit_stmt(&g, st);
        }
    }
    Buf main_body;
    buf_init(&main_body);
    buf_str(&main_body, "define i32 @main() {\nentry:\n");
    buf_add(&main_body, g.entry.data ? g.entry.data : "", g.entry.len);
    buf_add(&main_body, g.body.data ? g.body.data : "", g.body.len);
    if (!ends_with_terminator(&g)) {
        if (mainfn) {
            CoreTy rt = fn_ret_ty(&g, mainfn);
            if (mainfn->params.len != 0)
                compile_error(mainfn->line, mainfn->col,
                              "'main' in a core program takes no parameters; remove the parameters from 'main'");
            char fn_name[64];
            fn_symbol(mainfn, fn_name, sizeof fn_name);
            if (rt == CORE_VOID) {
                buf_printf(&main_body, "  call void @%s()\n  ret i32 0\n", fn_name);
            } else if (rt == CORE_F64) {
                buf_printf(&main_body,
                           "  %%r = call double @%s()\n  %%i = fptosi double %%r to i64\n"
                           "  %%e = trunc i64 %%i to i32\n  ret i32 %%e\n",
                           fn_name);
            } else if (rt == CORE_BOOL) {
                buf_printf(&main_body,
                           "  %%r = call i1 @%s()\n  %%e = zext i1 %%r to i32\n"
                           "  ret i32 %%e\n",
                           fn_name);
            } else {
                buf_printf(&main_body,
                           "  %%r = call i64 @%s()\n  %%e = trunc i64 %%r to i32\n"
                           "  ret i32 %%e\n",
                           fn_name);
            }
        } else {
            buf_str(&main_body, "  ret i32 0\n");
        }
    }
    buf_str(&main_body, "}\n");
    buf_add(out, main_body.data ? main_body.data : "", main_body.len);
    if (g.uses_io) {
#if defined(__linux__) && defined(__x86_64__)
        buf_str(out,
                "define i64 @t_core_read_byte() {\n"
                "entry:\n"
                "  %buf = alloca i8, align 1\n"
                "  %p = ptrtoint ptr %buf to i64\n"
                "  %n = call i64 asm sideeffect \"syscall\", \"={rax},{rax},{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}\"(i64 0, i64 0, i64 %p, i64 1)\n"
                "  %ok = icmp eq i64 %n, 1\n"
                "  br i1 %ok, label %got, label %eof\n"
                "got:\n"
                "  %b = load i8, ptr %buf, align 1\n"
                "  %v = zext i8 %b to i64\n"
                "  ret i64 %v\n"
                "eof:\n"
                "  ret i64 -1\n"
                "}\n\n"
                "define i64 @t_core_write_byte(i64 %b) {\n"
                "entry:\n"
                "  %buf = alloca i8, align 1\n"
                "  %c = trunc i64 %b to i8\n"
                "  store i8 %c, ptr %buf, align 1\n"
                "  %p = ptrtoint ptr %buf to i64\n"
                "  %n = call i64 asm sideeffect \"syscall\", \"={rax},{rax},{rdi},{rsi},{rdx},~{rcx},~{r11},~{memory}\"(i64 1, i64 1, i64 %p, i64 1)\n"
                "  ret i64 %n\n"
                "}\n");
#else
        buf_str(out,
                "declare i64 @read(i32, ptr, i64)\n"
                "declare i64 @write(i32, ptr, i64)\n"
                "define i64 @t_core_read_byte() {\n"
                "entry:\n"
                "  %buf = alloca i8, align 1\n"
                "  %n = call i64 @read(i32 0, ptr %buf, i64 1)\n"
                "  %ok = icmp eq i64 %n, 1\n"
                "  br i1 %ok, label %got, label %eof\n"
                "got:\n"
                "  %b = load i8, ptr %buf, align 1\n"
                "  %v = zext i8 %b to i64\n"
                "  ret i64 %v\n"
                "eof:\n"
                "  ret i64 -1\n"
                "}\n"
                "define i64 @t_core_write_byte(i64 %b) {\n"
                "entry:\n"
                "  %buf = alloca i8, align 1\n"
                "  %c = trunc i64 %b to i8\n"
                "  store i8 %c, ptr %buf, align 1\n"
                "  %n = call i64 @write(i32 1, ptr %buf, i64 1)\n"
                "  ret i64 %n\n"
                "}\n");
#endif
    }
    free(main_body.data);
    free(g.entry.data);
    free(g.body.data);
    free(g.locals);
    free(g.globals);
    free(g.break_lbl);
    free(g.cont_lbl);
}

// ---- alloc tier validation ------------------------------------------------
//
// The alloc tier is the ordinary IR generator linked against the alloc
// runtime subset. Validation walks the program for anything that needs a std
// host surface (files, network, crypto, timers, host globals) and refuses it
// with the same message the core generator uses.

static bool alloc_host_allowed(const char *h) {
    return strcmp(h, "Math") == 0 || strcmp(h, "JSON") == 0 ||
           strcmp(h, "Object") == 0 || strcmp(h, "Array") == 0 ||
           strcmp(h, "Map") == 0 || strcmp(h, "Set") == 0;
}

static bool alloc_std_host(const char *h) { return h && !alloc_host_allowed(h); }

static void alloc_check_node(Node *n);
static void alloc_check_fn(FnNode *fn) {
    if (fn && fn->body) alloc_check_node(fn->body);
}
static void alloc_check_class(ClassDecl *c) {
    if (!c) return;
    for (int i = 0; i < c->fields.len; i++)
        if (c->fields.data[i]->init) alloc_check_node(c->fields.data[i]->init);
    for (int i = 0; i < c->statics.len; i++)
        if (c->statics.data[i]->init) alloc_check_node(c->statics.data[i]->init);
    for (int i = 0; i < c->methods.len; i++) alloc_check_fn(c->methods.data[i]);
    alloc_check_fn(c->ctor);
}

static void alloc_check_name(Node *n) {
    Sym *sym = n->as.name.sym;
    if (!sym) return;
    if (sym->kind == SYM_HOST) {
        const char *h = sym->hostName ? sym->hostName : sym->name;
        if (alloc_std_host(h)) {
            CG g;
            memset(&g, 0, sizeof g);
            g.tier = TIER_ALLOC;
            tier_error(&g, n, TIER_STD, h);
        }
    } else if (sym->kind == SYM_BUILTIN && builtin_tier(sym->builtinId) > TIER_ALLOC) {
        CG g;
        memset(&g, 0, sizeof g);
        g.tier = TIER_ALLOC;
        const BuiltinInfo *b = builtin_by_id(sym->builtinId);
        tier_error(&g, n, builtin_tier(sym->builtinId), b ? b->name : "this builtin");
    }
}

static void alloc_check_builtin(Node *n, int id) {
    if (!id) return;
    int t = builtin_tier(id);
    if (t <= TIER_ALLOC) return;
    CG g;
    memset(&g, 0, sizeof g);
    g.tier = TIER_ALLOC;
    const BuiltinInfo *b = builtin_by_id(id);
    tier_error(&g, n, t, b ? b->name : "this builtin");
}

static void alloc_check_node(Node *n) {
    if (!n) return;
    switch (n->kind) {
        case N_BLOCK: for (int i = 0; i < n->as.block.items.len; i++) alloc_check_node(n->as.block.items.data[i]); break;
        case N_EXPR_STMT: alloc_check_node(n->as.exprStmt.expr); break;
        case N_DECL: alloc_check_node(n->as.decl.init); break;
        case N_FN_DECL: alloc_check_fn(n->as.fnDecl.fn); break;
        case N_CLASS_DECL: alloc_check_class(n->as.classDecl.cls); break;
        case N_IFACE_DECL: case N_TYPE_ALIAS: case N_EMPTY:
        case N_BREAK: case N_CONTINUE: case N_THIS:
        case N_NUM: case N_STR: case N_BOOL: case N_NULL: case N_UNDEF: break;
        case N_EXTERN_DECL: {
            CG g; memset(&g, 0, sizeof g); g.tier = TIER_ALLOC;
            tier_error(&g, n, TIER_STD, "extern");
            break;
        }
        case N_IF: alloc_check_node(n->as.ifs.cond); alloc_check_node(n->as.ifs.then); alloc_check_node(n->as.ifs.els); break;
        case N_WHILE: alloc_check_node(n->as.whileLoop.cond); alloc_check_node(n->as.whileLoop.body); break;
        case N_DO_WHILE: alloc_check_node(n->as.doWhile.body); alloc_check_node(n->as.doWhile.cond); break;
        case N_FOR: alloc_check_node(n->as.forLoop.init); alloc_check_node(n->as.forLoop.cond); alloc_check_node(n->as.forLoop.update); alloc_check_node(n->as.forLoop.body); break;
        case N_FOR_OF: alloc_check_node(n->as.forOf.iter); alloc_check_node(n->as.forOf.body); break;
        case N_SWITCH: alloc_check_node(n->as.switchStmt.disc); for (int i = 0; i < n->as.switchStmt.cases.len; i++) alloc_check_node(n->as.switchStmt.cases.data[i]); break;
        case N_CASE: alloc_check_node(n->as.caseClause.test); for (int i = 0; i < n->as.caseClause.body.len; i++) alloc_check_node(n->as.caseClause.body.data[i]); break;
        case N_DESTRUCTURE: for (int i = 0; i < n->as.destructure.items.len; i++) alloc_check_node(n->as.destructure.items.data[i]); break;
        case N_RETURN: alloc_check_node(n->as.ret.arg); break;
        case N_THROW: alloc_check_node(n->as.throwStmt.arg); break;
        case N_TRY: alloc_check_node(n->as.tryStmt.body); alloc_check_node(n->as.tryStmt.handler); alloc_check_node(n->as.tryStmt.finalizer); break;
        case N_DEFER: alloc_check_node(n->as.deferStmt.body); break;
        case N_NAME: alloc_check_name(n); break;
        case N_TEMPLATE: for (int i = 0; i < n->as.templateLit.parts.len; i++) alloc_check_node(n->as.templateLit.parts.data[i]); break;
        case N_ARRAY: for (int i = 0; i < n->as.block.items.len; i++) alloc_check_node(n->as.block.items.data[i]); break;
        case N_OBJECT: for (int i = 0; i < n->as.objectLit.values.len; i++) alloc_check_node(n->as.objectLit.values.data[i]); break;
        case N_SPREAD: alloc_check_node(n->as.spread.arg); break;
        case N_REST: alloc_check_node(n->as.rest.source); break;
        case N_PAT_ITER: alloc_check_node(n->as.patIter.source); break;
        case N_PAT_SLOT: alloc_check_node(n->as.patSlot.iter); alloc_check_node(n->as.patSlot.source); alloc_check_node(n->as.patSlot.index); break;
        case N_NAMED_ARG: alloc_check_node(n->as.namedArg.value); break;
        case N_CALL:
            alloc_check_builtin(n, n->as.call.builtinId);
            alloc_check_node(n->as.call.callee);
            for (int i = 0; i < n->as.call.args.len; i++) alloc_check_node(n->as.call.args.data[i]);
            break;
        case N_MEMBER: alloc_check_node(n->as.member.object); break;
        case N_INDEX: alloc_check_node(n->as.index.object); alloc_check_node(n->as.index.index); break;
        case N_UNARY: alloc_check_node(n->as.unary.arg); break;
        case N_POSTFIX: alloc_check_node(n->as.postfix.arg); break;
        case N_BINARY: alloc_check_node(n->as.binary.left); alloc_check_node(n->as.binary.right); break;
        case N_LOGICAL: alloc_check_node(n->as.logical.left); alloc_check_node(n->as.logical.right); break;
        case N_TERNARY: alloc_check_node(n->as.ternary.cond); alloc_check_node(n->as.ternary.then); alloc_check_node(n->as.ternary.els); break;
        case N_ASSIGN: alloc_check_node(n->as.assign.target); alloc_check_node(n->as.assign.value); break;
        case N_AWAIT: alloc_check_node(n->as.awaitExpr.arg); break;
        case N_YIELD: alloc_check_node(n->as.yieldExpr.arg); break;
        case N_CHECK: alloc_check_node(n->as.check.expr); break;
        case N_FN: alloc_check_fn(n->as.fnExpr.fn); break;
        case N_NEW:
            alloc_check_builtin(n, n->as.newExpr.builtinId);
            alloc_check_node(n->as.newExpr.callee);
            for (int i = 0; i < n->as.newExpr.args.len; i++) alloc_check_node(n->as.newExpr.args.data[i]);
            break;
        case N_SUPER_CALL: for (int i = 0; i < n->as.superCall.args.len; i++) alloc_check_node(n->as.superCall.args.data[i]); break;
        case N_INSTANCEOF: alloc_check_node(n->as.instanceOf.value); alloc_check_node(n->as.instanceOf.clsExpr); break;
        case N_OPT_CHAIN: alloc_check_node(n->as.optChain.expr); break;
        case N_LABEL: alloc_check_node(n->as.label.stmt); break;
        case N_AS: alloc_check_node(n->as.asExpr.expr); break;
        case N_BORROW: alloc_check_node(n->as.borrow.expr); break;
        case N_REGEX: {
            CG g; memset(&g, 0, sizeof g); g.tier = TIER_ALLOC;
            tier_error(&g, n, TIER_STD, "RegExp");
            break;
        }
        case N_IMPORT_EXPR: {
            CG g; memset(&g, 0, sizeof g); g.tier = TIER_ALLOC;
            tier_error(&g, n, TIER_STD, "dynamic import");
            break;
        }
    }
}

void validate_alloc_tier(Analyzed *a) {
    Program *prog = a->prog;
    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        for (int j = 0; j < m->body.len; j++) alloc_check_node(m->body.data[j]);
    }
}
