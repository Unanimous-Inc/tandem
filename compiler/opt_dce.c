#include "opt_dce.h"

#include <stdlib.h>

// ---- reachability --------------------------------------------------------

static int find_block_index(const IrFunc *f, const IrBlock *b) {
    if (!b) return -1;
    for (uint32_t i = 0; i < f->nblocks; i++)
        if (f->blocks[i] == b) return (int)i;
    return -1;
}

static void push_succ(const IrFunc *f, const IrBlock *target, bool *reach,
                      uint32_t *stack, uint32_t *sp) {
    int di = find_block_index(f, target);
    if (di < 0 || reach[di]) return;
    reach[di] = true;
    stack[(*sp)++] = (uint32_t)di;
}

static bool *find_reachable(const IrFunc *f) {
    uint32_t n = f->nblocks;
    bool *reach = (bool *)calloc(n ? n : 1, sizeof(*reach));
    if (!reach) return NULL;
    if (n == 0) return reach;
    uint32_t *stack = (uint32_t *)malloc((size_t)n * sizeof(*stack));
    if (!stack) {
        free(reach);
        return NULL;
    }
    uint32_t sp = 0;
    reach[0] = true;
    stack[sp++] = 0;
    while (sp) {
        const IrBlock *b = f->blocks[stack[--sp]];
        const IrInst *t = b->last;
        if (!t) continue;
        if (t->op == IR_BR) {
            push_succ(f, t->u.br.dest, reach, stack, &sp);
        } else if (t->op == IR_CONDBR) {
            push_succ(f, t->u.condbr.t, reach, stack, &sp);
            push_succ(f, t->u.condbr.f, reach, stack, &sp);
        } else if (t->op == IR_SWITCH) {
            push_succ(f, t->u.sw.def, reach, stack, &sp);
            for (uint32_t k = 0; k < t->u.sw.ncases; k++)
                push_succ(f, t->u.sw.cases[k].dest, reach, stack, &sp);
        }
    }
    free(stack);
    return reach;
}

// Drops phi arms that name a block no longer in the function.
static void prune_phi_arms(IrFunc *f) {
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        IrBlock *b = f->blocks[bi];
        for (IrInst *in = b->first; in && in->op == IR_PHI; in = in->next) {
            uint32_t w = 0;
            for (uint32_t k = 0; k < in->u.phi.narms; k++) {
                IrBlock *from = in->u.phi.arms[k].block;
                if (from && from->func == f && from->id >= 0)
                    in->u.phi.arms[w++] = in->u.phi.arms[k];
            }
            in->u.phi.narms = w;
        }
    }
}

// Drops blocks unreachable from the entry block, which is what remains after
// branch folding turns a conditional join into a direct branch.
static uint32_t remove_unreachable_blocks(IrFunc *f) {
    bool *reach = find_reachable(f);
    if (!reach) return 0;
    uint32_t removed = 0;
    uint32_t w = 0;
    for (uint32_t i = 0; i < f->nblocks; i++) {
        IrBlock *b = f->blocks[i];
        if (!reach[i]) {
            while (b->first) {
                ir_inst_remove(b->first);
                removed++;
            }
            b->func = NULL;
            b->id = -1;
            continue;
        }
        f->blocks[w++] = b;
    }
    f->nblocks = w;
    for (uint32_t i = 0; i < w; i++) f->blocks[i]->id = (int)i;
    prune_phi_arms(f);
    free(reach);
    return removed;
}

// ---- entry points ---------------------------------------------------------

uint32_t opt_dce_func(IrFunc *f) {
    if (!f || f->is_decl || f->nblocks == 0) return 0;
    return remove_unreachable_blocks(f);
}

uint32_t opt_dce_module(IrModule *m) {
    if (!m) return 0;
    uint32_t removed = 0;
    for (IrFunc *f = m->funcs; f; f = f->next)
        removed += opt_dce_func(f);
    return removed;
}
