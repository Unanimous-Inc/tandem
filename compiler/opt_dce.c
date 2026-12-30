#include "opt_dce.h"
#include "opt.h"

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

// ---- dead instructions ----------------------------------------------------

// True when the instruction can be removed if its result is unused: it has no
// observable effect and cannot trap. Loads, stores, memory ops, control flow,
// divisions/remainders, and calls not marked pure are deliberately excluded.
static bool removable_when_unused(const IrInst *i) {
    switch (i->op) {
        case IR_CONST:
        case IR_ALLOCA:
        case IR_GLOBAL:
        case IR_GEP:
        case IR_ADD:
        case IR_SUB:
        case IR_MUL:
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
        case IR_PHI:
            return true;
        case IR_CALL:
        case IR_CALLI:
            return (i->u.call.flags & IR_CALL_PURE) &&
                   !(i->u.call.flags & IR_CALL_SAFEPOINT);
        default:
            return false;
    }
}

typedef struct {
    IrInst **items;
    uint32_t n, cap;
} InstStack;

static void stack_push(InstStack *s, IrInst *i) {
    if (s->n == s->cap) {
        uint32_t nc = s->cap ? s->cap * 2 : 32;
        IrInst **ni = (IrInst **)realloc(s->items, (size_t)nc * sizeof(*ni));
        if (!ni) return;
        s->items = ni;
        s->cap = nc;
    }
    s->items[s->n++] = i;
}

static IrInst *stack_pop(InstStack *s) {
    return s->n ? s->items[--s->n] : NULL;
}

static uint32_t max_operand_count(const IrFunc *f) {
    uint32_t max = 0;
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        for (IrInst *in = f->blocks[bi]->first; in; in = in->next) {
            uint32_t n = ir_inst_operands(in, NULL, 0);
            if (n > max) max = n;
        }
    }
    return max;
}

static uint32_t eliminate_dead_instructions(IrFunc *f) {
    if (f->nblocks == 0) return 0;
    uint32_t maxops = max_operand_count(f);
    IrVal *ops = maxops ? (IrVal *)malloc((size_t)maxops * sizeof(*ops)) : NULL;
    uint32_t *uses =
        (uint32_t *)calloc(f->nvalues ? f->nvalues : 1, sizeof(*uses));
    if ((maxops && !ops) || !uses) {
        free(ops);
        free(uses);
        return 0;
    }

    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        for (IrInst *in = f->blocks[bi]->first; in; in = in->next) {
            uint32_t n = ir_inst_operands(in, ops, maxops);
            for (uint32_t k = 0; k < n; k++)
                if (ops[k] < f->nvalues) uses[ops[k]]++;
        }
    }

    InstStack work = {0};
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        for (IrInst *in = f->blocks[bi]->first; in; in = in->next) {
            if (!removable_when_unused(in)) continue;
            if (in->id == IR_NOVAL ||
                (in->id < f->nvalues && uses[in->id] == 0))
                stack_push(&work, in);
        }
    }

    uint32_t removed = 0;
    IrInst *in;
    while ((in = stack_pop(&work)) != NULL) {
        if (!in->block || !removable_when_unused(in)) continue;
        if (in->id != IR_NOVAL && in->id < f->nvalues &&
            uses[in->id] != 0)
            continue;
        uint32_t n = ir_inst_operands(in, ops, maxops);
        ir_inst_remove(in);
        removed++;
        for (uint32_t k = 0; k < n; k++) {
            IrVal v = ops[k];
            if (v >= f->nvalues || uses[v] == 0) continue;
            uses[v]--;
            if (uses[v] != 0) continue;
            IrInst *def = (IrInst *)ir_val_def(f, v);
            if (def && def->block && removable_when_unused(def))
                stack_push(&work, def);
        }
    }

    free(work.items);
    free(ops);
    free(uses);
    return removed;
}

// ---- entry points ---------------------------------------------------------

uint32_t opt_dce_func(IrFunc *f) {
    if (!f || f->is_decl || f->nblocks == 0) return 0;
    uint32_t removed = remove_unreachable_blocks(f);
    removed += eliminate_dead_instructions(f);
    return removed;
}

uint32_t opt_dce_module(IrModule *m) {
    if (!m) return 0;
    uint32_t removed = 0;
    for (IrFunc *f = m->funcs; f; f = f->next)
        removed += opt_dce_func(f);
    return removed;
}

// Pipeline hook (compiler/opt.h): the pass reports how many instructions it
// removed, which is the count the driver's pass record carries.
OptPassResult opt_dce(IrModule *m) {
    OptPassResult r = {false, 0};
    uint32_t removed = opt_dce_module(m);
    r.changed = removed > 0;
    r.edits = removed;
    return r;
}
