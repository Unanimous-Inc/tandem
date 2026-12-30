// Leaf-function inlining at the own-IR level (docs/without-llvm.md S9).
//
// A small leaf function (no calls of its own, body at most the cost threshold)
// is cloned into each direct call site. Cloning maps the callee's parameters
// to the call's arguments, copies its blocks under fresh labels, hoists its
// allocas to the caller's entry block (the verifier only allows slots there),
// and joins every return through a phi in a continuation block.
//
// The knob is TANDEM_OPT_INLINE:
//   unset or empty  the pass runs at OPT_INLINE_MAX_COST
//   0               the pass is off (the -O0 column)
//   N > 0           the pass runs with N as the cost threshold
#include "opt_inline.h"
#include "opt.h"

#include <stdlib.h>
#include <string.h>

// The cost threshold, in IR instructions of the callee body (terminators and
// allocas included). A callee at or under this count is small enough to copy
// at every call site. A leaf helper's slot loads and stores count against it;
// the call it replaces is the dispatch, argv normalization and indirect
// boundary the clone removes.
#define OPT_INLINE_MAX_COST 24

static int inline_limit(void) {
    const char *env = getenv("TANDEM_OPT_INLINE");
    if (!env || !*env) return OPT_INLINE_MAX_COST;
    char *end = NULL;
    long v = strtol(env, &end, 10);
    if (end == env || *end) return OPT_INLINE_MAX_COST;
    if (v <= 0) return 0;
    if (v > 4096) v = 4096;
    return (int)v;
}

typedef struct {
    IrFunc *func;
    uint32_t cost;
    bool eligible;
} InlineCand;

// A direct call site is eligible when its callee is a module function, leaf
// (no call or calli anywhere in its body), non-variadic, has a body and costs
// at most the threshold. A non-void callee must return a value on at least one
// path, so the continuation phi has an arm.
static bool cand_eligible(IrFunc *f, uint32_t *out_cost) {
    if (!f || f->is_decl || f->nblocks == 0) return false;
    if (f->sig && f->sig->variadic) return false;
    uint32_t cost = 0;
    bool has_value_ret = false;
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        for (const IrInst *i = f->blocks[bi]->first; i; i = i->next) {
            cost++;
            if (i->op == IR_CALL || i->op == IR_CALLI) return false;
            if (i->op == IR_RET && i->u.ret.val != IR_NOVAL) has_value_ret = true;
        }
    }
    if (f->sig && f->sig->ret != IR_T_VOID && !has_value_ret) return false;
    *out_cost = cost;
    return true;
}

static IrVal add_value(IrModule *m, IrFunc *f, IrType t, IrInst *def, IrBlock *block) {
    if (f->nvalues == f->cap_values) {
        uint32_t old = f->cap_values;
        f->cap_values = old ? old * 2 : 8;
        f->values = (IrValInfo *)ir_realloc(m, f->values,
                                            (size_t)old * sizeof(IrValInfo),
                                            (size_t)f->cap_values * sizeof(IrValInfo));
    }
    IrVal id = (IrVal)f->nvalues++;
    f->values[id].type = t;
    f->values[id].def = def;
    f->values[id].block = block;
    return id;
}

static IrInst *inst_new(IrModule *m, IrOp op, IrType type, IrBlock *block) {
    IrInst *i = (IrInst *)ir_alloc(m, sizeof *i);
    i->op = op;
    i->type = type;
    i->id = IR_NOVAL;
    i->block = block;
    return i;
}

static IrBlock *new_block(IrFunc *f, const char *tag, unsigned *seq) {
    char buf[64];
    for (;;) {
        snprintf(buf, sizeof buf, "%s%u", tag, (*seq)++);
        if (!ir_block_find(f, buf)) return ir_block_new(f, buf);
    }
}

static IrVal map_val(const IrVal *map, uint32_t n, IrVal v) {
    if (v == IR_NOVAL) return IR_NOVAL;
    return v < n && map[v] != IR_NOVAL ? map[v] : v;
}

typedef struct {
    IrVal val;
    IrBlock *block;
} RetArm;

// Inserts a cloned alloca into the caller's entry block after any leading phis.
static void place_entry_alloca(IrBlock *entry, IrInst *inst) {
    IrInst *pos = entry->first;
    while (pos && pos->op == IR_PHI) pos = pos->next;
    if (!pos)
        ir_inst_append(entry, inst);
    else
        ir_inst_insert_before(entry, pos, inst);
}

// Clones one instruction's operand fields, remapping values through `vmap` and
// branch targets through `bmap`. The clone is not linked yet.
static void clone_operands(IrModule *m, IrInst *c, const IrInst *src, const IrVal *vmap,
                           uint32_t nvals, IrBlock **bmap, uint32_t nblocks) {
    switch (src->op) {
        case IR_CONST:
            c->u.c = src->u.c;
            break;
        case IR_GLOBAL:
            c->u.global.name = src->u.global.name;
            break;
        case IR_ALLOCA: case IR_BR: case IR_UNREACHABLE: case IR_RET:
            break;
        case IR_NEG: case IR_FNEG:
            c->u.bin.a = map_val(vmap, nvals, src->u.bin.a);
            break;
        case IR_ADD: case IR_SUB: case IR_MUL: case IR_SDIV: case IR_UDIV:
        case IR_SREM: case IR_UREM: case IR_AND: case IR_OR: case IR_XOR:
        case IR_SHL: case IR_LSHR: case IR_ASHR: case IR_FADD: case IR_FSUB:
        case IR_FMUL: case IR_FDIV: case IR_FREM:
            c->u.bin.a = map_val(vmap, nvals, src->u.bin.a);
            c->u.bin.b = map_val(vmap, nvals, src->u.bin.b);
            break;
        case IR_ICMP: case IR_FCMP:
            c->u.cmp.pred = src->u.cmp.pred;
            c->u.cmp.a = map_val(vmap, nvals, src->u.cmp.a);
            c->u.cmp.b = map_val(vmap, nvals, src->u.cmp.b);
            break;
        case IR_TRUNC: case IR_ZEXT: case IR_SEXT: case IR_SITOFP:
        case IR_UITOFP: case IR_FPTOSI: case IR_FPTOUI: case IR_INTOP:
        case IR_PTRTOI: case IR_BITCAST:
            c->u.conv.v = map_val(vmap, nvals, src->u.conv.v);
            break;
        case IR_LOAD:
            c->u.load.ptr = map_val(vmap, nvals, src->u.load.ptr);
            c->u.load.align = src->u.load.align;
            break;
        case IR_STORE:
            c->u.store.ptr = map_val(vmap, nvals, src->u.store.ptr);
            c->u.store.val = map_val(vmap, nvals, src->u.store.val);
            c->u.store.align = src->u.store.align;
            break;
        case IR_GEP:
            c->u.gep.base = map_val(vmap, nvals, src->u.gep.base);
            c->u.gep.off = map_val(vmap, nvals, src->u.gep.off);
            break;
        case IR_MEMCPY:
            c->u.memcpy.dst = map_val(vmap, nvals, src->u.memcpy.dst);
            c->u.memcpy.src = map_val(vmap, nvals, src->u.memcpy.src);
            c->u.memcpy.len = map_val(vmap, nvals, src->u.memcpy.len);
            c->u.memcpy.align = src->u.memcpy.align;
            break;
        case IR_MEMSET:
            c->u.memset.dst = map_val(vmap, nvals, src->u.memset.dst);
            c->u.memset.val = map_val(vmap, nvals, src->u.memset.val);
            c->u.memset.len = map_val(vmap, nvals, src->u.memset.len);
            c->u.memset.align = src->u.memset.align;
            break;
        case IR_CONDBR:
            c->u.condbr.cond = map_val(vmap, nvals, src->u.condbr.cond);
            c->u.condbr.t = bmap[src->u.condbr.t->id];
            c->u.condbr.f = bmap[src->u.condbr.f->id];
            break;
        case IR_SWITCH: {
            c->u.sw.val = map_val(vmap, nvals, src->u.sw.val);
            c->u.sw.def = bmap[src->u.sw.def->id];
            c->u.sw.ncases = src->u.sw.ncases;
            if (src->u.sw.ncases) {
                IrCase *cases = (IrCase *)ir_alloc(m, src->u.sw.ncases * sizeof(IrCase));
                for (uint32_t k = 0; k < src->u.sw.ncases; k++) {
                    cases[k].key = src->u.sw.cases[k].key;
                    cases[k].dest = bmap[src->u.sw.cases[k].dest->id];
                }
                c->u.sw.cases = cases;
            }
            break;
        }
        case IR_PHI: {
            c->u.phi.narms = src->u.phi.narms;
            if (src->u.phi.narms) {
                IrPhiArm *arms =
                    (IrPhiArm *)ir_alloc(m, src->u.phi.narms * sizeof(IrPhiArm));
                for (uint32_t k = 0; k < src->u.phi.narms; k++) {
                    arms[k].val = map_val(vmap, nvals, src->u.phi.arms[k].val);
                    arms[k].block = bmap[src->u.phi.arms[k].block->id];
                }
                c->u.phi.arms = arms;
            }
            break;
        }
        case IR_CALL: case IR_CALLI: {
            c->u.call.callee = src->u.call.callee;
            c->u.call.callee_val = map_val(vmap, nvals, src->u.call.callee_val);
            c->u.call.sig = src->u.call.sig;
            c->u.call.flags = src->u.call.flags;
            c->u.call.nargs = src->u.call.nargs;
            if (src->u.call.nargs) {
                IrVal *args = (IrVal *)ir_alloc(m, src->u.call.nargs * sizeof(IrVal));
                for (uint32_t k = 0; k < src->u.call.nargs; k++)
                    args[k] = map_val(vmap, nvals, src->u.call.args[k]);
                c->u.call.args = args;
            }
            break;
        }
        default:
            break;
    }
}

// Rewrites every use of `old` in the caller, including phi arms.
static void replace_uses(IrFunc *f, IrVal old, IrVal repl) {
    for (uint32_t bi = 0; bi < f->nblocks; bi++)
        for (IrInst *i = f->blocks[bi]->first; i; i = i->next)
            ir_inst_replace_operand(i, old, repl);
}

static bool inline_call(IrModule *m, IrFunc *caller, IrInst *call, IrFunc *callee,
                        unsigned *label_seq) {
    IrBlock *b = call->block;
    if (!b) return false;
    if (!callee->sig || callee->sig->nparams != call->u.call.nargs) return false;
    if (call->type != callee->sig->ret) return false;
    if (callee->nblocks == 0) return false;

    // Parameter map: callee parameter ids are 0..nparams-1.
    IrVal *vmap = (IrVal *)malloc((size_t)(callee->nvalues ? callee->nvalues : 1) * sizeof(IrVal));
    if (!vmap) return false;
    for (uint32_t i = 0; i < callee->nvalues; i++) vmap[i] = IR_NOVAL;
    for (uint32_t i = 0; i < callee->nparams; i++)
        vmap[callee->params[i]] = call->u.call.args[i];

    IrBlock **bmap = (IrBlock **)calloc(callee->nblocks, sizeof(IrBlock *));
    if (!bmap) {
        free(vmap);
        return false;
    }

    // Every block can end in at most one return.
    RetArm *arms = (RetArm *)malloc((size_t)callee->nblocks * sizeof(RetArm));
    if (!arms) {
        free(vmap);
        free(bmap);
        return false;
    }
    IrBlock *cont = new_block(caller, "inl_cont", label_seq);
    for (uint32_t i = 0; i < callee->nblocks; i++)
        bmap[i] = new_block(caller, "inl_blk", label_seq);

    uint32_t narms = 0;
    IrBlock *entry = caller->blocks[0];

    // Two phases: create every cloned instruction and assign its fresh value
    // id first, then fill the operands. A phi arm can name a value defined in
    // a later block (promotion puts loop-header phis in front of their
    // back-edge values), so the value map has to be complete before any
    // operand is mapped.
    uint32_t ncallee_insts = 0;
    for (uint32_t bi = 0; bi < callee->nblocks; bi++)
        for (const IrInst *src = callee->blocks[bi]->first; src; src = src->next)
            ncallee_insts++;
    typedef struct {
        const IrInst *src;
        IrInst *clone;
        uint32_t block_index;
    } PendingClone;
    PendingClone *pending = (PendingClone *)malloc(
        (size_t)(ncallee_insts ? ncallee_insts : 1) * sizeof *pending);
    if (!pending) {
        free(arms);
        free(bmap);
        free(vmap);
        return false;
    }
    uint32_t npending = 0;
    for (uint32_t bi = 0; bi < callee->nblocks; bi++) {
        const IrBlock *cb = callee->blocks[bi];
        IrBlock *dest = bmap[bi];
        for (const IrInst *src = cb->first; src; src = src->next) {
            if (src->op == IR_ALLOCA) {
                IrInst *c = inst_new(m, IR_ALLOCA, src->type, entry);
                c->u.alloca.bytes = src->u.alloca.bytes;
                c->u.alloca.align = src->u.alloca.align;
                IrVal id = add_value(m, caller, src->type, c, entry);
                c->id = id;
                vmap[src->id] = id;
                place_entry_alloca(entry, c);
                continue;
            }
            IrInst *c = inst_new(m, src->op, src->type, dest);
            if (src->id != IR_NOVAL) {
                IrVal id = add_value(m, caller, src->type, c, dest);
                c->id = id;
                vmap[src->id] = id;
            }
            pending[npending].src = src;
            pending[npending].clone = c;
            pending[npending].block_index = bi;
            npending++;
        }
    }
    for (uint32_t k = 0; k < npending; k++) {
        const IrInst *src = pending[k].src;
        IrInst *c = pending[k].clone;
        IrBlock *dest = bmap[pending[k].block_index];
        if (src->op == IR_RET) {
            c->op = IR_BR;
            c->type = IR_T_VOID;
            c->u.br.dest = cont;
            ir_inst_append(dest, c);
            if (src->u.ret.val != IR_NOVAL) {
                arms[narms].val = map_val(vmap, callee->nvalues, src->u.ret.val);
                arms[narms].block = dest;
                narms++;
            }
            continue;
        }
        if (src->op == IR_BR)
            c->u.br.dest = bmap[src->u.br.dest->id];
        else if (src->op == IR_UNREACHABLE)
            ;
        else
            clone_operands(m, c, src, vmap, callee->nvalues, bmap, callee->nblocks);
        ir_inst_append(dest, c);
    }
    free(pending);

    // Successors of the split block now see `cont` as their predecessor.
    for (uint32_t bi = 0; bi < caller->nblocks; bi++) {
        IrBlock *blk = caller->blocks[bi];
        if (blk == cont || blk == b) continue;
        bool cloned = false;
        for (uint32_t k = 0; k < callee->nblocks; k++)
            if (blk == bmap[k]) {
                cloned = true;
                break;
            }
        if (cloned) continue;
        for (IrInst *i = blk->first; i; i = i->next) {
            if (i->op != IR_PHI) break;
            for (uint32_t k = 0; k < i->u.phi.narms; k++)
                if (i->u.phi.arms[k].block == b) i->u.phi.arms[k].block = cont;
        }
    }

    // Move the remainder of the split block into the continuation. An alloca
    // in that tail (the lowering can place one after the call in the entry
    // block) has to stay in the entry block, so it moves there instead.
    IrInst *cur = call->next;
    while (cur) {
        IrInst *next = cur->next;
        ir_inst_remove(cur);
        if (cur->op == IR_ALLOCA) {
            cur->block = entry;
            place_entry_alloca(entry, cur);
        } else {
            ir_inst_append(cont, cur);
            if (cur->id != IR_NOVAL) caller->values[cur->id].block = cont;
        }
        cur = next;
    }
    ir_inst_remove(call);

    // Replace the call with a branch into the cloned entry, and close the
    // split block with it.
    IrInst *br = inst_new(m, IR_BR, IR_T_VOID, b);
    br->u.br.dest = bmap[0];
    ir_inst_append(b, br);

    // The call's value becomes the return phi in the continuation.
    IrVal call_val = call->id;
    if (call_val != IR_NOVAL && call->type != IR_T_VOID) {
        IrInst *phi = inst_new(m, IR_PHI, call->type, cont);
        if (narms) {
            IrPhiArm *pa = (IrPhiArm *)ir_alloc(m, narms * sizeof(IrPhiArm));
            for (uint32_t k = 0; k < narms; k++) {
                pa[k].val = arms[k].val;
                pa[k].block = arms[k].block;
            }
            phi->u.phi.arms = pa;
            phi->u.phi.narms = narms;
        }
        IrVal pid = add_value(m, caller, call->type, phi, cont);
        phi->id = pid;
        if (cont->first)
            ir_inst_insert_before(cont, cont->first, phi);
        else
            ir_inst_append(cont, phi);
        replace_uses(caller, call_val, pid);
        caller->values[call_val].def = NULL;
        caller->values[call_val].block = NULL;
    } else if (call_val != IR_NOVAL) {
        caller->values[call_val].def = NULL;
        caller->values[call_val].block = NULL;
    }

    free(arms);
    free(bmap);
    free(vmap);
    return true;
}

int opt_inline_module(IrModule *m) {
    int limit = inline_limit();
    if (!m || limit <= 0) return 0;

    uint32_t nfuncs = 0;
    for (IrFunc *f = m->funcs; f; f = f->next) nfuncs++;
    InlineCand *cands = (InlineCand *)calloc(nfuncs ? nfuncs : 1, sizeof(InlineCand));
    if (!cands) return 0;
    uint32_t ci = 0;
    for (IrFunc *f = m->funcs; f; f = f->next, ci++) {
        cands[ci].func = f;
        uint32_t cost = 0;
        cands[ci].eligible = cand_eligible(f, &cost) && cost <= (uint32_t)limit;
        cands[ci].cost = cost;
    }

    int inlined = 0;
    for (IrFunc *caller = m->funcs; caller; caller = caller->next) {
        if (caller->is_decl) continue;
        // Snapshot the original call instructions: inlining appends blocks and
        // moves the suffix of a split block, but never creates a new call.
        IrInst **sites = NULL;
        uint32_t nsites = 0, cap = 0;
        for (uint32_t bi = 0; bi < caller->nblocks; bi++) {
            for (IrInst *i = caller->blocks[bi]->first; i; i = i->next) {
                if (i->op != IR_CALL) continue;
                if (i->u.call.flags & IR_CALL_TAIL) continue;
                if (nsites == cap) {
                    cap = cap ? cap * 2 : 8;
                    IrInst **grown = (IrInst **)realloc(sites, cap * sizeof(IrInst *));
                    if (!grown) break;
                    sites = grown;
                }
                sites[nsites++] = i;
            }
        }
        unsigned label_seq = 0;
        for (uint32_t si = 0; si < nsites; si++) {
            IrInst *call = sites[si];
            if (!call || call->op != IR_CALL || !call->block) continue;
            IrFunc *callee = ir_module_find_func(m, call->u.call.callee);
            if (!callee) continue;
            InlineCand *cand = NULL;
            for (uint32_t k = 0; k < nfuncs; k++)
                if (cands[k].func == callee) {
                    cand = &cands[k];
                    break;
                }
            if (!cand || !cand->eligible) continue;
            if (inline_call(m, caller, call, callee, &label_seq)) inlined++;
        }
        free(sites);
    }
    free(cands);
    return inlined;
}

// Pipeline hook (compiler/opt.h): the pass reports how many call sites it
// inlined, which is the count the driver's pass record carries.
OptPassResult opt_inline(IrModule *m) {
    OptPassResult r = {false, 0};
    int inlined = opt_inline_module(m);
    r.changed = inlined > 0;
    r.edits = inlined > 0 ? (uint32_t)inlined : 0;
    return r;
}
