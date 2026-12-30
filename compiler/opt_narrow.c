// Integer induction-variable narrowing (docs/without-llvm.md, S9).
//
// See opt_narrow.h for the scope. The proof is a small signed interval: the
// start value, the constant step, the loop test's constant bound and the
// direction of the continuing branch give the smallest and largest value the
// counter (and the one after the last body) can hold. When that interval is
// inside int32, the recurrence, the test and its narrowable uses move to i32
// and the widening extensions the IR no longer needs are dropped.

#include "opt_narrow.h"
#include "opt.h"

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// ---- small IR helpers ----------------------------------------------------

static bool uses_val(const IrInst *i, IrVal v) {
    if (!i || v == IR_NOVAL) return false;
    switch (i->op) {
        case IR_CONST:
        case IR_ALLOCA:
        case IR_GLOBAL:
        case IR_BR:
        case IR_UNREACHABLE:
            return false;
        case IR_NEG:
        case IR_FNEG:
            return i->u.bin.a == v;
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
            return i->u.conv.v == v;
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
            return i->u.bin.a == v || i->u.bin.b == v;
        case IR_ICMP:
        case IR_FCMP:
            return i->u.cmp.a == v || i->u.cmp.b == v;
        case IR_LOAD:
            return i->u.load.ptr == v;
        case IR_STORE:
            return i->u.store.ptr == v || i->u.store.val == v;
        case IR_GEP:
            return i->u.gep.base == v || i->u.gep.off == v;
        case IR_MEMCPY:
            return i->u.memcpy.dst == v || i->u.memcpy.src == v ||
                   i->u.memcpy.len == v;
        case IR_MEMSET:
            return i->u.memset.dst == v || i->u.memset.val == v ||
                   i->u.memset.len == v;
        case IR_CONDBR:
            return i->u.condbr.cond == v;
        case IR_SWITCH:
            return i->u.sw.val == v;
        case IR_RET:
            return i->u.ret.val == v;
        case IR_PHI:
            for (uint32_t k = 0; k < i->u.phi.narms; k++)
                if (i->u.phi.arms[k].val == v) return true;
            return false;
        case IR_CALL:
            for (uint32_t k = 0; k < i->u.call.nargs; k++)
                if (i->u.call.args[k] == v) return true;
            return false;
        case IR_CALLI:
            if (i->u.call.callee_val == v) return true;
            for (uint32_t k = 0; k < i->u.call.nargs; k++)
                if (i->u.call.args[k] == v) return true;
            return false;
        default:
            return false;
    }
}

static bool const_i64(const IrFunc *f, IrVal v, int64_t *out) {
    const IrInst *d = ir_val_def(f, v);
    if (!d || d->op != IR_CONST || d->type != IR_T_I64) return false;
    *out = d->u.c.i;
    return true;
}

static void set_type(IrFunc *f, IrInst *i, IrType t) {
    i->type = t;
    if (i->id != IR_NOVAL && i->id < f->nvalues) f->values[i->id].type = t;
}

static void replace_all_uses(IrFunc *f, IrVal old, IrVal repl) {
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        IrBlock *b = f->blocks[bi];
        for (IrInst *i = b->first; i; i = i->next)
            ir_inst_replace_operand(i, old, repl);
    }
}

static IrVal const_i32_before(IrFunc *f, IrBlock *blk, IrInst *before, int64_t v) {
    if (v < INT32_MIN || v > INT32_MAX) return IR_NOVAL;
    IrBuilder b;
    ir_builder_init(&b, f->mod, f);
    if (before)
        ir_builder_before(&b, before);
    else
        ir_builder_at(&b, blk);
    IrInst *c = ir_const_int(&b, IR_T_I32, (uint32_t)(int32_t)v);
    return c ? c->id : IR_NOVAL;
}

static bool block_reaches(const IrFunc *f, const IrBlock *from, const IrBlock *to) {
    if (from == to) return true;
    uint32_t n = f->nblocks;
    if (!n) return false;
    bool *seen = (bool *)calloc(n, sizeof(bool));
    IrBlock **work = (IrBlock **)malloc((size_t)n * sizeof(IrBlock *));
    if (!seen || !work) {
        free(seen);
        free(work);
        return false;
    }
    int top = 0;
    work[top++] = (IrBlock *)from;
    if (from->id >= 0 && (uint32_t)from->id < n) seen[from->id] = true;
    bool found = false;
    while (top > 0) {
        const IrBlock *b = work[--top];
        IrBlock *succ[8];
        uint32_t ns = ir_block_succs(b, succ, 8);
        for (uint32_t k = 0; k < ns; k++) {
            if (succ[k] == to) {
                found = true;
                break;
            }
            int id = succ[k]->id;
            if (id >= 0 && (uint32_t)id < n && !seen[id]) {
                seen[id] = true;
                work[top++] = succ[k];
            }
        }
        if (found) break;
    }
    free(seen);
    free(work);
    return found;
}

static IrPred invert_pred(IrPred p) {
    switch (p) {
        case IR_ICMP_EQ: return IR_ICMP_NE;
        case IR_ICMP_NE: return IR_ICMP_EQ;
        case IR_ICMP_SLT: return IR_ICMP_SGE;
        case IR_ICMP_SLE: return IR_ICMP_SGT;
        case IR_ICMP_SGT: return IR_ICMP_SLE;
        case IR_ICMP_SGE: return IR_ICMP_SLT;
        case IR_ICMP_ULT: return IR_ICMP_UGE;
        case IR_ICMP_ULE: return IR_ICMP_UGT;
        case IR_ICMP_UGT: return IR_ICMP_ULE;
        case IR_ICMP_UGE: return IR_ICMP_ULT;
        default: return p;
    }
}

// ---- range proof ---------------------------------------------------------

// Signed interval of every value an induction variable can take, including the
// value the latch stores after the last body iteration. `cont` is the test
// under which the loop body runs.
static bool iv_fits_i32(int64_t init, int64_t step, int64_t bound, IrPred cont) {
    __int128 mn = init, mx = init;
    if (step > 0) {
        if (cont == IR_ICMP_SLT) {
            if (init < bound) {
                __int128 last = (__int128)init +
                                (((__int128)bound - 1 - init) / step) * step;
                __int128 next = last + step;
                mn = init < last ? init : last;
                mx = next;
            }
        } else if (cont == IR_ICMP_SLE) {
            if (init <= bound) {
                __int128 last = (__int128)init +
                                (((__int128)bound - init) / step) * step;
                __int128 next = last + step;
                mn = init < last ? init : last;
                mx = next;
            }
        } else {
            return false;
        }
    } else if (step < 0) {
        __int128 s = step;
        if (cont == IR_ICMP_SGT) {
            if (init > bound) {
                __int128 last = (__int128)init -
                                (((__int128)init - ((__int128)bound + 1)) / (-s)) *
                                    (-s);
                __int128 next = last + s;
                mn = next;
                mx = init > last ? init : last;
            }
        } else if (cont == IR_ICMP_SGE) {
            if (init >= bound) {
                __int128 last = (__int128)init -
                                (((__int128)init - bound) / (-s)) * (-s);
                __int128 next = last + s;
                mn = next;
                mx = init > last ? init : last;
            }
        } else {
            return false;
        }
    } else {
        return false;
    }
    return mn >= INT32_MIN && mx <= INT32_MAX;
}

// Can an i32 comparison replace an i64 one against this constant? Only signed
// predicates and equality are narrowed here; the value is the i64 sign-extended
// form of a 32-bit counter.
static bool pred_const_fits(int64_t v, IrPred p) {
    switch (p) {
        case IR_ICMP_EQ:
        case IR_ICMP_NE:
        case IR_ICMP_SLT:
        case IR_ICMP_SLE:
        case IR_ICMP_SGT:
        case IR_ICMP_SGE:
            return v >= INT32_MIN && v <= INT32_MAX;
        default:
            return false;
    }
}

// ---- uses of a narrowed value --------------------------------------------

static IrVal sext_after(IrFunc *f, IrInst *def) {
    IrBuilder b;
    ir_builder_init(&b, f->mod, f);
    IrInst *anchor = def->next;
    if (def->op == IR_PHI) {
        while (anchor && anchor->op == IR_PHI) anchor = anchor->next;
    }
    if (anchor)
        ir_builder_before(&b, anchor);
    else
        ir_builder_at(&b, def->block);
    IrInst *sx = ir_conv(&b, IR_SEXT, def->id, IR_T_I64);
    return sx ? sx->id : IR_NOVAL;
}

// `def` was just retyped from i64 to i32. Rewrite each remaining use:
//  - `trunc def to i32` collapses to def,
//  - a signed compare against a 32-bit constant becomes an i32 compare,
//  - a store that puts the value back into the narrowed slot stays i32,
//  - everything else gets one widening sext to i64.
static void fix_uses_after_narrow(IrFunc *f, IrInst *def, IrInst *skip1,
                                  IrInst *skip2, IrVal slot) {
    IrVal val = def->id;
    if (val == IR_NOVAL) return;
    IrVal wide = IR_NOVAL;
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        IrBlock *b = f->blocks[bi];
        IrInst *i = b->first;
        while (i) {
            IrInst *next = i->next;
            if (i == def || i == skip1 || i == skip2 || !uses_val(i, val)) {
                i = next;
                continue;
            }
            if (i->op == IR_STORE && slot != IR_NOVAL &&
                i->u.store.ptr == slot && i->u.store.val == val) {
                i = next;
                continue;
            }
            if (i->op == IR_TRUNC && i->type == IR_T_I32 &&
                i->u.conv.v == val) {
                replace_all_uses(f, i->id, val);
                ir_inst_remove(i);
                i = next;
                continue;
            }
            // A sign/zero extension of the narrowed value is already the
            // widening the 64-bit use asks for; leaving it alone avoids
            // wrapping it in a second extension.
            if ((i->op == IR_ZEXT || i->op == IR_SEXT) &&
                i->type == IR_T_I64 && i->u.conv.v == val) {
                i = next;
                continue;
            }
            if (i->op == IR_ICMP) {
                IrVal other = (i->u.cmp.a == val) ? i->u.cmp.b : i->u.cmp.a;
                int64_t cv = 0;
                if (const_i64(f, other, &cv) &&
                    pred_const_fits(cv, i->u.cmp.pred)) {
                    IrVal nc = const_i32_before(f, i->block, i, cv);
                    if (nc != IR_NOVAL) {
                        if (i->u.cmp.a == other)
                            i->u.cmp.a = nc;
                        else
                            i->u.cmp.b = nc;
                        i = next;
                        continue;
                    }
                }
            }
            if (i->op == IR_PHI) {
                for (uint32_t k = 0; k < i->u.phi.narms; k++) {
                    if (i->u.phi.arms[k].val != val) continue;
                    IrBlock *arm = i->u.phi.arms[k].block;
                    IrBuilder pb;
                    ir_builder_init(&pb, f->mod, f);
                    if (arm && arm->last)
                        ir_builder_before(&pb, arm->last);
                    else
                        ir_builder_at(&pb, arm ? arm : i->block);
                    IrInst *sx = ir_conv(&pb, IR_SEXT, val, IR_T_I64);
                    if (sx) i->u.phi.arms[k].val = sx->id;
                }
                i = next;
                continue;
            }
            if (wide == IR_NOVAL) wide = sext_after(f, def);
            if (wide != IR_NOVAL) ir_inst_replace_operand(i, val, wide);
            i = next;
        }
    }
}

// The compare in a block that tests `v` and feeds its conditional branch, with
// the predicate under which the loop body runs. Returns false when the block
// does not end in such a branch or the compare is not against a constant.
static bool header_test(const IrFunc *f, const IrBlock *h, const IrBlock *latch,
                        IrVal v, IrInst **icmp_out, IrPred *cont_out,
                        int64_t *bound_out) {
    IrInst *last = h->last;
    if (!last || last->op != IR_CONDBR) return false;
    const IrInst *ic = ir_val_def(f, last->u.condbr.cond);
    if (!ic || ic->op != IR_ICMP || ic->block != h) return false;
    IrVal other = IR_NOVAL;
    if (ic->u.cmp.a == v)
        other = ic->u.cmp.b;
    else if (ic->u.cmp.b == v)
        other = ic->u.cmp.a;
    else
        return false;
    int64_t bound = 0;
    if (!const_i64(f, other, &bound)) return false;
    bool t_loop = block_reaches(f, last->u.condbr.t, latch);
    bool f_loop = block_reaches(f, last->u.condbr.f, latch);
    if (t_loop == f_loop) return false;
    *icmp_out = (IrInst *)ic;
    *cont_out = t_loop ? ic->u.cmp.pred : invert_pred(ic->u.cmp.pred);
    *bound_out = bound;
    return true;
}

// The single predecessor of h that is inside the loop, or NULL when the block
// has no back edge or more than one.
static const IrBlock *single_latch(const IrFunc *f, const IrBlock *h) {
    uint32_t np = ir_block_preds(f, h, NULL, 0);
    if (!np) return NULL;
    IrBlock **preds = (IrBlock **)malloc((size_t)np * sizeof(IrBlock *));
    if (!preds) return NULL;
    uint32_t got = ir_block_preds(f, h, preds, np);
    const IrBlock *latch = NULL;
    int count = 0;
    for (uint32_t k = 0; k < got; k++) {
        if (block_reaches(f, h, preds[k])) {
            latch = preds[k];
            count++;
        }
    }
    free(preds);
    return count == 1 ? latch : NULL;
}

// ---- SSA induction variables (a phi with a constant-step back edge) ------

static unsigned narrow_phis(IrFunc *f) {
    unsigned narrowed = 0;
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        IrBlock *h = f->blocks[bi];
        const IrBlock *latch = single_latch(f, h);
        if (!latch) continue;
        for (IrInst *phi = h->first; phi && phi->op == IR_PHI; phi = phi->next) {
            if (phi->type != IR_T_I64 || phi->u.phi.narms != 2) continue;
            int back_k = -1, init_k = -1;
            for (uint32_t k = 0; k < 2; k++) {
                if (phi->u.phi.arms[k].block == latch)
                    back_k = (int)k;
                else
                    init_k = (int)k;
            }
            if (back_k < 0 || init_k < 0) continue;
            IrBlock *init_blk = phi->u.phi.arms[init_k].block;
            if (!init_blk || block_reaches(f, h, init_blk)) continue;
            IrInst *next = (IrInst *)ir_val_def(f, phi->u.phi.arms[back_k].val);
            if (!next || next->block != latch ||
                (next->op != IR_ADD && next->op != IR_SUB))
                continue;
            IrVal stepv = IR_NOVAL;
            if (next->u.bin.a == phi->id)
                stepv = next->u.bin.b;
            else if (next->u.bin.b == phi->id)
                stepv = next->u.bin.a;
            else
                continue;
            int64_t stepc = 0, initv = 0;
            if (!const_i64(f, stepv, &stepc) ||
                !const_i64(f, phi->u.phi.arms[init_k].val, &initv))
                continue;
            int64_t step = next->op == IR_ADD ? stepc : -stepc;
            if (next->op == IR_SUB && stepc == INT64_MIN) continue;
            IrInst *ic = NULL;
            IrPred cont = IR_ICMP_EQ;
            int64_t bound = 0;
            if (!header_test(f, h, latch, phi->id, &ic, &cont, &bound)) continue;
            if (!iv_fits_i32(initv, step, bound, cont)) continue;

            // Narrow the phi, its initial value, the recurrence and the test.
            set_type(f, phi, IR_T_I32);
            IrVal ni = const_i32_before(f, init_blk, init_blk->last, initv);
            IrVal ns = const_i32_before(f, (IrBlock *)latch, next, stepc);
            IrVal nb = const_i32_before(f, h, ic, bound);
            if (ni == IR_NOVAL || ns == IR_NOVAL || nb == IR_NOVAL) {
                // The constants are in range: const_i32_before only fails on a
                // builder with no block, which the callers above prevent.
                continue;
            }
            phi->u.phi.arms[init_k].val = ni;
            set_type(f, next, IR_T_I32);
            ir_inst_replace_operand(next, stepv, ns);
            ir_inst_replace_operand(ic, (ic->u.cmp.a == phi->id)
                                             ? ic->u.cmp.b
                                             : ic->u.cmp.a,
                                    nb);
            fix_uses_after_narrow(f, phi, next, ic, IR_NOVAL);
            narrowed++;
        }
    }
    return narrowed;
}

// ---- frame-slot induction variables (an alloca the latch increments) -----

typedef struct SlotInfo {
    IrInst *slot;
    bool ok;
    IrInst *load_cond;
    IrInst *icmp;
    IrPred cont;
    int64_t bound;
    IrBlock *header;
    IrBlock *latch;
    IrInst *rec_load;
    IrInst *rec_op;
    IrVal rec_step_val;
    int64_t rec_step_const;
    IrInst *rec_store;
    IrInst *init_store;
    int64_t init_value;
} SlotInfo;

static bool slot_only_load_store(const IrFunc *f, IrVal slot) {
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        for (IrInst *i = f->blocks[bi]->first; i; i = i->next) {
            if (!uses_val(i, slot)) continue;
            if (i->op == IR_LOAD && i->u.load.ptr == slot && i->type == IR_T_I64)
                continue;
            if (i->op == IR_STORE && i->u.store.ptr == slot)
                continue;
            return false;
        }
    }
    return true;
}

static bool analyze_slot(IrFunc *f, IrInst *slot, SlotInfo *si) {
    memset(si, 0, sizeof *si);
    si->slot = slot;
    if (!slot_only_load_store(f, slot->id)) return false;
    // Every load must be i64 and every store value i64.
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        for (IrInst *i = f->blocks[bi]->first; i; i = i->next) {
            if (i->op == IR_LOAD && i->u.load.ptr == slot->id &&
                i->type != IR_T_I64)
                return false;
            if (i->op == IR_STORE && i->u.store.ptr == slot->id) {
                IrVal vt = ir_val_type(f, i->u.store.val);
                if (vt != IR_T_I64) return false;
            }
        }
    }
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        IrBlock *h = f->blocks[bi];
        IrInst *last = h->last;
        if (!last || last->op != IR_CONDBR) continue;
        const IrInst *ic = ir_val_def(f, last->u.condbr.cond);
        if (!ic || ic->op != IR_ICMP || ic->block != h) continue;
        // One operand is a load of the slot, the other an i64 constant.
        IrInst *lc = NULL;
        IrVal other = IR_NOVAL;
        for (int side = 0; side < 2; side++) {
            IrVal op = side == 0 ? ic->u.cmp.a : ic->u.cmp.b;
            const IrInst *d = ir_val_def(f, op);
            if (d && d->op == IR_LOAD && d->u.load.ptr == slot->id) {
                lc = (IrInst *)d;
                other = side == 0 ? ic->u.cmp.b : ic->u.cmp.a;
                break;
            }
        }
        if (!lc) continue;
        int64_t bound = 0;
        if (!const_i64(f, other, &bound)) continue;
        const IrBlock *latch = single_latch(f, h);
        if (!latch) continue;
        bool t_loop = block_reaches(f, last->u.condbr.t, latch);
        bool f_loop = block_reaches(f, last->u.condbr.f, latch);
        if (t_loop == f_loop) continue;
        IrPred cont = t_loop ? ic->u.cmp.pred : invert_pred(ic->u.cmp.pred);

        // The latch has must have exactly one store to the slot: the
        // recurrence `v = load; c = const; add/sub; store`.
        IrInst *rec_store = NULL, *rec_load = NULL, *rec_op = NULL;
        IrVal rec_stepv = IR_NOVAL;
        int64_t rec_stepc = 0;
        for (IrInst *i = latch->first; i; i = i->next) {
            if (i->op != IR_STORE || i->u.store.ptr != slot->id) continue;
            if (rec_store) return false;
            rec_store = i;
            IrInst *val = (IrInst *)ir_val_def(f, i->u.store.val);
            if (!val || val->block != latch ||
                (val->op != IR_ADD && val->op != IR_SUB))
                return false;
            IrInst *ld = NULL;
            IrVal sv = IR_NOVAL;
            for (int side = 0; side < 2; side++) {
                IrVal op = side == 0 ? val->u.bin.a : val->u.bin.b;
                const IrInst *d = ir_val_def(f, op);
                if (d && d->op == IR_LOAD && d->u.load.ptr == slot->id &&
                    d->block == latch) {
                    ld = (IrInst *)d;
                    sv = side == 0 ? val->u.bin.b : val->u.bin.a;
                    break;
                }
            }
            if (!ld) return false;
            if (!const_i64(f, sv, &rec_stepc)) return false;
            rec_load = ld;
            rec_op = val;
            rec_stepv = sv;
        }
        if (!rec_store || !rec_load || !rec_op) continue;

        // Every other store must be a single constant initializer outside the
        // loop; a store inside the body would change the counter's range.
        IrInst *init_store = NULL;
        int64_t initv = 0;
        bool bad = false;
        for (uint32_t bj = 0; bj < f->nblocks && !bad; bj++) {
            IrBlock *b = f->blocks[bj];
            for (IrInst *i = b->first; i; i = i->next) {
                if (i->op != IR_STORE || i->u.store.ptr != slot->id) continue;
                if (i == rec_store) continue;
                if (block_reaches(f, h, b)) {
                    bad = true;
                    break;
                }
                int64_t cv = 0;
                if (init_store || !const_i64(f, i->u.store.val, &cv)) {
                    bad = true;
                    break;
                }
                init_store = i;
                initv = cv;
            }
        }
        if (bad || !init_store) continue;
        int64_t step = rec_op->op == IR_ADD ? rec_stepc : -rec_stepc;
        if (rec_op->op == IR_SUB && rec_stepc == INT64_MIN) continue;
        if (!iv_fits_i32(initv, step, bound, cont)) continue;

        si->ok = true;
        si->load_cond = lc;
        si->icmp = (IrInst *)ic;
        si->cont = cont;
        si->bound = bound;
        si->header = h;
        si->latch = (IrBlock *)latch;
        si->rec_load = rec_load;
        si->rec_op = rec_op;
        si->rec_step_val = rec_stepv;
        si->rec_step_const = rec_stepc;
        si->rec_store = rec_store;
        si->init_store = init_store;
        si->init_value = initv;
        return true;
    }
    return false;
}

static unsigned narrow_slots(IrFunc *f) {
    unsigned narrowed = 0;
    IrBlock *entry = ir_func_entry(f);
    if (!entry) return 0;
    // Collect first: the rewrite inserts instructions into the list.
    IrInst **slots = NULL;
    uint32_t nslots = 0;
    for (IrInst *i = entry->first; i; i = i->next) {
        if (i->op != IR_ALLOCA || i->u.alloca.bytes < 4) continue;
        slots = (IrInst **)realloc(slots, (size_t)(nslots + 1) * sizeof(*slots));
        slots[nslots++] = i;
    }
    for (uint32_t si = 0; si < nslots; si++) {
        IrInst *slot = slots[si];
        SlotInfo info;
        if (!analyze_slot(f, slot, &info)) continue;
        // Retype the loads and the increment, then fix each load's uses.
        for (uint32_t bi = 0; bi < f->nblocks; bi++) {
            for (IrInst *i = f->blocks[bi]->first; i; i = i->next) {
                if (i->op == IR_LOAD && i->u.load.ptr == slot->id) {
                    set_type(f, i, IR_T_I32);
                    if (i->u.load.align > 4) i->u.load.align = 4;
                }
            }
        }
        IrVal nb = const_i32_before(f, info.header, info.icmp, info.bound);
        IrVal ns = const_i32_before(f, info.latch, info.rec_op,
                                    info.rec_step_const);
        IrVal ni = const_i32_before(f, info.init_store->block, info.init_store,
                                    info.init_value);
        if (nb == IR_NOVAL || ns == IR_NOVAL || ni == IR_NOVAL) continue;
        IrVal bound_operand =
            (info.icmp->u.cmp.a == info.load_cond->id) ? info.icmp->u.cmp.b
                                                       : info.icmp->u.cmp.a;
        ir_inst_replace_operand(info.icmp, bound_operand, nb);
        set_type(f, info.rec_op, IR_T_I32);
        ir_inst_replace_operand(info.rec_op, info.rec_step_val, ns);
        ir_inst_replace_operand(info.init_store, info.init_store->u.store.val,
                                ni);
        if (info.rec_store->u.store.align > 4) info.rec_store->u.store.align = 4;
        if (info.init_store->u.store.align > 4)
            info.init_store->u.store.align = 4;
        // Reload the slot's loads now that their types changed and rewire the
        // uses that still need a 64-bit value.
        for (uint32_t bi = 0; bi < f->nblocks; bi++) {
            IrBlock *b = f->blocks[bi];
            for (IrInst *i = b->first; i; i = i->next) {
                if (i->op != IR_LOAD || i->u.load.ptr != slot->id) continue;
                IrInst *skip1 = NULL, *skip2 = NULL;
                if (i == info.load_cond) skip1 = info.icmp;
                if (i == info.rec_load) skip2 = info.rec_op;
                fix_uses_after_narrow(f, i, skip1, skip2, slot->id);
            }
        }
        narrowed++;
    }
    free(slots);
    return narrowed;
}

// ---- redundant extension cleanup -----------------------------------------

static bool zext_pred_fits(int64_t v, IrPred p) {
    switch (p) {
        case IR_ICMP_EQ:
        case IR_ICMP_NE:
            return v >= 0 && v <= (int64_t)UINT32_MAX;
        case IR_ICMP_ULT:
        case IR_ICMP_ULE:
        case IR_ICMP_UGT:
        case IR_ICMP_UGE:
            return v >= 0 && v <= (int64_t)UINT32_MAX;
        default:
            return false;
    }
}

static bool all_uses_narrowable_icmp(const IrFunc *f, IrInst *w) {
    bool any = false;
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        for (IrInst *i = f->blocks[bi]->first; i; i = i->next) {
            if (!uses_val(i, w->id)) continue;
            any = true;
            if (i->op != IR_ICMP) return false;
            IrVal other = (i->u.cmp.a == w->id) ? i->u.cmp.b : i->u.cmp.a;
            int64_t cv = 0;
            if (!const_i64(f, other, &cv)) return false;
            if (w->op == IR_SEXT) {
                if (!pred_const_fits(cv, i->u.cmp.pred)) return false;
            } else {
                if (!zext_pred_fits(cv, i->u.cmp.pred)) return false;
            }
        }
    }
    return any;
}

static void rewrite_narrowable_icmps(IrFunc *f, IrInst *w) {
    IrVal src = w->u.conv.v;
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        IrBlock *b = f->blocks[bi];
        for (IrInst *i = b->first; i; i = i->next) {
            if (i->op != IR_ICMP || !uses_val(i, w->id)) continue;
            IrVal other = (i->u.cmp.a == w->id) ? i->u.cmp.b : i->u.cmp.a;
            int64_t cv = 0;
            if (!const_i64(f, other, &cv)) continue;
            IrVal nc = const_i32_before(f, b, i, cv);
            if (nc == IR_NOVAL) continue;
            if (i->u.cmp.a == w->id)
                i->u.cmp.a = src;
            else
                i->u.cmp.b = src;
            if (i->u.cmp.a == other)
                i->u.cmp.a = nc;
            else
                i->u.cmp.b = nc;
        }
    }
    replace_all_uses(f, w->id, src);
}

static unsigned cleanup_extensions(IrFunc *f) {
    unsigned removed = 0;
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t bi = 0; bi < f->nblocks; bi++) {
            IrBlock *b = f->blocks[bi];
            IrInst *i = b->first;
            while (i) {
                IrInst *next = i->next;
                if (i->op == IR_TRUNC && i->type == IR_T_I32) {
                    const IrInst *x = ir_val_def(f, i->u.conv.v);
                    if (x && (x->op == IR_ZEXT || x->op == IR_SEXT) &&
                        ir_val_type(f, x->u.conv.v) == IR_T_I32) {
                        replace_all_uses(f, i->id, x->u.conv.v);
                        ir_inst_remove(i);
                        removed++;
                        changed = true;
                        i = next;
                        continue;
                    }
                }
                if ((i->op == IR_ZEXT || i->op == IR_SEXT) &&
                    i->type == IR_T_I64 &&
                    ir_val_type(f, i->u.conv.v) == IR_T_I32 &&
                    all_uses_narrowable_icmp(f, i)) {
                    IrVal w = i->id;
                    rewrite_narrowable_icmps(f, i);
                    ir_inst_remove(i);
                    (void)w;
                    removed++;
                    changed = true;
                    i = next;
                    continue;
                }
                i = next;
            }
        }
    }
    return removed;
}

// ---- entry points --------------------------------------------------------

unsigned opt_narrow_func(IrFunc *f) {
    if (!f || f->is_decl) return 0;
    unsigned n = 0;
    n += narrow_phis(f);
    n += narrow_slots(f);
    cleanup_extensions(f);
    return n;
}

unsigned opt_narrow_module(IrModule *m) {
    if (!m) return 0;
    unsigned n = 0;
    for (IrFunc *f = m->funcs; f; f = f->next) n += opt_narrow_func(f);
    return n;
}

// Pipeline hook (compiler/opt.h): the pass reports how many recurrence edits
// it made, which is the count the driver's pass record carries.
OptPassResult opt_narrow(IrModule *m) {
    OptPassResult r = {false, 0};
    unsigned edited = opt_narrow_module(m);
    r.changed = edited > 0;
    r.edits = edited;
    return r;
}
