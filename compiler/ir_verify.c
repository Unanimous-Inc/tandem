#include "ir_verify.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const IrInst *inst;
    const IrBlock *block;
    uint32_t pos; // instruction index in block; 0 for a parameter
    IrType type;
    bool is_param;
    bool defined;
} VDef;

typedef struct {
    const IrModule *mod;
    const IrFunc *func;
    const IrBlock **blocks;
    uint32_t nblocks;
    uint32_t *pos_of; // instruction index of a block pointer (by block index)
    VDef *vals;
    uint32_t nvals;
    uint64_t *dom; // dom[b * words + w]
    bool *reach;
    uint32_t words;
    const IrBlock **preds; // preds[b*nblocks + i]? sparse lists below
    uint32_t *npreds;
    const IrBlock ***pred_list;
    IrVerifyError *err;
} VCtx;

static bool fail(VCtx *c, const char *diag, const IrBlock *b, const char *fmt,
                 ...) {
    if (!c->err) return false;
    IrVerifyError *e = c->err;
    memset(e, 0, sizeof(*e));
    snprintf(e->diag, sizeof(e->diag), "%s", diag);
    if (c->func) snprintf(e->func, sizeof(e->func), "%s", c->func->name);
    if (b) snprintf(e->block, sizeof(e->block), "%s", b->label);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e->msg, sizeof(e->msg), fmt, ap);
    va_end(ap);
    return false;
}

static int block_index(VCtx *c, const IrBlock *b) {
    for (uint32_t i = 0; i < c->nblocks; i++)
        if (c->blocks[i] == b) return (int)i;
    return -1;
}

static bool is_pow2(uint32_t v) { return v && (v & (v - 1)) == 0; }

static const VDef *val_def(VCtx *c, IrVal v) {
    if (v == IR_NOVAL || v >= c->nvals) return NULL;
    if (!c->vals[v].defined) return NULL;
    return &c->vals[v];
}

static bool get_val(VCtx *c, const IrBlock *b, IrVal v, const char *what,
                    const VDef **out) {
    const VDef *d = val_def(c, v);
    if (!d) {
        fail(c, "undefined-value", b, "%s uses undefined value %%%u", what, v);
        return false;
    }
    if (d->type == IR_T_VOID) {
        fail(c, "operand-type", b, "%s uses value %%%u, which has void type",
             what, v);
        return false;
    }
    *out = d;
    return true;
}

static bool get_typed(VCtx *c, const IrBlock *b, IrVal v, IrType want,
                      const char *what, const VDef **out) {
    if (!get_val(c, b, v, what, out)) return false;
    if (out && (*out)->type != want) {
        fail(c, "operand-type", b, "%s expects %s, value %%%u is %s", what,
             ir_type_name(want), v, ir_type_name((*out)->type));
        return false;
    }
    return true;
}

static bool same_type(VCtx *c, const IrBlock *b, IrVal a, IrVal bb,
                      const char *opname, IrType *type_out) {
    const VDef *da, *db;
    if (!get_val(c, b, a, opname, &da)) return false;
    if (!get_val(c, b, bb, opname, &db)) return false;
    if (da->type != db->type) {
        fail(c, "operand-type", b,
             "%s operands must have the same type: %%%u is %s, %%%u is %s",
             opname, a, ir_type_name(da->type), bb, ir_type_name(db->type));
        return false;
    }
    *type_out = da->type;
    return true;
}

static bool check_align(VCtx *c, const IrBlock *b, uint32_t align,
                        uint32_t width, const char *what) {
    if (align == 0) return true;
    if (!is_pow2(align)) {
        fail(c, "alignment", b, "%s alignment %u is not a power of two", what,
             align);
        return false;
    }
    if (width && align > width) {
        fail(c, "alignment", b, "%s alignment %u exceeds its width %u", what,
             align, width);
        return false;
    }
    return true;
}

static bool block_dominates(VCtx *c, int def, int use) {
    if (def == use) return true;
    if (def < 0 || use < 0) return false;
    if (!c->reach[def] || !c->reach[use]) return false;
    return (c->dom[(uint32_t)use * c->words + (uint32_t)def / 64] >>
            ((uint32_t)def % 64)) &
           1;
}

// Checks dominance of a normal operand use at position `pos` in block `b`.
static bool check_use_dom(VCtx *c, const IrBlock *b, uint32_t bidx,
                          const VDef *d, uint32_t pos, IrVal v,
                          const char *what) {
    if (d->is_param) return true;
    if (d->block == b) {
        if (d->pos >= pos) {
            fail(c, "use-before-def", b,
                 "%s uses value %%%u before its definition (defined at "
                 "instruction %u, used at %u)",
                 what, v, d->pos, pos);
            return false;
        }
        return true;
    }
    int didx = block_index(c, d->block);
    if (!block_dominates(c, didx, (int)bidx)) {
        fail(c, "dominance", b,
             "%s uses value %%%u from block %s, which does not dominate %s",
             what, v, d->block ? d->block->label : "?", b->label);
        return false;
    }
    return true;
}

static bool func_blocks_wellformed(VCtx *c) {
    const IrFunc *f = c->func;
    c->nblocks = f->nblocks;
    c->blocks = calloc(c->nblocks ? c->nblocks : 1, sizeof(*c->blocks));
    if (!c->blocks) return false;
    for (uint32_t i = 0; i < f->nblocks; i++) {
        c->blocks[i] = f->blocks[i];
        if (!c->blocks[i]) return fail(c, "empty-function", NULL,
                                       "block %u is null", i);
    }
    for (uint32_t i = 0; i < c->nblocks; i++) {
        for (uint32_t j = i + 1; j < c->nblocks; j++) {
            if (strcmp(c->blocks[i]->label, c->blocks[j]->label) == 0)
                return fail(c, "duplicate-block", c->blocks[j],
                            "label %s appears twice", c->blocks[j]->label);
        }
    }
    return true;
}

static bool collect_vals(VCtx *c) {
    const IrFunc *f = c->func;
    // Parameters take ids 0 .. nparams-1 in declaration order.
    if (f->nparams != (f->sig ? f->sig->nparams : 0))
        return fail(c, "value-id", NULL,
                    "function declares %u parameter values but its signature "
                    "has %u parameters",
                    f->nparams, f->sig ? f->sig->nparams : 0);
    for (uint32_t i = 0; i < f->nparams; i++) {
        if (f->params[i] != i)
            return fail(c, "value-id", NULL,
                        "parameter %u has id %%%u, expected %%%u", i,
                        f->params[i], i);
    }
    uint32_t max = f->nparams;
    uint32_t next = f->nparams;
    for (uint32_t bi = 0; bi < c->nblocks; bi++) {
        const IrBlock *b = c->blocks[bi];
        const IrInst *in = b->first;
        while (in) {
            if (in->id != IR_NOVAL) {
                if (in->id != next)
                    return fail(c, "value-id", b,
                                "value %%%u is out of order; expected %%%u",
                                in->id, next);
                next++;
                if (in->id >= max) max = in->id + 1;
            }
            in = in->next;
        }
    }
    c->nvals = max;
    c->vals = calloc(c->nvals ? c->nvals : 1, sizeof(*c->vals));
    if (!c->vals) return false;
    for (uint32_t i = 0; i < f->nparams; i++) {
        c->vals[i].defined = true;
        c->vals[i].is_param = true;
        c->vals[i].type = f->sig->params[i];
        c->vals[i].block = NULL;
    }
    for (uint32_t bi = 0; bi < c->nblocks; bi++) {
        const IrBlock *b = c->blocks[bi];
        const IrInst *in = b->first;
        uint32_t pos = 0;
        while (in) {
            if (in->id != IR_NOVAL) {
                if (in->id >= c->nvals)
                    return fail(c, "value-id", b,
                                "value %%%u is out of range", in->id);
                if (c->vals[in->id].defined)
                    return fail(c, "duplicate-value", b,
                                "value %%%u is defined twice", in->id);
                c->vals[in->id].defined = true;
                c->vals[in->id].inst = in;
                c->vals[in->id].block = b;
                c->vals[in->id].pos = pos;
                c->vals[in->id].type = in->type;
            }
            pos++;
            in = in->next;
        }
    }
    return true;
}

static bool add_pred(VCtx *c, uint32_t *cap, int di, const IrBlock *b) {
    for (uint32_t q = 0; q < c->npreds[di]; q++)
        if (c->pred_list[di][q] == b) return true;
    if (c->npreds[di] == cap[di]) {
        uint32_t nc = cap[di] ? cap[di] * 2 : 4;
        const IrBlock **np = realloc(c->pred_list[di], nc * sizeof(*np));
        if (!np) return false;
        c->pred_list[di] = np;
        cap[di] = nc;
    }
    c->pred_list[di][c->npreds[di]++] = b;
    return true;
}

static bool build_cfg(VCtx *c) {
    uint32_t n = c->nblocks;
    c->npreds = calloc(n ? n : 1, sizeof(*c->npreds));
    c->pred_list = calloc(n ? n : 1, sizeof(*c->pred_list));
    if (!c->npreds || !c->pred_list) return false;
    uint32_t *cap = calloc(n ? n : 1, sizeof(*cap));
    if (!cap) return false;
    for (uint32_t bi = 0; bi < n; bi++) {
        const IrBlock *b = c->blocks[bi];
        const IrInst *t = b->last;
        if (!t || !ir_op_is_terminator(t->op)) continue;
        if (t->op == IR_BR) {
            int di = t->u.br.dest ? block_index(c, t->u.br.dest) : -1;
            if (di < 0) {
                fail(c, "branch-target", b,
                     "terminator names a block that is not in function %s",
                     c->func->name);
                free(cap);
                return false;
            }
            if (!add_pred(c, cap, di, b)) { free(cap); return false; }
        } else if (t->op == IR_CONDBR) {
            const IrBlock *targets[2] = {t->u.condbr.t, t->u.condbr.f};
            for (int k = 0; k < 2; k++) {
                int di = targets[k] ? block_index(c, targets[k]) : -1;
                if (di < 0) {
                    fail(c, "branch-target", b,
                         "terminator names a block that is not in function %s",
                         c->func->name);
                    free(cap);
                    return false;
                }
                if (!add_pred(c, cap, di, b)) { free(cap); return false; }
            }
        } else if (t->op == IR_SWITCH) {
            int di = t->u.sw.def ? block_index(c, t->u.sw.def) : -1;
            if (di < 0) {
                fail(c, "branch-target", b,
                     "terminator names a block that is not in function %s",
                     c->func->name);
                free(cap);
                return false;
            }
            if (!add_pred(c, cap, di, b)) { free(cap); return false; }
            for (uint32_t k = 0; k < t->u.sw.ncases; k++) {
                int ci = t->u.sw.cases[k].dest
                             ? block_index(c, t->u.sw.cases[k].dest)
                             : -1;
                if (ci < 0) {
                    fail(c, "branch-target", b,
                         "terminator names a block that is not in function %s",
                         c->func->name);
                    free(cap);
                    return false;
                }
                if (!add_pred(c, cap, ci, b)) { free(cap); return false; }
            }
        }
    }
    free(cap);
    if (c->npreds[0] != 0)
        return fail(c, "entry-block", c->blocks[0],
                    "entry block has %u predecessor(s)", c->npreds[0]);
    c->reach = calloc(n ? n : 1, sizeof(*c->reach));
    if (!c->reach) return false;
    uint32_t *stack = calloc(n ? n : 1, sizeof(*stack));
    if (!stack) return false;
    uint32_t sp = 0;
    c->reach[0] = true;
    stack[sp++] = 0;
    while (sp) {
        uint32_t bi = stack[--sp];
        const IrBlock *b = c->blocks[bi];
        const IrInst *t = b->last;
        if (!t) continue;
        uint32_t start = sp;
        if (t->op == IR_BR) {
            int di = t->u.br.dest ? block_index(c, t->u.br.dest) : -1;
            if (di >= 0 && !c->reach[di] && sp < n) {
                c->reach[di] = true;
                stack[sp++] = (uint32_t)di;
            }
        } else if (t->op == IR_CONDBR) {
            const IrBlock *targets[2] = {t->u.condbr.t, t->u.condbr.f};
            for (int k = 0; k < 2; k++) {
                int di = targets[k] ? block_index(c, targets[k]) : -1;
                if (di >= 0 && !c->reach[di] && sp < n) {
                    c->reach[di] = true;
                    stack[sp++] = (uint32_t)di;
                }
            }
        } else if (t->op == IR_SWITCH) {
            int di = t->u.sw.def ? block_index(c, t->u.sw.def) : -1;
            if (di >= 0 && !c->reach[di] && sp < n) {
                c->reach[di] = true;
                stack[sp++] = (uint32_t)di;
            }
            for (uint32_t k = 0; k < t->u.sw.ncases; k++) {
                int ci = t->u.sw.cases[k].dest
                             ? block_index(c, t->u.sw.cases[k].dest)
                             : -1;
                if (ci >= 0 && !c->reach[ci] && sp < n) {
                    c->reach[ci] = true;
                    stack[sp++] = (uint32_t)ci;
                }
            }
        }
        (void)start;
    }
    free(stack);
    c->words = (n + 63) / 64;
    if (c->words == 0) c->words = 1;
    c->dom = calloc((size_t)(n ? n : 1) * c->words, sizeof(uint64_t));
    if (!c->dom) return false;
    for (uint32_t bi = 0; bi < n; bi++) {
        if (!c->reach[bi]) {
            c->dom[bi * c->words + bi / 64] |= 1ull << (bi % 64);
            continue;
        }
        if (bi == 0) {
            c->dom[0] |= 1ull;
            continue;
        }
        for (uint32_t w = 0; w < c->words; w++)
            c->dom[bi * c->words + w] = ~0ull;
        c->dom[bi * c->words + bi / 64] |= 1ull << (bi % 64);
    }
    uint64_t *tmp = calloc(c->words, sizeof(uint64_t));
    if (!tmp) return false;
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t bi = 1; bi < n; bi++) {
            if (!c->reach[bi]) continue;
            for (uint32_t w = 0; w < c->words; w++) tmp[w] = ~0ull;
            bool first = true;
            for (uint32_t k = 0; k < c->npreds[bi]; k++) {
                int pi = block_index(c, c->pred_list[bi][k]);
                if (pi < 0) continue;
                for (uint32_t w = 0; w < c->words; w++) {
                    uint64_t d = c->dom[(uint32_t)pi * c->words + w];
                    tmp[w] = first ? d : (tmp[w] & d);
                }
                first = false;
            }
            if (first) {
                for (uint32_t w = 0; w < c->words; w++) tmp[w] = 0;
            }
            tmp[bi / 64] |= 1ull << (bi % 64);
            for (uint32_t w = 0; w < c->words; w++) {
                uint64_t nv = tmp[w] & ~c->dom[(size_t)bi * c->words + w];
                if (nv) {
                    c->dom[(size_t)bi * c->words + w] |= nv;
                    changed = true;
                }
            }
        }
    }
    free(tmp);
    return true;
}

static bool check_inst_shape(VCtx *c, const IrBlock *b, uint32_t bi,
                             const IrInst *in) {
    IrOp op = in->op;
    bool yields = in->id != IR_NOVAL;
    bool must_yield = false;
    switch (op) {
    case IR_CONST:
    case IR_ADD:
    case IR_SUB:
    case IR_MUL:
    case IR_SDIV:
    case IR_UDIV:
    case IR_SREM:
    case IR_UREM:
    case IR_AND:
    case IR_OR:
    case IR_XOR:
    case IR_SHL:
    case IR_LSHR:
    case IR_ASHR:
    case IR_FADD:
    case IR_FSUB:
    case IR_FMUL:
    case IR_FDIV:
    case IR_FREM:
    case IR_NEG:
    case IR_FNEG:
    case IR_ICMP:
    case IR_FCMP:
    case IR_TRUNC:
    case IR_ZEXT:
    case IR_SEXT:
    case IR_SITOFP:
    case IR_UITOFP:
    case IR_FPTOSI:
    case IR_FPTOUI:
    case IR_INTOP:
    case IR_PTRTOI:
    case IR_BITCAST:
    case IR_ALLOCA:
    case IR_LOAD:
    case IR_GEP:
    case IR_GLOBAL:
    case IR_PHI:
        must_yield = true;
        break;
    case IR_CALL:
    case IR_CALLI:
        must_yield = in->type != IR_T_VOID;
        break;
    default:
        must_yield = false;
        break;
    }
    if (must_yield && !yields)
        return fail(c, "result-type", b,
                    "%s must produce a value", ir_op_name(op));
    if (!must_yield && yields)
        return fail(c, "result-type", b, "%s must not produce a value",
                    ir_op_name(op));
    if (yields && in->type == IR_T_VOID)
        return fail(c, "result-type", b, "%s produces a void value",
                    ir_op_name(op));
    (void)bi;
    return true;
}

static bool check_operand_dom(VCtx *c, const IrBlock *b, uint32_t bi,
                              const IrInst *in, uint32_t pos) {
    const char *what = ir_op_name(in->op);
    if (in->op == IR_PHI) return true; // arms are checked with their predecessor
    uint32_t n = ir_inst_operands(in, NULL, 0);
    if (n == 0) return true;
    IrVal *ops = malloc((size_t)n * sizeof(IrVal));
    if (!ops) return false;
    ir_inst_operands(in, ops, n);
    bool ok = true;
    for (uint32_t i = 0; i < n && ok; i++) {
        if (ops[i] == IR_NOVAL) continue;
        const VDef *d;
        if (!get_val(c, b, ops[i], what, &d)) { ok = false; break; }
        if (!check_use_dom(c, b, bi, d, pos, ops[i], what)) { ok = false; break; }
    }
    free(ops);
    return ok;
}

static bool check_types(VCtx *c, const IrBlock *b, uint32_t bi,
                        const IrInst *in) {
    IrOp op = in->op;
    const VDef *da = NULL, *db = NULL, *dc = NULL;
    const char *name = ir_op_name(op);
    if (op >= IR_ADD && op <= IR_ASHR) {
        IrType t;
        if (!same_type(c, b, in->u.bin.a, in->u.bin.b, name, &t)) return false;
        if (!ir_type_is_int(t))
            return fail(c, "operand-type", b, "%s requires an integer type, got %s",
                        name, ir_type_name(t));
        if (in->type != t)
            return fail(c, "operand-type", b,
                        "%s result type %s does not match operand type %s",
                        name, ir_type_name(in->type), ir_type_name(t));
        return true;
    }
    if (op >= IR_FADD && op <= IR_FREM) {
        IrType t;
        if (!same_type(c, b, in->u.bin.a, in->u.bin.b, name, &t)) return false;
        if (t != IR_T_F64)
            return fail(c, "operand-type", b, "%s requires f64 operands, got %s",
                        name, ir_type_name(t));
        if (in->type != IR_T_F64)
            return fail(c, "operand-type", b, "%s result type must be f64", name);
        return true;
    }
    if (op == IR_NEG) {
        if (!get_typed(c, b, in->u.bin.a, in->type, name, &da)) return false;
        if (!ir_type_is_int(in->type))
            return fail(c, "operand-type", b, "neg requires an integer type");
        return true;
    }
    if (op == IR_FNEG) {
        if (!get_typed(c, b, in->u.bin.a, IR_T_F64, name, &da)) return false;
        if (in->type != IR_T_F64)
            return fail(c, "operand-type", b, "fneg result type must be f64");
        return true;
    }
    if (op == IR_ICMP) {
        if (in->u.cmp.pred < IR_ICMP_EQ || in->u.cmp.pred > IR_ICMP_UGE)
            return fail(c, "operand-type", b, "icmp has a non-integer predicate");
        IrType t;
        if (!same_type(c, b, in->u.cmp.a, in->u.cmp.b, name, &t)) return false;
        if (!ir_type_is_int(t) && t != IR_T_PTR)
            return fail(c, "operand-type", b,
                        "icmp requires integer or ptr operands, got %s",
                        ir_type_name(t));
        if (in->type != IR_T_I1)
            return fail(c, "operand-type", b, "icmp result type must be i1");
        return true;
    }
    if (op == IR_FCMP) {
        if (in->u.cmp.pred < IR_FCMP_OEQ || in->u.cmp.pred > IR_FCMP_UNO)
            return fail(c, "operand-type", b, "fcmp has a non-float predicate");
        IrType t;
        if (!same_type(c, b, in->u.cmp.a, in->u.cmp.b, name, &t)) return false;
        if (t != IR_T_F64)
            return fail(c, "operand-type", b, "fcmp requires f64 operands");
        if (in->type != IR_T_I1)
            return fail(c, "operand-type", b, "fcmp result type must be i1");
        return true;
    }
    if (op == IR_TRUNC || op == IR_ZEXT || op == IR_SEXT) {
        if (!get_val(c, b, in->u.conv.v, name, &da)) return false;
        if (!ir_type_is_int(da->type) || !ir_type_is_int(in->type))
            return fail(c, "operand-type", b,
                        "%s requires integer operand and result types", name);
        int from = ir_type_bits(da->type), to = ir_type_bits(in->type);
        if (op == IR_TRUNC && from <= to)
            return fail(c, "operand-type", b,
                        "trunc requires a wider source (%s to %s)",
                        ir_type_name(da->type), ir_type_name(in->type));
        if (op != IR_TRUNC && to <= from)
            return fail(c, "operand-type", b,
                        "%s requires a wider destination (%s to %s)", name,
                        ir_type_name(da->type), ir_type_name(in->type));
        return true;
    }
    if (op == IR_SITOFP || op == IR_UITOFP) {
        if (!get_val(c, b, in->u.conv.v, name, &da)) return false;
        if (!ir_type_is_int(da->type))
            return fail(c, "operand-type", b, "%s requires an integer operand",
                        name);
        if (in->type != IR_T_F64)
            return fail(c, "operand-type", b, "%s result type must be f64",
                        name);
        return true;
    }
    if (op == IR_FPTOSI || op == IR_FPTOUI) {
        if (!get_typed(c, b, in->u.conv.v, IR_T_F64, name, &da)) return false;
        if (!ir_type_is_int(in->type))
            return fail(c, "operand-type", b, "%s result type must be integer",
                        name);
        return true;
    }
    if (op == IR_INTOP) {
        if (!get_val(c, b, in->u.conv.v, name, &da)) return false;
        if (!ir_type_is_int(da->type))
            return fail(c, "operand-type", b, "inttoptr requires an integer operand");
        if (in->type != IR_T_PTR)
            return fail(c, "operand-type", b, "inttoptr result type must be ptr");
        return true;
    }
    if (op == IR_PTRTOI) {
        if (!get_typed(c, b, in->u.conv.v, IR_T_PTR, name, &da)) return false;
        if (!ir_type_is_int(in->type))
            return fail(c, "operand-type", b, "ptrtoint result type must be integer");
        return true;
    }
    if (op == IR_BITCAST) {
        if (!get_val(c, b, in->u.conv.v, name, &da)) return false;
        if (da->type == IR_T_VOID || in->type == IR_T_VOID)
            return fail(c, "operand-type", b, "bitcast requires scalar types");
        if (ir_type_bits(da->type) != ir_type_bits(in->type))
            return fail(c, "operand-type", b,
                        "bitcast width mismatch: %s to %s",
                        ir_type_name(da->type), ir_type_name(in->type));
        return true;
    }
    if (op == IR_INTOP) {
        if (!get_val(c, b, in->u.conv.v, name, &da)) return false;
        if (!ir_type_is_int(da->type))
            return fail(c, "operand-type", b, "inttoptr requires an integer operand");
        if (in->type != IR_T_PTR)
            return fail(c, "operand-type", b, "inttoptr result type must be ptr");
        return true;
    }
    if (op == IR_PTRTOI) {
        if (!get_typed(c, b, in->u.conv.v, IR_T_PTR, name, &da)) return false;
        if (!ir_type_is_int(in->type))
            return fail(c, "operand-type", b, "ptrtoint result type must be integer");
        return true;
    }
    if (op == IR_BITCAST) {
        if (!get_val(c, b, in->u.conv.v, name, &da)) return false;
        if (da->type == IR_T_VOID || in->type == IR_T_VOID)
            return fail(c, "operand-type", b, "bitcast requires scalar types");
        if (ir_type_bits(da->type) != ir_type_bits(in->type))
            return fail(c, "operand-type", b,
                        "bitcast width mismatch: %s to %s",
                        ir_type_name(da->type), ir_type_name(in->type));
        return true;
    }
    if (op == IR_ALLOCA) {
        if (bi != 0)
            return fail(c, "alloca-block", b,
                        "alloca is in block %s, not the entry block",
                        b->label);
        if (in->type != IR_T_PTR)
            return fail(c, "operand-type", b, "alloca result type must be ptr");
        if (in->u.alloca.bytes == 0)
            return fail(c, "operand-type", b, "alloca size is zero");
        if (!check_align(c, b, in->u.alloca.align, 0, "alloca")) return false;
        return true;
    }
    if (op == IR_LOAD) {
        if (!get_typed(c, b, in->u.load.ptr, IR_T_PTR, "load", &da))
            return false;
        if (!check_align(c, b, in->u.load.align, ir_type_bytes(in->type),
                         "load"))
            return false;
        return true;
    }
    if (op == IR_STORE) {
        if (!get_typed(c, b, in->u.store.ptr, IR_T_PTR, "store", &da))
            return false;
        if (!get_val(c, b, in->u.store.val, "store", &db)) return false;
        if (!check_align(c, b, in->u.store.align, ir_type_bytes(db->type),
                         "store"))
            return false;
        return true;
    }
    if (op == IR_GEP) {
        if (!get_typed(c, b, in->u.gep.base, IR_T_PTR, "gep", &da))
            return false;
        if (!get_typed(c, b, in->u.gep.off, IR_T_I64, "gep", &db))
            return false;
        if (in->type != IR_T_PTR)
            return fail(c, "operand-type", b, "gep result type must be ptr");
        return true;
    }
    if (op == IR_GLOBAL) {
        if (in->type != IR_T_PTR)
            return fail(c, "operand-type", b,
                        "global address result type must be ptr");
        if (!in->u.global.name || !in->u.global.name[0])
            return fail(c, "undeclared-global", b, "global address has no name");
        if (!ir_module_find_global(c->mod, in->u.global.name) &&
            !ir_module_find_func(c->mod, in->u.global.name))
            return fail(c, "undeclared-global", b,
                        "global @%s is not declared", in->u.global.name);
        return true;
    }
    if (op == IR_MEMCPY) {
        if (!get_typed(c, b, in->u.memcpy.dst, IR_T_PTR, "memcpy", &da))
            return false;
        if (!get_typed(c, b, in->u.memcpy.src, IR_T_PTR, "memcpy", &db))
            return false;
        if (!get_typed(c, b, in->u.memcpy.len, IR_T_I64, "memcpy", &dc))
            return false;
        if (!check_align(c, b, in->u.memcpy.align, 0, "memcpy")) return false;
        return true;
    }
    if (op == IR_MEMSET) {
        if (!get_typed(c, b, in->u.memset.dst, IR_T_PTR, "memset", &da))
            return false;
        if (!get_typed(c, b, in->u.memset.val, IR_T_I8, "memset", &db))
            return false;
        if (!get_typed(c, b, in->u.memset.len, IR_T_I64, "memset", &dc))
            return false;
        if (!check_align(c, b, in->u.memset.align, 0, "memset")) return false;
        return true;
    }
    if (op == IR_BR) {
        if (in->id != IR_NOVAL)
            return fail(c, "result-type", b, "br has no result");
        return true;
    }
    if (op == IR_CONDBR) {
        if (!get_typed(c, b, in->u.condbr.cond, IR_T_I1, "condbr", &da))
            return false;
        return true;
    }
    if (op == IR_SWITCH) {
        if (!get_val(c, b, in->u.sw.val, "switch", &da)) return false;
        if (!ir_type_is_int(da->type))
            return fail(c, "operand-type", b,
                        "switch value must be an integer, got %s",
                        ir_type_name(da->type));
        for (uint32_t i = 0; i < in->u.sw.ncases; i++) {
            for (uint32_t j = i + 1; j < in->u.sw.ncases; j++) {
                if (in->u.sw.cases[i].key == in->u.sw.cases[j].key)
                    return fail(c, "switch-case", b,
                                "switch case %lld appears twice",
                                (long long)in->u.sw.cases[i].key);
            }
        }
        return true;
    }
    if (op == IR_RET) {
        IrType want = c->func->sig ? c->func->sig->ret : IR_T_VOID;
        if (want == IR_T_VOID) {
            if (in->u.ret.val != IR_NOVAL)
                return fail(c, "operand-type", b,
                            "void function returns a value");
            return true;
        }
        if (in->u.ret.val == IR_NOVAL)
            return fail(c, "operand-type", b,
                        "function returns %s, but `ret void` has no value",
                        ir_type_name(want));
        if (!get_typed(c, b, in->u.ret.val, want, "ret", &da)) return false;
        return true;
    }
    if (op == IR_UNREACHABLE) return true;
    if (op == IR_PHI) {
        if (in->type == IR_T_VOID)
            return fail(c, "result-type", b, "phi must have a non-void type");
        int pcount = (int)c->npreds[bi];
        if ((int)in->u.phi.narms != pcount)
            return fail(c, "phi-predecessor", b,
                        "phi has %u incoming arms for %d predecessor(s)",
                        in->u.phi.narms, pcount);
        if (pcount == 0)
            return fail(c, "phi-predecessor", b,
                        "phi is in a block with no predecessors");
        for (uint32_t i = 0; i < in->u.phi.narms; i++) {
            const IrPhiArm *arm = &in->u.phi.arms[i];
            const IrBlock *pred = arm->block;
            int pi = pred ? block_index(c, pred) : -1;
            if (pi < 0)
                return fail(c, "branch-target", b,
                            "phi arm names a block not in function %s",
                            c->func->name);
            bool is_pred = false;
            for (uint32_t k = 0; k < c->npreds[bi]; k++)
                if (c->pred_list[bi][k] == pred) is_pred = true;
            if (!is_pred)
                return fail(c, "phi-predecessor", b,
                            "phi arm names %s, which is not a predecessor",
                            pred->label);
            for (uint32_t j = 0; j < i; j++) {
                if (in->u.phi.arms[j].block == pred)
                    return fail(c, "phi-predecessor", b,
                                "phi names predecessor %s twice",
                                pred->label);
            }
            if (arm->val == IR_NOVAL) {
                return fail(c, "undefined-value", b,
                            "phi arm from %s has no value", pred->label);
            }
            const VDef *d = val_def(c, arm->val);
            if (!d)
                return fail(c, "undefined-value", b,
                            "phi arm uses undefined value %%%u", arm->val);
            if (d->type != in->type)
                return fail(c, "operand-type", b,
                            "phi arm value %%%u is %s, phi type is %s",
                            arm->val, ir_type_name(d->type),
                            ir_type_name(in->type));
            if (d->inst == in)
                return fail(c, "dominance", b,
                            "phi uses its own value %%%u as an arm", arm->val);
            if (!d->is_param) {
                if (d->block == pred) {
                    // Defined anywhere in the predecessor before its
                    // terminator: valid for that edge.
                } else {
                    int didx = block_index(c, d->block);
                    if (!block_dominates(c, didx, pi))
                        return fail(c, "dominance", b,
                                    "phi arm value %%%u is defined in %s, "
                                    "which does not dominate predecessor %s",
                                    arm->val, d->block->label, pred->label);
                }
            }
        }
        return true;
    }
    if (op == IR_CALL || op == IR_CALLI) {
        const IrSig *sig = in->u.call.sig;
        if (in->u.call.flags & ~(IR_CALL_PURE | IR_CALL_SAFEPOINT | IR_CALL_TAIL))
            return fail(c, "flags", b, "call carries unknown flag bits %u",
                        in->u.call.flags);
        if (!sig) return fail(c, "call-signature", b, "call has no signature");
        if (op == IR_CALL) {
            if (!in->u.call.callee || !in->u.call.callee[0])
                return fail(c, "call-signature", b,
                            "direct call has no callee name");
            const IrFunc *callee = ir_module_find_func(c->mod, in->u.call.callee);
            if (!callee)
                return fail(c, "call-signature", b,
                            "call to undeclared function @%s",
                            in->u.call.callee);
            if (callee->sig) sig = callee->sig;
        } else {
            if (!get_typed(c, b, in->u.call.callee_val, IR_T_PTR, "calli",
                           &da))
                return false;
        }
        if (sig->ret != IR_T_VOID && in->id == IR_NOVAL)
            return fail(c, "result-type", b,
                        "call returns %s but produces no value",
                        ir_type_name(sig->ret));
        if (sig->ret == IR_T_VOID && in->id != IR_NOVAL)
            return fail(c, "result-type", b,
                        "void call must not produce a value");
        if (in->type != sig->ret)
            return fail(c, "call-signature", b,
                        "call result type is %s, callee returns %s",
                        ir_type_name(in->type), ir_type_name(sig->ret));
        if (!sig->variadic) {
            if (in->u.call.nargs != sig->nparams)
                return fail(c, "call-arity", b,
                            "call passes %u argument(s), signature takes %u",
                            in->u.call.nargs, sig->nparams);
        } else if (in->u.call.nargs < sig->nparams) {
            return fail(c, "call-arity", b,
                        "variadic call passes %u argument(s), minimum is %u",
                        in->u.call.nargs, sig->nparams);
        }
        for (uint32_t i = 0; i < in->u.call.nargs; i++) {
            if (!get_val(c, b, in->u.call.args[i], "call", &da)) return false;
            if (i < sig->nparams) {
                if (da->type != sig->params[i])
                    return fail(c, "call-arg-type", b,
                                "argument %u is %s, parameter is %s", i,
                                ir_type_name(da->type),
                                ir_type_name(sig->params[i]));
            } else if (da->type == IR_T_VOID) {
                return fail(c, "call-arg-type", b,
                            "variadic argument %u has void type", i);
            }
        }
        return true;
    }
    return true;
}

static bool verify_func(VCtx *c) {
    const IrFunc *f = c->func;
    if (f->is_decl) {
        if (f->nblocks != 0)
            return fail(c, "empty-function", NULL,
                        "declaration carries blocks");
        return true;
    }
    if (f->nblocks == 0)
        return fail(c, "empty-function", NULL, "defined function has no blocks");
    if (!func_blocks_wellformed(c)) return false;
    // Structural pass: terminators, phi placement, result ids.
    for (uint32_t bi = 0; bi < c->nblocks; bi++) {
        const IrBlock *b = c->blocks[bi];
        if (!b->first) {
            fail(c, "terminator", b, "block is empty");
            return false;
        }
        bool seen_term = false, seen_non_phi = false;
        const IrInst *in = b->first;
        while (in) {
            if (seen_term) {
                fail(c, "terminator", b, "instruction after the terminator");
                return false;
            }
            if (in->op < 0 || in->op >= IR_OP_COUNT) {
                fail(c, "opcode", b, "unknown opcode %d", (int)in->op);
                return false;
            }
            if (in->op == IR_PHI) {
                if (seen_non_phi) {
                    fail(c, "phi-placement", b,
                         "phi follows a non-phi instruction");
                    return false;
                }
            } else {
                seen_non_phi = true;
            }
            if (ir_op_is_terminator(in->op)) seen_term = true;
            in = in->next;
        }
        if (!b->last || !ir_op_is_terminator(b->last->op)) {
            fail(c, "terminator", b, "block does not end in a terminator");
            return false;
        }
    }
    if (!collect_vals(c)) return false;
    if (!build_cfg(c)) return false;
    // Shape, dominance and type pass.
    uint32_t next = f->nparams;
    for (uint32_t bi = 0; bi < c->nblocks; bi++) {
        const IrBlock *b = c->blocks[bi];
        const IrInst *in = b->first;
        uint32_t pos = 0;
        while (in) {
            if (!check_inst_shape(c, b, bi, in)) return false;
            if (in->id != IR_NOVAL) {
                if (in->id != next) {
                    fail(c, "value-id", b,
                         "value %%%u is out of order; expected %%%u", in->id,
                         next);
                    return false;
                }
                next++;
            }
            if (!check_operand_dom(c, b, bi, in, pos)) return false;
            if (!check_types(c, b, bi, in)) return false;
            pos++;
            in = in->next;
        }
    }
    return true;
}

bool ir_verify(const IrModule *m, IrVerifyError *err) {
    if (!m) {
        if (err) {
            memset(err, 0, sizeof(*err));
            snprintf(err->diag, sizeof(err->diag), "module");
            snprintf(err->msg, sizeof(err->msg), "module is null");
        }
        return false;
    }
    if (err) memset(err, 0, sizeof(*err));
    for (const IrFunc *f = m->funcs; f; f = f->next) {
        VCtx c;
        memset(&c, 0, sizeof(c));
        c.mod = m;
        c.func = f;
        c.err = err;
        bool ok = verify_func(&c);
        free(c.blocks);
        free(c.vals);
        free(c.dom);
        free(c.reach);
        free(c.npreds);
        if (c.pred_list) {
            for (uint32_t i = 0; i < f->nblocks; i++) free(c.pred_list[i]);
        }
        free(c.pred_list);
        if (!ok) return false;
    }
    return true;
}

void ir_verify_report(FILE *out, const IrVerifyError *e) {
    if (!out || !e) return;
    fprintf(out, "tandem: ir verify: ");
    if (e->func[0]) fprintf(out, "%s: ", e->func);
    if (e->block[0]) fprintf(out, "%s: ", e->block);
    fprintf(out, "%s: %s\n", e->diag, e->msg);
}

int ir_verify_command(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "tandem: cannot read %s\n", path ? path : "(null)");
        return 2;
    }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    if (len < 0) len = 0;
    fseek(f, 0, SEEK_SET);
    char *text = malloc((size_t)len + 1);
    if (!text) {
        fclose(f);
        return 2;
    }
    size_t got = fread(text, 1, (size_t)len, f);
    text[got] = 0;
    fclose(f);

    IrParseError pe;
    memset(&pe, 0, sizeof(pe));
    IrModule *m = ir_parse_module(text, &pe);
    free(text);
    if (!m) {
        fprintf(stderr, "tandem: ir parse: %s:%d:%d: %s\n", path, pe.line,
                pe.col, pe.msg);
        return 1;
    }
    IrVerifyError ve;
    if (!ir_verify(m, &ve)) {
        ir_verify_report(stderr, &ve);
        ir_module_free(m);
        return 1;
    }
    ir_print_module(stdout, m);
    ir_module_free(m);
    return 0;
}
