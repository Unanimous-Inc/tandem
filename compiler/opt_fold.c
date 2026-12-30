// Constant folding and algebraic simplification on the own IR
// (docs/without-llvm.md S5). See opt_fold.h.

#include "opt_fold.h"
#include "opt.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static uint64_t mask_bits(int bits, uint64_t v) {
    if (bits >= 64) return v;
    if (bits <= 0) return 0;
    return v & ((1ull << bits) - 1);
}

static int64_t sign_extend_bits(uint64_t v, int bits) {
    v = mask_bits(bits, v);
    if (bits >= 64) return (int64_t)v;
    if (v & (1ull << (bits - 1))) v |= ~mask_bits(bits, ~0ull);
    return (int64_t)v;
}

static double canonical_f64(double v) {
    if (v != v) {
        uint64_t bits = 0x7ff8000000000000ull;
        double out;
        memcpy(&out, &bits, sizeof out);
        return out;
    }
    return v;
}

static void set_const_int(IrInst *i, int64_t v) {
    IrType t = i->type;
    i->op = IR_CONST;
    memset(&i->u, 0, sizeof i->u);
    /* Match ir_const_int: store the raw low bits, not the sign extension. */
    i->u.c.i = (int64_t)mask_bits(ir_type_bits(t), (uint64_t)v);
}

static void set_const_f64(IrInst *i, double v) {
    i->op = IR_CONST;
    memset(&i->u, 0, sizeof i->u);
    i->u.c.f = canonical_f64(v);
}

static void set_const_ptr_null(IrInst *i) {
    i->op = IR_CONST;
    memset(&i->u, 0, sizeof i->u);
    i->u.c.is_null = true;
}

// Replaces every use of `old` in `f` with `repl`.
static void replace_uses(IrFunc *f, IrVal old, IrVal repl) {
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        IrBlock *b = f->blocks[bi];
        for (IrInst *i = b->first; i; i = i->next)
            ir_inst_replace_operand(i, old, repl);
    }
}

// Removes the arm a folded branch leaves in a dropped block's phis. A phi
// whose last arm goes away becomes a constant so the block stays valid IR.
static void prune_phi_edge(IrFunc *f, IrBlock *drop, IrBlock *from, bool *changed) {
    if (!drop) return;
    for (IrInst *i = drop->first; i; i = i->next) {
        if (i->op != IR_PHI) continue;
        uint32_t n = i->u.phi.narms;
        bool has = false;
        for (uint32_t k = 0; k < n; k++)
            if (i->u.phi.arms[k].block == from) has = true;
        if (!has) continue;
        IrPhiArm *arms = NULL;
        uint32_t m = 0;
        if (n > 1) {
            arms = (IrPhiArm *)ir_alloc(f->mod, (size_t)n * sizeof(IrPhiArm));
            for (uint32_t k = 0; k < n; k++) {
                if (i->u.phi.arms[k].block == from) continue;
                arms[m++] = i->u.phi.arms[k];
            }
        }
        i->u.phi.arms = arms;
        i->u.phi.narms = m;
        *changed = true;
        if (m == 0) {
            IrType t = i->type;
            if (t == IR_T_F64)
                set_const_f64(i, 0.0);
            else if (t == IR_T_PTR)
                set_const_ptr_null(i);
            else
                set_const_int(i, 0);
        }
    }
}

static bool fcmp_eval(IrPred p, double a, double b) {
    bool un = (a != a) || (b != b);
    switch (p) {
        case IR_FCMP_OEQ: return !un && a == b;
        case IR_FCMP_ONE: return !un && a != b;
        case IR_FCMP_OLT: return !un && a < b;
        case IR_FCMP_OLE: return !un && a <= b;
        case IR_FCMP_OGT: return !un && a > b;
        case IR_FCMP_OGE: return !un && a >= b;
        case IR_FCMP_UEQ: return un || a == b;
        case IR_FCMP_UNE: return un || a != b;
        case IR_FCMP_ULT: return un || a < b;
        case IR_FCMP_ULE: return un || a <= b;
        case IR_FCMP_UGT: return un || a > b;
        case IR_FCMP_UGE: return un || a >= b;
        case IR_FCMP_ORD: return !un;
        case IR_FCMP_UNO: return un;
        default: return false;
    }
}

static bool icmp_eval(IrPred p, IrType t, int64_t a_raw, int64_t b_raw) {
    int bits = ir_type_bits(t);
    uint64_t ua = mask_bits(bits, (uint64_t)a_raw);
    uint64_t ub = mask_bits(bits, (uint64_t)b_raw);
    int64_t sa = sign_extend_bits(ua, bits);
    int64_t sb = sign_extend_bits(ub, bits);
    switch (p) {
        case IR_ICMP_EQ: return ua == ub;
        case IR_ICMP_NE: return ua != ub;
        case IR_ICMP_SLT: return sa < sb;
        case IR_ICMP_SLE: return sa <= sb;
        case IR_ICMP_SGT: return sa > sb;
        case IR_ICMP_SGE: return sa >= sb;
        case IR_ICMP_ULT: return ua < ub;
        case IR_ICMP_ULE: return ua <= ub;
        case IR_ICMP_UGT: return ua > ub;
        case IR_ICMP_UGE: return ua >= ub;
        default: return false;
    }
}

static bool is_neg_zero_f64(double v) {
    if (v != 0.0) return false;
    uint64_t bits;
    memcpy(&bits, &v, sizeof bits);
    return (bits >> 63) != 0;
}

// Folds one instruction where it stands. Returns true when it changed.
static bool fold_inst(IrFunc *f, IrInst *i) {
    switch (i->op) {
        case IR_ADD: case IR_SUB: case IR_MUL: case IR_SDIV: case IR_UDIV:
        case IR_SREM: case IR_UREM: case IR_AND: case IR_OR: case IR_XOR:
        case IR_SHL: case IR_LSHR: case IR_ASHR: {
            if (!ir_type_is_int(i->type)) return false;
            const IrInst *da = ir_val_def(f, i->u.bin.a);
            const IrInst *db = ir_val_def(f, i->u.bin.b);
            bool ca = da && da->op == IR_CONST;
            bool cb = db && db->op == IR_CONST;
            int bits = ir_type_bits(i->type);
            uint64_t ua = ca ? mask_bits(bits, (uint64_t)da->u.c.i) : 0;
            uint64_t ub = cb ? mask_bits(bits, (uint64_t)db->u.c.i) : 0;
            if (ca && cb) {
                int64_t sa = sign_extend_bits(ua, bits);
                int64_t sb = sign_extend_bits(ub, bits);
                uint64_t r = 0;
                bool ok = true;
                switch (i->op) {
                    case IR_ADD: r = ua + ub; break;
                    case IR_SUB: r = ua - ub; break;
                    case IR_MUL: r = ua * ub; break;
                    case IR_AND: r = ua & ub; break;
                    case IR_OR: r = ua | ub; break;
                    case IR_XOR: r = ua ^ ub; break;
                    case IR_SDIV:
                        if (ub == 0) { ok = false; break; }
                        if (bits >= 64 && sa == INT64_MIN && sb == -1) {
                            ok = false;
                            break;
                        }
                        r = (uint64_t)(sa / sb);
                        break;
                    case IR_UDIV:
                        if (ub == 0) { ok = false; break; }
                        r = ua / ub;
                        break;
                    case IR_SREM:
                        if (ub == 0) { ok = false; break; }
                        if (bits >= 64 && sa == INT64_MIN && sb == -1) {
                            ok = false;
                            break;
                        }
                        r = (uint64_t)(sa % sb);
                        break;
                    case IR_UREM:
                        if (ub == 0) { ok = false; break; }
                        r = ua % ub;
                        break;
                    case IR_SHL:
                        if (ub >= (uint64_t)bits) { ok = false; break; }
                        r = ua << ub;
                        break;
                    case IR_LSHR:
                        if (ub >= (uint64_t)bits) { ok = false; break; }
                        r = mask_bits(bits, ua) >> ub;
                        break;
                    case IR_ASHR:
                        if (ub >= (uint64_t)bits) { ok = false; break; }
                        r = (uint64_t)(sa >> ub);
                        break;
                    default: ok = false; break;
                }
                if (!ok) return false;
                set_const_int(i, (int64_t)mask_bits(bits, r));
                return true;
            }
            // Algebraic identities, integer only: they do not hold for IEEE
            // floats (NaN, infinities, signed zero).
            if (i->op == IR_ADD) {
                if (cb && ub == 0) {
                    replace_uses(f, i->id, i->u.bin.a);
                    ir_inst_remove(i);
                    return true;
                }
                if (ca && ua == 0) {
                    replace_uses(f, i->id, i->u.bin.b);
                    ir_inst_remove(i);
                    return true;
                }
            } else if (i->op == IR_SUB) {
                if (cb && ub == 0) {
                    replace_uses(f, i->id, i->u.bin.a);
                    ir_inst_remove(i);
                    return true;
                }
                if (i->u.bin.a == i->u.bin.b) {
                    set_const_int(i, 0);
                    return true;
                }
            } else if (i->op == IR_MUL) {
                if ((cb && ub == 0) || (ca && ua == 0)) {
                    set_const_int(i, 0);
                    return true;
                }
                if (cb && ub == 1) {
                    replace_uses(f, i->id, i->u.bin.a);
                    ir_inst_remove(i);
                    return true;
                }
                if (ca && ua == 1) {
                    replace_uses(f, i->id, i->u.bin.b);
                    ir_inst_remove(i);
                    return true;
                }
            }
            return false;
        }
        case IR_FADD: case IR_FSUB: case IR_FMUL: case IR_FDIV: case IR_FREM: {
            if (i->type != IR_T_F64) return false;
            const IrInst *da = ir_val_def(f, i->u.bin.a);
            const IrInst *db = ir_val_def(f, i->u.bin.b);
            bool ca = da && da->op == IR_CONST;
            bool cb = db && db->op == IR_CONST;
            if (ca && cb) {
                double a = da->u.c.f, b = db->u.c.f, r = 0.0;
                switch (i->op) {
                    case IR_FADD: r = a + b; break;
                    case IR_FSUB: r = a - b; break;
                    case IR_FMUL: r = a * b; break;
                    case IR_FDIV: r = a / b; break;
                    case IR_FREM: r = fmod(a, b); break;
                    default: break;
                }
                set_const_f64(i, r);
                return true;
            }
            // Only the exact identities: x*1.0, x - +0.0 and x + -0.0.
            if (i->op == IR_FMUL) {
                if (cb && db->u.c.f == 1.0) {
                    replace_uses(f, i->id, i->u.bin.a);
                    ir_inst_remove(i);
                    return true;
                }
                if (ca && da->u.c.f == 1.0) {
                    replace_uses(f, i->id, i->u.bin.b);
                    ir_inst_remove(i);
                    return true;
                }
            } else if (i->op == IR_FSUB) {
                if (cb && db->u.c.f == 0.0 && !is_neg_zero_f64(db->u.c.f)) {
                    replace_uses(f, i->id, i->u.bin.a);
                    ir_inst_remove(i);
                    return true;
                }
            } else if (i->op == IR_FADD) {
                if (cb && is_neg_zero_f64(db->u.c.f)) {
                    replace_uses(f, i->id, i->u.bin.a);
                    ir_inst_remove(i);
                    return true;
                }
                if (ca && is_neg_zero_f64(da->u.c.f)) {
                    replace_uses(f, i->id, i->u.bin.b);
                    ir_inst_remove(i);
                    return true;
                }
            }
            return false;
        }
        case IR_NEG: {
            if (!ir_type_is_int(i->type)) return false;
            const IrInst *da = ir_val_def(f, i->u.bin.a);
            if (!da || da->op != IR_CONST) return false;
            int bits = ir_type_bits(i->type);
            uint64_t ua = mask_bits(bits, (uint64_t)da->u.c.i);
            set_const_int(i, (int64_t)mask_bits(bits, (uint64_t)(0ull - ua)));
            return true;
        }
        case IR_FNEG: {
            if (i->type != IR_T_F64) return false;
            const IrInst *da = ir_val_def(f, i->u.bin.a);
            if (!da || da->op != IR_CONST) return false;
            set_const_f64(i, -da->u.c.f);
            return true;
        }
        case IR_ICMP: {
            const IrInst *da = ir_val_def(f, i->u.cmp.a);
            const IrInst *db = ir_val_def(f, i->u.cmp.b);
            if (!da || !db || da->op != IR_CONST || db->op != IR_CONST)
                return false;
            IrType ot = ir_val_type(f, i->u.cmp.a);
            if (!ir_type_is_int(ot)) return false;
            bool r = icmp_eval(i->u.cmp.pred, ot, da->u.c.i, db->u.c.i);
            set_const_int(i, r ? 1 : 0);
            return true;
        }
        case IR_FCMP: {
            const IrInst *da = ir_val_def(f, i->u.cmp.a);
            const IrInst *db = ir_val_def(f, i->u.cmp.b);
            if (!da || !db || da->op != IR_CONST || db->op != IR_CONST)
                return false;
            bool r = fcmp_eval(i->u.cmp.pred, da->u.c.f, db->u.c.f);
            set_const_int(i, r ? 1 : 0);
            return true;
        }
        case IR_CONDBR: {
            const IrInst *dc = ir_val_def(f, i->u.condbr.cond);
            if (!dc || dc->op != IR_CONST) return false;
            bool cond = dc->u.c.i != 0;
            IrBlock *keep = cond ? i->u.condbr.t : i->u.condbr.f;
            IrBlock *drop = cond ? i->u.condbr.f : i->u.condbr.t;
            IrBlock *b = i->block;
            i->op = IR_BR;
            memset(&i->u, 0, sizeof i->u);
            i->u.br.dest = keep;
            if (drop && drop != keep) {
                bool phichanged = false;
                prune_phi_edge(f, drop, b, &phichanged);
            }
            return true;
        }
        default:
            return false;
    }
}


// A folded branch can make a whole arm unreachable. The verifier still checks
// dominance in unreachable blocks, so drop them and the phi arms that named
// them; a reachable phi keeps only its reachable predecessors.
static void remove_unreachable_blocks(IrFunc *f) {
    uint32_t n = f->nblocks;
    if (n <= 1) return;
    bool *reach = (bool *)calloc(n, sizeof(bool));
    uint32_t *stack = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
    if (!reach || !stack) {
        free(reach);
        free(stack);
        return;
    }
    uint32_t sp = 0;
    reach[0] = true;
    stack[sp++] = 0;
    while (sp) {
        uint32_t bi = stack[--sp];
        IrBlock *b = f->blocks[bi];
        IrInst *t = b->last;
        if (!t) continue;
        IrBlock *succ[2] = {NULL, NULL};
        uint32_t ns = 0;
        if (t->op == IR_BR) {
            succ[ns++] = t->u.br.dest;
        } else if (t->op == IR_CONDBR) {
            succ[ns++] = t->u.condbr.t;
            succ[ns++] = t->u.condbr.f;
        } else if (t->op == IR_SWITCH) {
            succ[ns++] = t->u.sw.def;
            for (uint32_t k = 0; k < t->u.sw.ncases; k++)
                succ[ns++] = t->u.sw.cases[k].dest;
        }
        for (uint32_t k = 0; k < ns; k++) {
            IrBlock *d = succ[k];
            if (!d) continue;
            if (d->id < 0 || (uint32_t)d->id >= n) continue;
            if (!reach[d->id]) {
                reach[d->id] = true;
                stack[sp++] = (uint32_t)d->id;
            }
        }
    }
    bool any_gone = false;
    for (uint32_t i = 0; i < n; i++)
        if (!reach[i]) any_gone = true;
    if (!any_gone) {
        free(reach);
        free(stack);
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (!reach[i]) continue;
        IrBlock *b = f->blocks[i];
        bool *dead = NULL;
        for (IrInst *in = b->first; in; in = in->next) {
            if (in->op != IR_PHI) continue;
            if (!dead) dead = (bool *)calloc(n, sizeof(bool));
            if (dead) {
                uint32_t m = 0;
                for (uint32_t k = 0; k < in->u.phi.narms; k++) {
                    IrBlock *pb = in->u.phi.arms[k].block;
                    bool keep = pb && pb->id >= 0 && (uint32_t)pb->id < n &&
                                reach[pb->id];
                    if (keep) in->u.phi.arms[m++] = in->u.phi.arms[k];
                }
                in->u.phi.narms = m;
                if (m == 0) {
                    IrType t = in->type;
                    if (t == IR_T_F64)
                        set_const_f64(in, 0.0);
                    else if (t == IR_T_PTR)
                        set_const_ptr_null(in);
                    else
                        set_const_int(in, 0);
                }
            }
        }
        free(dead);
    }
    uint32_t w = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (!reach[i]) continue;
        f->blocks[w] = f->blocks[i];
        f->blocks[w]->id = (int)w;
        w++;
    }
    f->nblocks = w;
    free(reach);
    free(stack);
}

bool opt_fold_func(IrFunc *f) {
    if (!f || f->is_decl) return false;
    bool any = false;
    for (;;) {
        bool changed = false;
        for (uint32_t bi = 0; bi < f->nblocks; bi++) {
            IrBlock *b = f->blocks[bi];
            IrInst *i = b->first;
            while (i) {
                IrInst *next = i->next;
                if (fold_inst(f, i)) {
                    changed = true;
                    if (i->block == NULL) {
                        /* identity folded to another value and removed */
                    }
                }
                i = next;
            }
        }
        if (!changed) break;
        any = true;
    }
    if (any) remove_unreachable_blocks(f);
    return any;
}

bool opt_fold_module(IrModule *m) {
    bool any = false;
    for (IrFunc *f = m ? m->funcs : NULL; f; f = f->next)
        if (opt_fold_func(f)) any = true;
    return any;
}

// Pipeline hook (compiler/opt.h): runs the pass and reports whether it changed
// the module. The pass counts no rewrites, so edits stays 0.
OptPassResult opt_fold(IrModule *m) {
    OptPassResult r = {false, 0};
    bool changed = opt_fold_module(m);
    r.changed = changed;
    return r;
}
