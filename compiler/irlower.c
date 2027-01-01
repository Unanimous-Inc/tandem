// Core-tier lowering to the own IR (compiler/ir.h).
//
// The decisions are coregen.c's (the LLVM emitter for the same tier): scalars
// are ordinary machine values, every source local lives in an entry-block
// alloca, and every literal becomes a const instruction. The syntax is the
// own IR's, not LLVM's.

#include "irlower.h"
#include "builtins.h"

typedef struct {
    int symId;
    IrType ty;
    IrVal slot; // local: the alloca's value; global: unused
    char *gsym; // global: the symbol name
    bool global;
} CLBind;

typedef struct {
    IrModule *m;
    IrBuilder b;
    Analyzed *a;
    Program *prog;
    Module *mod;
    IrFunc *fn;
    IrBlock *cur;
    CLBind *locals;
    int nlocals, caplocals;
    CLBind *globals;
    int nglobals, capglobals;
    IrType retTy;
    int *break_blk, *cont_blk; // block indices into fn->blocks
    int nloops, caploops;
    int tier;
    bool uses_io;
    int read_decl, write_decl;
} CL;

typedef struct {
    IrVal v;
    IrType ty;
} Val;

static const char *tier_name_l(int t) {
    return t == TIER_CORE ? "core" : t == TIER_ALLOC ? "alloc" : "std";
}

static void tier_error_l(CL *c, Node *at, int need, const char *what) {
    compile_error(at ? at->line : 0, at ? at->col : 0,
                  "%s needs the %s tier, and this program links only the %s tier "
                  "(no-std); add #![tier = \"%s\"] or build without --no-std",
                  what, tier_name_l(need), tier_name_l(c->tier), tier_name_l(need));
}

static int core_lookup_l(Ty *t, IrType *out) {
    if (!t) return 0;
    if (t->k == TY_BOOLEAN) { *out = IR_T_I1; return 1; }
    if (t->k == TY_NUMBER) { *out = t->bits == 0 ? IR_T_F64 : IR_T_I64; return 1; }
    if (t->k == TY_NEVER) { *out = IR_T_VOID; return 1; }
    return 0;
}

static int ty_tier_l(Ty *t) {
    if (!t) return TIER_ALLOC;
    switch (t->k) {
        case TY_STRING: case TY_ARRAY: case TY_TUPLE: case TY_OBJECT: case TY_CLASS:
        case TY_INTERFACE: case TY_ENUM: case TY_FN: case TY_COROUTINE:
        case TY_PROMISE: case TY_PARAM:
            return TIER_ALLOC;
        case TY_CSTRING: case TY_PTR:
            return TIER_STD;
        default:
            return TIER_ALLOC;
    }
}

static IrType need_ty_l(CL *c, Ty *t, Node *at, const char *what) {
    IrType ty;
    if (core_lookup_l(t, &ty)) return ty;
    char *msg = str_fmt("%s ('%s')", what, t ? ty_name(t) : "unknown");
    tier_error_l(c, at, ty_tier_l(t), msg);
    return IR_T_I64;
}

static IrType type_of_l(CL *c, Node *n, const char *what) {
    return need_ty_l(c, n->t, n, what);
}

static IrVal iv(IrInst *i) { return i ? i->id : IR_NOVAL; }

static void at_block(CL *c, IrBlock *blk) {
    c->cur = blk;
    ir_builder_at(&c->b, blk);
}

static IrBlock *new_block(CL *c) {
    IrBlock *b = ir_block_new(c->fn, NULL);
    return b;
}

static int block_index(IrBlock *b) { return b->id; }

static IrVal make_slot(CL *c, IrType ty) {
    IrInst *i = ir_alloca(&c->b, (uint32_t)ir_type_bytes(ty), (uint32_t)ir_type_align(ty));
    return iv(i);
}

// Every alloca lives in the entry block (the verifier requires it); a slot
// needed while lowering a nested expression is placed there and the builder
// returns to the block it was in.
static IrVal entry_slot(CL *c, IrType ty) {
    IrBlock *entry = ir_func_entry(c->fn);
    IrBlock *saved_block = c->b.block;
    IrInst *saved_before = c->b.before;
    if (entry && entry->last && ir_op_is_terminator(entry->last->op))
        ir_builder_before(&c->b, entry->last);
    else
        ir_builder_at(&c->b, entry);
    IrVal slot = make_slot(c, ty);
    c->b.block = saved_block;
    c->b.before = saved_before;
    return slot;
}

static IrVal const_i64(CL *c, int64_t v) {
    return iv(ir_const_int(&c->b, IR_T_I64, v));
}

static IrVal const_f64(CL *c, double d) {
    return iv(ir_const_f64(&c->b, d));
}

static IrVal const_bool(CL *c, bool b) {
    return iv(ir_const_bool(&c->b, b));
}

static IrVal binop(CL *c, IrOp op, IrType ty, IrVal a, IrVal b) {
    (void)ty;
    return iv(ir_bin(&c->b, op, a, b));
}

static IrVal conv(CL *c, IrOp op, IrVal a, IrType to) {
    return iv(ir_conv(&c->b, op, a, to));
}

static IrVal icmp_e(CL *c, IrPred pred, IrVal a, IrVal b) {
    return iv(ir_icmp(&c->b, pred, a, b));
}

static IrVal fcmp_e(CL *c, IrPred pred, IrVal a, IrVal b) {
    return iv(ir_fcmp(&c->b, pred, a, b));
}

static IrVal load_slot(CL *c, IrType ty, IrVal ptr) {
    return iv(ir_load(&c->b, ptr, ty, (uint32_t)ir_type_align(ty)));
}

static void store_slot(CL *c, IrType ty, IrVal val, IrVal ptr) {
    ir_store(&c->b, ptr, val, (uint32_t)ir_type_align(ty));
}

static IrVal global_addr(CL *c, const char *sym) {
    return iv(ir_global_addr(&c->b, sym));
}

static CLBind *local_find(CL *c, int id) {
    for (int i = c->nlocals - 1; i >= 0; i--)
        if (c->locals[i].symId == id) return &c->locals[i];
    return NULL;
}

static CLBind *global_find(CL *c, int id) {
    for (int i = 0; i < c->nglobals; i++)
        if (c->globals[i].symId == id) return &c->globals[i];
    return NULL;
}

static void local_add(CL *c, int id, IrType ty, IrVal slot) {
    if (c->nlocals == c->caplocals) {
        int old = c->caplocals;
        c->caplocals = old ? old * 2 : 16;
        c->locals = (CLBind *)realloc(c->locals, (size_t)c->caplocals * sizeof(CLBind));
    }
    c->locals[c->nlocals++] = (CLBind){id, ty, slot, NULL, false};
}

static void global_add(CL *c, int id, IrType ty) {
    if (global_find(c, id)) return;
    if (c->nglobals == c->capglobals) {
        int old = c->capglobals;
        c->capglobals = old ? old * 2 : 16;
        c->globals = (CLBind *)realloc(c->globals, (size_t)c->capglobals * sizeof(CLBind));
    }
    char *sym = str_fmt("g%d", id);
    c->globals[c->nglobals] = (CLBind){id, ty, IR_NOVAL, sym, true};
    c->nglobals++;
    ir_module_global(c->m, sym, (uint64_t)ir_type_bytes(ty), (uint32_t)ir_type_align(ty),
                     false, false, NULL, 0);
}

static IrVal bind_addr(CL *c, CLBind *b) {
    if (b->global) return global_addr(c, b->gsym);
    return b->slot;
}

static IrVal load_binding(CL *c, CLBind *b) {
    return load_slot(c, b->ty, bind_addr(c, b));
}

static void store_binding(CL *c, CLBind *b, IrVal val) {
    store_slot(c, b->ty, val, bind_addr(c, b));
}

static Val val(IrVal v, IrType ty) {
    Val r = {v, ty};
    return r;
}

static IrVal coerce(CL *c, IrVal v, IrType from, IrType to) {
    if (from == to) return v;
    if (from == IR_T_I1 && to == IR_T_I64) return conv(c, IR_ZEXT, v, IR_T_I64);
    if (from == IR_T_I1 && to == IR_T_F64) {
        IrVal z = conv(c, IR_ZEXT, v, IR_T_I64);
        return conv(c, IR_SITOFP, z, IR_T_F64);
    }
    if (from == IR_T_I64 && to == IR_T_F64) return conv(c, IR_SITOFP, v, IR_T_F64);
    if (from == IR_T_F64 && to == IR_T_I64) return conv(c, IR_FPTOSI, v, IR_T_I64);
    if (from == IR_T_I64 && to == IR_T_I1) {
        IrVal zero = const_i64(c, 0);
        return icmp_e(c, IR_ICMP_NE, v, zero);
    }
    if (from == IR_T_F64 && to == IR_T_I1) {
        IrVal zero = const_f64(c, 0.0);
        return fcmp_e(c, IR_FCMP_ONE, v, zero);
    }
    fatal_error("no core conversion from %s to %s", ir_type_name(from), ir_type_name(to));
    return v;
}

static Val as_bool(CL *c, Val v) { return val(coerce(c, v.v, v.ty, IR_T_I1), IR_T_I1); }
static Val as_ty(CL *c, Val v, IrType to) { return val(coerce(c, v.v, v.ty, to), to); }

static const BuiltinInfo *builtin_by_id_l(int id) {
    for (int i = 0; i < N_BUILTINS; i++)
        if (BUILTINS[i].id == id) return &BUILTINS[i];
    return NULL;
}

static int builtin_tier_l(int id) {
    switch (id) {
        case B_PRINT: case B_PRINTLN: case B_DELAY: case B_SETTIMEOUT:
        case B_SETINTERVAL: case B_CLEARTIMEOUT: case B_CLEARINTERVAL:
        case B_REGEXP: case B_REGEXP_ESCAPE: case B_CSTR: case B_CSTR_FREE:
        case B_CSTR_TEXT: case B_ENCODEURI: case B_ENCODEURICOMPONENT:
        case B_DECODEURI: case B_DECODEURICOMPONENT:
            return TIER_STD;
        case B_READBYTE: case B_WRITEBYTE:
            return TIER_CORE;
        default:
            return TIER_ALLOC;
    }
}

static void refuse_builtin_l(CL *c, Node *n, int id) {
    const BuiltinInfo *b = builtin_by_id_l(id);
    const char *name = b ? b->name : "this builtin";
    if (builtin_tier_l(id) > c->tier) tier_error_l(c, n, builtin_tier_l(id), name);
    compile_error(n->line, n->col,
                  "'%s' is not available in the core tier; move this module to the alloc tier with '#![tier = \"alloc\"]'",
                  name);
}

static Val emit_expr(CL *c, Node *n);
static bool emit_stmt(CL *c, Node *n);

static IrType fn_ret_ty_l(CL *c, FnNode *fn) {
    Ty *t = fn->ret ? ann_to_ty(fn->ret) : NULL;
    if (!t && fn->info) t = fn->info->retTy;
    if (fn->ret && fn->ret->kind == ANN_PRIM && fn->ret->as.prim == PRIM_VOID) return IR_T_VOID;
    return need_ty_l(c, t, (Node *)NULL, "a function's return type");
}

static IrType param_ty_l(CL *c, Param *p) {
    Ty *t = p->ann ? ann_to_ty(p->ann) : (p->sym ? p->sym->ty : NULL);
    if (!t)
        compile_error(p->line, p->col,
                      "a core parameter needs a scalar type; annotate it with a scalar type such as i64 or f64");
    return need_ty_l(c, t, (Node *)NULL, "a parameter's type");
}

static char *fn_symbol(FnNode *fn) {
    return str_fmt("t_fn_%d", fn->info ? fn->info->id : fn->line);
}

static void declare_io_fn(CL *c, bool write) {
    int *flag = write ? &c->write_decl : &c->read_decl;
    if (*flag) return;
    *flag = 1;
    const char *name = write ? "t_core_write_byte" : "t_core_read_byte";
    if (ir_module_find_func(c->m, name)) return;
    IrType p = IR_T_I64;
    ir_module_declare(c->m, name, write ? ir_sig(c->m, IR_T_I64, 1, &p, false)
                                        : ir_sig0(c->m, IR_T_I64));
}

static IrVal emit_call_instr(CL *c, const char *callee, IrType ret, const IrVal *args,
                             int nargs, uint32_t flags) {
    IrFunc *tf = ir_module_find_func(c->m, callee);
    IrSig *sig = tf ? tf->sig : ir_sig0(c->m, ret);
    IrInst *inst = ir_call(&c->b, callee, sig, args, (uint32_t)nargs, flags);
    if (ret == IR_T_VOID) return IR_NOVAL;
    return iv(inst);
}

static Val emit_call(CL *c, Node *n) {
    NodeVec *args = &n->as.call.args;
    if (n->as.call.builtinId == B_READBYTE || n->as.call.builtinId == B_WRITEBYTE) {
        bool write = n->as.call.builtinId == B_WRITEBYTE;
        if (args->len != (write ? 1 : 0))
            compile_error(n->line, n->col, "%s takes %d argument%s", write ? "writeByte" : "readByte",
                          write ? 1 : 0, write ? "" : "s");
        c->uses_io = true;
        declare_io_fn(c, write);
        if (write) {
            Val a = as_ty(c, emit_expr(c, args->data[0]), IR_T_I64);
            IrVal av = a.v;
            IrVal r = emit_call_instr(c, "t_core_write_byte", IR_T_I64, &av, 1, 0);
            return val(r, IR_T_I64);
        }
        IrVal r = emit_call_instr(c, "t_core_read_byte", IR_T_I64, NULL, 0, 0);
        return val(r, IR_T_I64);
    }
    FnNode *target = n->as.call.target;
    if (!target && n->as.call.callee && n->as.call.callee->kind == N_NAME) {
        Sym *s = n->as.call.callee->as.name.sym;
        if (s && (s->kind == SYM_FN || s->constFn)) target = s->fn ? s->fn : s->constFn;
    }
    if (n->as.call.builtinId) refuse_builtin_l(c, n, n->as.call.builtinId);
    if (!target && n->as.call.callee && n->as.call.callee->kind == N_NAME) {
        Sym *s = n->as.call.callee->as.name.sym;
        if (s && s->kind == SYM_HOST)
            tier_error_l(c, n, TIER_STD, s->hostName ? s->hostName : s->name);
        if (s && s->kind == SYM_BUILTIN) refuse_builtin_l(c, n, s->builtinId);
    }
    if (!target && n->as.call.callee && n->as.call.callee->kind == N_MEMBER) {
        Node *m = n->as.call.callee;
        Ty *recv = m->as.member.object ? m->as.member.object->t : NULL;
        if (recv && (recv->k == TY_STRING || recv->k == TY_ARRAY || recv->k == TY_OBJECT ||
                     recv->k == TY_CLASS || recv->k == TY_INTERFACE || recv->k == TY_TUPLE))
            tier_error_l(c, n, TIER_ALLOC, str_fmt("'%s'", m->as.member.prop));
        if (recv && recv->k == TY_NUMBER)
            tier_error_l(c, n, TIER_ALLOC, str_fmt("'%s'", m->as.member.prop));
        tier_error_l(c, n, TIER_STD, str_fmt("'%s'", m->as.member.prop));
    }
    if (!target) {
        if (n->as.call.callee && n->as.call.callee->kind == N_NAME) {
            Sym *s = n->as.call.callee->as.name.sym;
            if (s && s->kind == SYM_FN) target = s->fn;
        }
        if (!target) tier_error_l(c, n, TIER_ALLOC, "a call through a value");
    }
    if (target->params.len != args->len)
        compile_error(n->line, n->col,
                      "the core tier needs every parameter passed explicitly to '%s' "
                      "(default and rest parameters need the alloc tier); pass every "
                      "parameter explicitly, or move this module to the alloc tier",
                      target->name);
    int argc = args->len;
    IrVal *avs = argc ? (IrVal *)calloc((size_t)argc, sizeof(IrVal)) : NULL;
    for (int i = 0; i < argc; i++) {
        Param *p = target->params.data[i];
        IrType want = param_ty_l(c, p);
        Val av = emit_expr(c, args->data[i]);
        if (av.ty == IR_T_VOID)
            compile_error(args->data[i]->line, args->data[i]->col,
                          "a void expression cannot be an argument; call it as a statement, or return a value");
        av = as_ty(c, av, want);
        avs[i] = av.v;
    }
    IrType ret = fn_ret_ty_l(c, target);
    char *name = fn_symbol(target);
    IrVal r = emit_call_instr(c, name, ret, avs, argc, 0);
    free(avs);
    return val(r, ret);
}

static void assign_binding(CL *c, CLBind *b, Val v) {
    if (v.ty == IR_T_VOID) fatal_error("cannot assign a void value");
    v = as_ty(c, v, b->ty);
    store_binding(c, b, v.v);
}

static CLBind *target_binding(CL *c, Node *n) {
    if (n->kind != N_NAME) {
        tier_error_l(c, n, TIER_ALLOC, "this assignment target");
        return NULL;
    }
    Sym *s = n->as.name.sym;
    if (!s) fatal_error("irlower: unresolved assignment target");
    CLBind *b = local_find(c, s->id);
    if (!b) b = global_find(c, s->id);
    if (!b) fatal_error("irlower: no storage for '%s'", s->name);
    return b;
}

static Val emit_lvalue_assign(CL *c, Node *target, Val value) {
    CLBind *b = target_binding(c, target);
    assign_binding(c, b, value);
    return as_ty(c, value, b->ty);
}

static Val emit_expr(CL *c, Node *n) {
    switch (n->kind) {
        case N_NUM: {
            IrType ty = IR_T_F64;
            if (n->t) {
                IrType ct;
                if (core_lookup_l(n->t, &ct) && (ct == IR_T_I64 || ct == IR_T_F64)) ty = ct;
            } else if (!n->as.num.frac) {
                ty = IR_T_I64;
            }
            if (ty == IR_T_I64) return val(const_i64(c, (long long)n->as.num.value), IR_T_I64);
            return val(const_f64(c, n->as.num.value), IR_T_F64);
        }
        case N_BOOL:
            return val(const_bool(c, n->as.boolean.value), IR_T_I1);
        case N_NAME: {
            Sym *s = n->as.name.sym;
            if (!s) fatal_error("irlower: unresolved name");
            if (s->kind == SYM_FN || s->kind == SYM_CLASS || s->kind == SYM_MODULE ||
                s->kind == SYM_INTERFACE || s->kind == SYM_ALIAS)
                tier_error_l(c, n, TIER_ALLOC, str_fmt("'%s' as a value", s->name));
            if (s->kind == SYM_HOST)
                tier_error_l(c, n, TIER_STD, s->hostName ? s->hostName : s->name);
            if (s->kind == SYM_BUILTIN) refuse_builtin_l(c, n, s->builtinId);
            CLBind *b = local_find(c, s->id);
            if (!b) b = global_find(c, s->id);
            if (!b) {
                if (s->constValue) {
                    if (s->constValue->k == CV_NUM) {
                        if (s->constValue->num == (double)(long long)s->constValue->num &&
                            s->ty && s->ty->k == TY_NUMBER && s->ty->bits > 0)
                            return val(const_i64(c, (long long)s->constValue->num), IR_T_I64);
                        return val(const_f64(c, s->constValue->num), IR_T_F64);
                    }
                    if (s->constValue->k == CV_BOOL)
                        return val(const_bool(c, s->constValue->boolean), IR_T_I1);
                }
                compile_error(n->line, n->col,
                              "'%s' has no core storage; give it a scalar type, or move this module to the alloc tier",
                              s->name);
            }
            return val(load_binding(c, b), b->ty);
        }
        case N_STR:
        case N_TEMPLATE:
            tier_error_l(c, n, TIER_ALLOC, "a string");
            break;
        case N_ARRAY:
            tier_error_l(c, n, TIER_ALLOC, "an array literal");
            break;
        case N_OBJECT:
            tier_error_l(c, n, TIER_ALLOC, "an object literal");
            break;
        case N_FN:
            tier_error_l(c, n, TIER_ALLOC, "a function value");
            break;
        case N_NEW:
            tier_error_l(c, n, TIER_ALLOC, "'new'");
            break;
        case N_NULL:
        case N_UNDEF:
            tier_error_l(c, n, TIER_ALLOC, "'null' or 'undefined'");
            break;
        case N_CALL:
            return emit_call(c, n);
        case N_MEMBER:
            tier_error_l(c, n, TIER_ALLOC, str_fmt("'.%s'", n->as.member.prop));
            break;
        case N_INDEX:
            tier_error_l(c, n, TIER_ALLOC, "indexing");
            break;
        case N_UNARY: {
            UnOp op = n->as.unary.op;
            if (op == OP_TYPEOF) tier_error_l(c, n, TIER_ALLOC, "'typeof'");
            if (op == OP_DELETE) tier_error_l(c, n, TIER_ALLOC, "'delete'");
            if (op == OP_INC || op == OP_DEC) {
                CLBind *b = target_binding(c, n->as.unary.arg);
                Val old = val(load_binding(c, b), b->ty);
                IrVal nv;
                if (b->ty == IR_T_F64) {
                    IrVal one = const_f64(c, 1.0);
                    nv = binop(c, op == OP_INC ? IR_FADD : IR_FSUB, IR_T_F64, old.v, one);
                } else {
                    IrVal one = const_i64(c, 1);
                    nv = binop(c, op == OP_INC ? IR_ADD : IR_SUB, IR_T_I64, old.v, one);
                }
                store_binding(c, b, nv);
                return val(nv, b->ty);
            }
            Val a = emit_expr(c, n->as.unary.arg);
            if (op == OP_NOT) {
                Val b = as_bool(c, a);
                IrVal one = const_bool(c, true);
                return val(binop(c, IR_XOR, IR_T_I1, b.v, one), IR_T_I1);
            }
            if (op == OP_NEG) {
                if (a.ty == IR_T_F64) return val(iv(ir_unary(&c->b, IR_FNEG, a.v)), IR_T_F64);
                a = as_ty(c, a, IR_T_I64);
                IrVal zero = const_i64(c, 0);
                return val(binop(c, IR_SUB, IR_T_I64, zero, a.v), IR_T_I64);
            }
            if (op == OP_BNOT) {
                a = as_ty(c, a, IR_T_I64);
                IrVal allones = const_i64(c, -1);
                return val(binop(c, IR_XOR, IR_T_I64, a.v, allones), IR_T_I64);
            }
            tier_error_l(c, n, TIER_ALLOC, "this unary operator");
            break;
        }
        case N_POSTFIX: {
            CLBind *b = target_binding(c, n->as.postfix.arg);
            Val old = val(load_binding(c, b), b->ty);
            IrVal nv;
            if (b->ty == IR_T_F64) {
                IrVal one = const_f64(c, 1.0);
                nv = binop(c, n->as.postfix.op == OP_INC ? IR_FADD : IR_FSUB, IR_T_F64, old.v, one);
            } else {
                IrVal one = const_i64(c, 1);
                nv = binop(c, n->as.postfix.op == OP_INC ? IR_ADD : IR_SUB, IR_T_I64, old.v, one);
            }
            store_binding(c, b, nv);
            return old;
        }
        case N_BINARY: {
            BinOp op = n->as.binary.op;
            Val l = emit_expr(c, n->as.binary.left);
            Val r = emit_expr(c, n->as.binary.right);
            if (l.ty == IR_T_VOID || r.ty == IR_T_VOID)
                tier_error_l(c, n, TIER_ALLOC, "an operator on void");
            bool cmp = op == OP_LT || op == OP_GT || op == OP_LE || op == OP_GE ||
                       op == OP_EQ || op == OP_NE || op == OP_SEQ || op == OP_SNE;
            if (cmp) {
                bool eq_op = op == OP_EQ || op == OP_NE || op == OP_SEQ || op == OP_SNE;
                IrType common = (l.ty == IR_T_F64 || r.ty == IR_T_F64) ? IR_T_F64
                                : (l.ty == IR_T_I1 && r.ty == IR_T_I1 && eq_op) ? IR_T_I1
                                                                                : IR_T_I64;
                l = as_ty(c, l, common);
                r = as_ty(c, r, common);
                if (common == IR_T_F64) {
                    IrPred pred = op == OP_LT ? IR_FCMP_OLT : op == OP_GT ? IR_FCMP_OGT
                                  : op == OP_LE ? IR_FCMP_OLE : op == OP_GE ? IR_FCMP_OGE
                                  : (op == OP_NE || op == OP_SNE) ? IR_FCMP_ONE : IR_FCMP_OEQ;
                    return val(fcmp_e(c, pred, l.v, r.v), IR_T_I1);
                }
                IrPred pred = op == OP_LT ? IR_ICMP_SLT : op == OP_GT ? IR_ICMP_SGT
                              : op == OP_LE ? IR_ICMP_SLE : op == OP_GE ? IR_ICMP_SGE
                              : (op == OP_NE || op == OP_SNE) ? IR_ICMP_NE : IR_ICMP_EQ;
                return val(icmp_e(c, pred, l.v, r.v), IR_T_I1);
            }
            IrType res;
            if (n->t && core_lookup_l(n->t, &res) && (res == IR_T_I64 || res == IR_T_F64)) {
                // as typed
            } else {
                res = (l.ty == IR_T_F64 || r.ty == IR_T_F64) ? IR_T_F64 : IR_T_I64;
            }
            l = as_ty(c, l, res);
            r = as_ty(c, r, res);
            if (res == IR_T_F64) {
                IrOp iop;
                if (op == OP_ADD) iop = IR_FADD;
                else if (op == OP_SUB) iop = IR_FSUB;
                else if (op == OP_MUL) iop = IR_FMUL;
                else if (op == OP_DIV) iop = IR_FDIV;
                else if (op == OP_MOD) iop = IR_FREM;
                else { tier_error_l(c, n, TIER_ALLOC, "this operator on a double"); iop = IR_FADD; }
                return val(binop(c, iop, IR_T_F64, l.v, r.v), IR_T_F64);
            }
            IrOp iop;
            if (op == OP_ADD) iop = IR_ADD;
            else if (op == OP_SUB) iop = IR_SUB;
            else if (op == OP_MUL) iop = IR_MUL;
            else if (op == OP_DIV) iop = IR_SDIV;
            else if (op == OP_MOD) iop = IR_SREM;
            else if (op == OP_BAND) iop = IR_AND;
            else if (op == OP_BOR) iop = IR_OR;
            else if (op == OP_BXOR) iop = IR_XOR;
            else if (op == OP_SHL) iop = IR_SHL;
            else if (op == OP_SHR) iop = IR_ASHR;
            else if (op == OP_USHR) iop = IR_LSHR;
            else { tier_error_l(c, n, TIER_ALLOC, "this operator"); iop = IR_ADD; }
            return val(binop(c, iop, IR_T_I64, l.v, r.v), IR_T_I64);
        }
        case N_LOGICAL: {
            BinOp op = n->as.logical.op;
            if (op != OP_AND && op != OP_OR)
                tier_error_l(c, n, TIER_ALLOC, "this logical operator");
            Val l = as_bool(c, emit_expr(c, n->as.logical.left));
            IrVal slot = entry_slot(c, IR_T_I1);
            store_slot(c, IR_T_I1, l.v, slot);
            IrBlock *rhs = new_block(c);
            IrBlock *end = new_block(c);
            if (op == OP_AND) ir_condbr(&c->b, l.v, rhs, end);
            else ir_condbr(&c->b, l.v, end, rhs);
            at_block(c, rhs);
            Val r = as_bool(c, emit_expr(c, n->as.logical.right));
            store_slot(c, IR_T_I1, r.v, slot);
            ir_br(&c->b, end);
            at_block(c, end);
            return val(load_slot(c, IR_T_I1, slot), IR_T_I1);
        }
        case N_TERNARY: {
            Val cond = as_bool(c, emit_expr(c, n->as.ternary.cond));
            IrType rt = type_of_l(c, n, "a conditional expression");
            IrVal slot = entry_slot(c, rt);
            IrBlock *lthen = new_block(c);
            IrBlock *lelse = new_block(c);
            IrBlock *lend = new_block(c);
            ir_condbr(&c->b, cond.v, lthen, lelse);
            at_block(c, lthen);
            Val a = as_ty(c, emit_expr(c, n->as.ternary.then), rt);
            store_slot(c, rt, a.v, slot);
            ir_br(&c->b, lend);
            at_block(c, lelse);
            Val b = as_ty(c, emit_expr(c, n->as.ternary.els), rt);
            store_slot(c, rt, b.v, slot);
            ir_br(&c->b, lend);
            at_block(c, lend);
            return val(load_slot(c, rt, slot), rt);
        }
        case N_ASSIGN: {
            if (n->as.assign.op != OP_ASSIGN && !n->as.assign.compound)
                tier_error_l(c, n, TIER_ALLOC, "this compound assignment");
            Val v = emit_expr(c, n->as.assign.value);
            return emit_lvalue_assign(c, n->as.assign.target, v);
        }
        case N_AS: {
            Val v = emit_expr(c, n->as.asExpr.expr);
            IrType want;
            Ty *t = n->as.asExpr.ann ? ann_to_ty(n->as.asExpr.ann) : NULL;
            if (t && core_lookup_l(t, &want) && want != IR_T_VOID) return as_ty(c, v, want);
            return v;
        }
        case N_OPT_CHAIN:
            tier_error_l(c, n, TIER_ALLOC, "optional chaining");
            break;
        default:
            break;
    }
    compile_error(n->line, n->col,
                  "this expression is not part of the core tier (no-std); it needs "
                  "the alloc tier");
    return val(IR_NOVAL, IR_T_VOID);
}

static bool emit_block(CL *c, NodeVec *items) {
    for (int i = 0; i < items->len; i++)
        if (emit_stmt(c, items->data[i])) return true;
    return false;
}

static void push_loop(CL *c, int brk, int cont) {
    if (c->nloops == c->caploops) {
        int old = c->caploops;
        c->caploops = old ? old * 2 : 8;
        c->break_blk = (int *)realloc(c->break_blk, (size_t)c->caploops * sizeof(int));
        c->cont_blk = (int *)realloc(c->cont_blk, (size_t)c->caploops * sizeof(int));
    }
    c->break_blk[c->nloops] = brk;
    c->cont_blk[c->nloops] = cont;
    c->nloops++;
}

static void pop_loop(CL *c) { c->nloops--; }

static bool emit_if(CL *c, Node *n) {
    Val cond = as_bool(c, emit_expr(c, n->as.ifs.cond));
    IrBlock *lthen = new_block(c);
    IrBlock *lelse = n->as.ifs.els ? new_block(c) : NULL;
    IrBlock *lend = new_block(c);
    ir_condbr(&c->b, cond.v, lthen, lelse ? lelse : lend);
    at_block(c, lthen);
    bool tterm = emit_stmt(c, n->as.ifs.then);
    if (!tterm) ir_br(&c->b, lend);
    bool eterm = false;
    if (lelse) {
        at_block(c, lelse);
        eterm = emit_stmt(c, n->as.ifs.els);
        if (!eterm) ir_br(&c->b, lend);
    }
    if (tterm && eterm) {
        at_block(c, lend);
        ir_unreachable(&c->b);
        return true;
    }
    at_block(c, lend);
    return false;
}

static bool emit_loop_while(CL *c, Node *n) {
    IrBlock *lcond = new_block(c);
    IrBlock *lbody = new_block(c);
    IrBlock *lend = new_block(c);
    ir_br(&c->b, lcond);
    at_block(c, lcond);
    Val cond = as_bool(c, emit_expr(c, n->as.whileLoop.cond));
    ir_condbr(&c->b, cond.v, lbody, lend);
    at_block(c, lbody);
    push_loop(c, block_index(lend), block_index(lcond));
    bool term = emit_stmt(c, n->as.whileLoop.body);
    pop_loop(c);
    if (!term) ir_br(&c->b, lcond);
    at_block(c, lend);
    return false;
}

static bool emit_loop_dowhile(CL *c, Node *n) {
    IrBlock *lbody = new_block(c);
    IrBlock *lcond = new_block(c);
    IrBlock *lend = new_block(c);
    ir_br(&c->b, lbody);
    at_block(c, lbody);
    push_loop(c, block_index(lend), block_index(lcond));
    bool term = emit_stmt(c, n->as.doWhile.body);
    pop_loop(c);
    if (!term) ir_br(&c->b, lcond);
    at_block(c, lcond);
    Val cond = as_bool(c, emit_expr(c, n->as.doWhile.cond));
    ir_condbr(&c->b, cond.v, lbody, lend);
    at_block(c, lend);
    return false;
}

static bool emit_loop_for(CL *c, Node *n) {
    IrBlock *linit = new_block(c);
    IrBlock *lcond = new_block(c);
    IrBlock *lbody = new_block(c);
    IrBlock *lupdate = new_block(c);
    IrBlock *lend = new_block(c);
    ir_br(&c->b, linit);
    at_block(c, linit);
    if (n->as.forLoop.init) {
        if (emit_stmt(c, n->as.forLoop.init)) return true;
    }
    ir_br(&c->b, lcond);
    at_block(c, lcond);
    if (n->as.forLoop.cond) {
        Val cond = as_bool(c, emit_expr(c, n->as.forLoop.cond));
        ir_condbr(&c->b, cond.v, lbody, lend);
    } else {
        ir_br(&c->b, lbody);
    }
    at_block(c, lbody);
    push_loop(c, block_index(lend), block_index(lupdate));
    bool term = emit_stmt(c, n->as.forLoop.body);
    pop_loop(c);
    if (!term) ir_br(&c->b, lupdate);
    at_block(c, lupdate);
    if (n->as.forLoop.update) emit_expr(c, n->as.forLoop.update);
    ir_br(&c->b, lcond);
    at_block(c, lend);
    return false;
}

static bool emit_stmt(CL *c, Node *n) {
    switch (n->kind) {
        case N_EMPTY:
            return false;
        case N_BLOCK:
            return emit_block(c, &n->as.block.items);
        case N_EXPR_STMT:
            emit_expr(c, n->as.exprStmt.expr);
            return false;
        case N_DECL: {
            Sym *s = n->as.decl.sym;
            Ty *t = n->as.decl.ann ? ann_to_ty(n->as.decl.ann) : (s ? s->ty : NULL);
            if (!t) t = n->as.decl.init ? n->as.decl.init->t : NULL;
            IrType ty = need_ty_l(c, t, n, "a variable's type");
            CLBind *b = local_find(c, s->id);
            if (!b) {
                IrBlock *save = c->cur;
                at_block(c, ir_func_entry(c->fn));
                IrVal slot = make_slot(c, ty);
                at_block(c, save);
                local_add(c, s->id, ty, slot);
                b = local_find(c, s->id);
            }
            if (n->as.decl.init) {
                Val v = emit_expr(c, n->as.decl.init);
                assign_binding(c, b, v);
            } else {
                IrVal z = ty == IR_T_F64 ? const_f64(c, 0.0)
                          : ty == IR_T_I1 ? const_bool(c, false)
                                          : const_i64(c, 0);
                store_slot(c, ty, z, b->slot);
            }
            return false;
        }
        case N_FN_DECL:
            tier_error_l(c, n, TIER_ALLOC, "a nested function");
            return false;
        case N_IF:
            return emit_if(c, n);
        case N_WHILE:
            return emit_loop_while(c, n);
        case N_DO_WHILE:
            return emit_loop_dowhile(c, n);
        case N_FOR:
            return emit_loop_for(c, n);
        case N_BREAK:
        case N_CONTINUE: {
            if (n->as.jump.label)
                compile_error(n->line, n->col,
                              "labelled break/continue is not available in the core tier; use an unlabelled 'break' or 'continue', or move this module to the alloc tier");
            if (c->nloops == 0)
                compile_error(n->line, n->col,
                              "'break'/'continue' outside a loop; move it inside a loop");
            int idx = n->kind == N_BREAK ? c->break_blk[c->nloops - 1]
                                         : c->cont_blk[c->nloops - 1];
            ir_br(&c->b, c->fn->blocks[idx]);
            return true;
        }
        case N_RETURN: {
            if (c->retTy == IR_T_VOID) {
                ir_ret_void(&c->b);
                return true;
            }
            Node *arg = n->as.ret.arg;
            if (!arg) compile_error(n->line, n->col, "a non-void function must return a value");
            Val v = as_ty(c, emit_expr(c, arg), c->retTy);
            ir_ret(&c->b, v.v);
            return true;
        }
        case N_THROW:
            tier_error_l(c, n, TIER_ALLOC, "'throw'");
            return false;
        case N_TRY:
            tier_error_l(c, n, TIER_ALLOC, "'try'");
            return false;
        case N_FOR_OF:
            tier_error_l(c, n, TIER_ALLOC, "'for ... of'");
            return false;
        case N_SWITCH:
            compile_error(n->line, n->col,
                          "'switch' is not implemented in the core tier; use an if/else chain, or move this module to the alloc tier");
            return false;
        case N_DESTRUCTURE:
            tier_error_l(c, n, TIER_ALLOC, "destructuring");
            return false;
        case N_DEFER:
            tier_error_l(c, n, TIER_ALLOC, "'defer'");
            return false;
        case N_LABEL:
            compile_error(n->line, n->col,
                          "a labelled statement is not available in the core tier; remove the label, or move this module to the alloc tier");
            return false;
        case N_CLASS_DECL:
        case N_IFACE_DECL:
        case N_TYPE_ALIAS:
        case N_EXTERN_DECL:
            tier_error_l(c, n, TIER_ALLOC, "this declaration");
            return false;
        default:
            break;
    }
    compile_error(n->line, n->col,
                  "this statement is not part of the core tier (no-std); it needs the alloc tier");
    return false;
}

static void emit_default_ret(CL *c) {
    if (c->retTy == IR_T_VOID) {
        ir_ret_void(&c->b);
        return;
    }
    IrVal z = c->retTy == IR_T_F64 ? const_f64(c, 0.0)
              : c->retTy == IR_T_I1 ? const_bool(c, false)
                                    : const_i64(c, 0);
    ir_ret(&c->b, z);
}

// A declaration anywhere in a function body gets its alloca in the entry block
// before the body starts. The bindings are recorded then; the declaration
// statement itself only initialises the slot.
static void prescan_decls(CL *c, Node *n);
static void prescan_stmt_children(CL *c, Node *n) {
    if (!n) return;
    switch (n->kind) {
        case N_BLOCK:
            for (int i = 0; i < n->as.block.items.len; i++)
                prescan_decls(c, n->as.block.items.data[i]);
            break;
        case N_IF:
            prescan_decls(c, n->as.ifs.then);
            prescan_decls(c, n->as.ifs.els);
            break;
        case N_WHILE:
            prescan_decls(c, n->as.whileLoop.body);
            break;
        case N_DO_WHILE:
            prescan_decls(c, n->as.doWhile.body);
            break;
        case N_FOR:
            prescan_decls(c, n->as.forLoop.init);
            prescan_decls(c, n->as.forLoop.body);
            break;
        default:
            break;
    }
}

static void prescan_decls(CL *c, Node *n) {
    if (!n) return;
    if (n->kind == N_DECL) {
        Sym *s = n->as.decl.sym;
        Ty *t = n->as.decl.ann ? ann_to_ty(n->as.decl.ann) : (s ? s->ty : NULL);
        if (!t) t = n->as.decl.init ? n->as.decl.init->t : NULL;
        IrType ty = need_ty_l(c, t, n, "a variable's type");
        if (local_find(c, s->id)) return;
        IrBlock *save = c->cur;
        at_block(c, ir_func_entry(c->fn));
        IrVal slot = make_slot(c, ty);
        at_block(c, save);
        local_add(c, s->id, ty, slot);
        return;
    }
    prescan_stmt_children(c, n);
}

// Top-level declarations in a core program are globals; only declarations
// inside nested statements are locals of the entry function.
static void prescan_entry_decls(CL *c, Node *n) {
    if (!n) return;
    if (n->kind == N_DECL) return;
    prescan_stmt_children(c, n);
}

static void lower_function(CL *c, FnNode *src) {
    IrFunc *fn = ir_module_find_func(c->m, fn_symbol(src));
    c->fn = fn;
    ir_builder_init(&c->b, c->m, fn);
    at_block(c, ir_func_entry(fn));
    c->nlocals = 0;
    c->nloops = 0;
    c->retTy = fn->sig->ret;
    for (int i = 0; i < src->params.len; i++) {
        Param *p = src->params.data[i];
        if (p->rest || p->def) {
            compile_error(p->line ? p->line : src->line, p->col ? p->col : src->col,
                          "'%s' uses a default or rest parameter, which needs the alloc tier; pass every argument explicitly, or move this module to the alloc tier",
                          src->name);
        }
        IrType ty = fn->sig->params[i];
        IrVal slot = make_slot(c, ty);
        local_add(c, p->sym->id, ty, slot);
        store_slot(c, ty, fn->params[i], slot);
    }
    prescan_decls(c, src->body);
    bool term = emit_stmt(c, src->body);
    if (!term) emit_default_ret(c);
}

static IrVal c2_i32_zero(CL *c) {
    IrVal z = const_i64(c, 0);
    return conv(c, IR_TRUNC, z, IR_T_I32);
}

static void lower_entry(CL *c, FnNode *mainfn) {
    IrFunc *fn = ir_module_func(c->m, "main", ir_sig0(c->m, IR_T_I32), false);
    c->fn = fn;
    ir_builder_init(&c->b, c->m, fn);
    at_block(c, ir_func_entry(fn));
    c->nlocals = 0;
    c->nloops = 0;
    c->retTy = IR_T_I32;
    for (int mi = 0; mi < c->prog->initOrder.len; mi++) {
        Module *mm = c->prog->initOrder.data[mi];
        for (int i = 0; i < mm->body.len; i++)
            prescan_entry_decls(c, mm->body.data[i]);
    }
    bool term = false;
    for (int mi = 0; mi < c->prog->initOrder.len && !term; mi++) {
        Module *mm = c->prog->initOrder.data[mi];
        for (int i = 0; i < mm->body.len && !term; i++) {
            Node *st = mm->body.data[i];
            if (st->kind == N_FN_DECL) continue;
            if (st->kind == N_DECL) {
                Sym *s = st->as.decl.sym;
                CLBind *b = global_find(c, s->id);
                if (st->as.decl.init) {
                    Val v = emit_expr(c, st->as.decl.init);
                    assign_binding(c, b, v);
                }
                continue;
            }
            if (st->kind == N_EXTERN_DECL || st->kind == N_CLASS_DECL ||
                st->kind == N_IFACE_DECL || st->kind == N_TYPE_ALIAS)
                tier_error_l(c, st, TIER_ALLOC, "this declaration");
            term = emit_stmt(c, st);
        }
    }
    if (!term) {
        if (mainfn) {
            if (mainfn->params.len != 0)
                compile_error(mainfn->line, mainfn->col,
                              "'main' in a core program takes no parameters; remove the parameters from 'main'");
            IrFunc *mf = ir_module_find_func(c->m, fn_symbol(mainfn));
            IrType rt = mf ? mf->sig->ret : fn_ret_ty_l(c, mainfn);
            IrVal exit = const_i64(c, 0);
            if (rt != IR_T_VOID) {
                IrVal r = iv(ir_call(&c->b, fn_symbol(mainfn), mf->sig, NULL, 0, 0));
                if (rt == IR_T_I64) exit = conv(c, IR_TRUNC, r, IR_T_I32);
                else if (rt == IR_T_I1) exit = conv(c, IR_ZEXT, r, IR_T_I32);
                else if (rt == IR_T_F64) {
                    IrVal t = conv(c, IR_FPTOSI, r, IR_T_I64);
                    exit = conv(c, IR_TRUNC, t, IR_T_I32);
                }
            } else {
                ir_call(&c->b, fn_symbol(mainfn), mf->sig, NULL, 0, 0);
            }
            ir_ret(&c->b, exit);
        } else {
            ir_ret(&c->b, c2_i32_zero(c));
        }
    }
}

static void lower_cleanup(CL *c) {
    free(c->locals);
    free(c->globals);
    free(c->break_blk);
    free(c->cont_blk);
}

IrModule *ir_lower_core(Analyzed *a, int tier) {
    CL c;
    memset(&c, 0, sizeof c);
    c.a = a;
    c.prog = a->prog;
    c.tier = tier;
    c.mod = c.prog->mainModule;
    c.m = ir_module_new();
    c.m->core_tier = true;
    if (tier != TIER_CORE)
        compile_error(0, 0,
                      "the alloc tier is not implemented in this build: only core and std "
                      "are available; choose the core or std tier");
    module_init_order(c.prog);

    FnNode *mainfn = NULL;
    for (int i = 0; i < c.mod->body.len; i++) {
        Node *st = c.mod->body.data[i];
        if (st->kind == N_FN_DECL && strcmp(st->as.fnDecl.fn->name, "main") == 0)
            mainfn = st->as.fnDecl.fn;
    }
    for (int mi = 0; mi < c.prog->initOrder.len; mi++) {
        Module *mm = c.prog->initOrder.data[mi];
        for (int i = 0; i < mm->body.len; i++) {
            Node *st = mm->body.data[i];
            if (st->kind != N_DECL) continue;
            Sym *s = st->as.decl.sym;
            Ty *t = st->as.decl.ann ? ann_to_ty(st->as.decl.ann)
                                    : (st->as.decl.init ? st->as.decl.init->t : NULL);
            if (!t) t = st->as.decl.sym ? st->as.decl.sym->ty : NULL;
            IrType ct = need_ty_l(&c, t, st, "a variable's type");
            global_add(&c, s->id, ct);
        }
    }
    for (int mi = 0; mi < c.prog->initOrder.len; mi++) {
        Module *mm = c.prog->initOrder.data[mi];
        for (int i = 0; i < mm->body.len; i++) {
            Node *st = mm->body.data[i];
            if (st->kind != N_FN_DECL) continue;
            FnNode *fn = st->as.fnDecl.fn;
            IrType ret = fn_ret_ty_l(&c, fn);
            IrType *pts = NULL;
            int np = fn->params.len;
            if (np > 0) {
                pts = (IrType *)calloc((size_t)np, sizeof(IrType));
                for (int k = 0; k < np; k++) pts[k] = param_ty_l(&c, fn->params.data[k]);
            }
            if (!ir_module_find_func(c.m, fn_symbol(fn)))
                ir_module_func(c.m, fn_symbol(fn), ir_sig(c.m, ret, (uint32_t)np, pts, false),
                               false);
            free(pts);
        }
    }
    for (int mi = 0; mi < c.prog->initOrder.len; mi++) {
        Module *mm = c.prog->initOrder.data[mi];
        for (int i = 0; i < mm->body.len; i++) {
            Node *st = mm->body.data[i];
            if (st->kind == N_FN_DECL) lower_function(&c, st->as.fnDecl.fn);
        }
    }
    lower_entry(&c, mainfn);
    lower_cleanup(&c);
    return c.m;
}

char *ir_lower_core_text(Analyzed *a, int tier) {
    IrModule *m = ir_lower_core(a, tier);
    if (!m) return NULL;
    char *text = ir_module_text(m);
    ir_module_free(m);
    return text;
}
