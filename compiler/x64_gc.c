// GC stack maps for the own x86-64 backend (docs/without-llvm.md §2, §1).
//
// Two jobs:
//   1. liveness over the IR so a safepoint knows which values survive the call;
//   2. the x64.c hook that records those values' frame slots in the collector's
//      `tandem_gc_maps` format (runtime/gcmap.h).
//
// The frame-slot backend stores every IR value in its own frame slot, so the
// live set maps directly to slot offsets. A frame whose slots exceed the
// record's capacity emits no record: the collector then conservatively scans
// that frame instead of risking a missed slot.

#include "x64_gc.h"

#include <stdlib.h>
#include <string.h>

#include "../runtime/gcmap.h"

// ---- value type and call classification ----------------------------------

bool x64_gc_value_may_reference(IrType t) {
    return t == IR_T_I64 || t == IR_T_PTR;
}

bool x64_gc_is_safepoint_call(const IrInst *call) {
    if (!call) return false;
    if (call->op != IR_CALL && call->op != IR_CALLI) return false;
    if (call->u.call.flags & IR_CALL_SAFEPOINT) return true;
    return !(call->u.call.flags & IR_CALL_PURE);
}

// Runtime functions that cannot allocate: comparisons, hashing and the pure
// conversions. Everything else runtime names, and every external symbol, is
// treated as able to allocate.
static const char *const non_allocating[] = {
    "tandem_str_eq", "tandem_str_cmp", "tandem_str_hash", "tandem_str_bytes_are_ascii",
    "tandem_val_kind", "tandem_is_number", "tandem_is_string", "tandem_is_array",
    "tandem_typeof_name", "tandem_gc_live_bytes", "tandem_mem_stats", NULL
};

bool x64_gc_call_allocates(const char *callee) {
    if (!callee || !*callee) return true;
    for (int i = 0; non_allocating[i]; i++)
        if (strcmp(callee, non_allocating[i]) == 0) return false;
    return true;
}

// ---- IR operand/def helpers ----------------------------------------------

static uint32_t inst_uses(const IrInst *i, IrVal *out, uint32_t cap) {
    uint32_t n = 0;
#define ADD(v) do { IrVal _v = (v); if (_v != IR_NOVAL) { if (n < cap) out[n] = _v; n++; } } while (0)
    if (!i) return 0;
    switch (i->op) {
    case IR_CONST: case IR_ALLOCA: case IR_GLOBAL: case IR_BR:
    case IR_UNREACHABLE: case IR_RET:
        if (i->op == IR_RET && i->u.ret.val != IR_NOVAL) ADD(i->u.ret.val);
        break;
    case IR_NEG: case IR_FNEG:
        ADD(i->u.bin.a);
        break;
    case IR_CALL: {
        for (uint32_t k = 0; k < i->u.call.nargs; k++) ADD(i->u.call.args[k]);
        break;
    }
    case IR_CALLI: {
        ADD(i->u.call.callee_val);
        for (uint32_t k = 0; k < i->u.call.nargs; k++) ADD(i->u.call.args[k]);
        break;
    }
    case IR_ICMP: case IR_FCMP:
        ADD(i->u.cmp.a); ADD(i->u.cmp.b);
        break;
    case IR_TRUNC: case IR_ZEXT: case IR_SEXT: case IR_SITOFP:
    case IR_UITOFP: case IR_FPTOSI: case IR_FPTOUI:
        ADD(i->u.conv.v);
        break;
    case IR_LOAD:
        ADD(i->u.load.ptr);
        break;
    case IR_STORE:
        ADD(i->u.store.ptr); ADD(i->u.store.val);
        break;
    case IR_GEP:
        ADD(i->u.gep.base); ADD(i->u.gep.off);
        break;
    case IR_MEMCPY:
        ADD(i->u.memcpy.dst); ADD(i->u.memcpy.src); ADD(i->u.memcpy.len);
        break;
    case IR_MEMSET:
        ADD(i->u.memset.dst); ADD(i->u.memset.val); ADD(i->u.memset.len);
        break;
    case IR_CONDBR:
        ADD(i->u.condbr.cond);
        break;
    case IR_SWITCH:
        ADD(i->u.sw.val);
        break;
    case IR_PHI:
        for (uint32_t k = 0; k < i->u.phi.narms; k++) ADD(i->u.phi.arms[k].val);
        break;
    default:
        // Binary arithmetic shares u.bin.
        ADD(i->u.bin.a);
        if (i->op != IR_NEG && i->op != IR_FNEG) ADD(i->u.bin.b);
        break;
    }
#undef ADD
    return n;
}

static bool inst_defs(const IrInst *i, IrVal *out) {
    if (i && i->id != IR_NOVAL) {
        *out = i->id;
        return true;
    }
    return false;
}

// ---- block-level liveness ------------------------------------------------

static uint32_t inst_succs(const IrInst *term, IrBlock **out, uint32_t cap) {
    uint32_t n = 0;
    if (!term) return 0;
    switch (term->op) {
    case IR_BR:
        if (cap > 0) out[0] = term->u.br.dest;
        return 1;
    case IR_CONDBR:
        if (cap > 0) out[0] = term->u.condbr.t;
        if (cap > 1) out[1] = term->u.condbr.f;
        return 2;
    case IR_SWITCH: {
        if (cap > 0) out[0] = term->u.sw.def;
        n = 1;
        for (uint32_t k = 0; k < term->u.sw.ncases; k++) {
            IrBlock *d = term->u.sw.cases[k].dest;
            bool dup = d == term->u.sw.def;
            for (uint32_t j = 1; j < n && !dup; j++) dup = out[j] == d;
            if (dup) continue;
            if (n < cap) out[n] = d;
            n++;
        }
        return n;
    }
    default:
        return 0;
    }
}

static inline bool bit_get(const uint64_t *w, uint32_t v) {
    return (w[v / 64u] >> (v % 64u)) & 1u;
}
static inline void bit_set(uint64_t *w, uint32_t v) { w[v / 64u] |= (uint64_t)1 << (v % 64u); }
static inline void bit_clr(uint64_t *w, uint32_t v) { w[v / 64u] &= ~((uint64_t)1 << (v % 64u)); }

// Computes live-in/live-out bitsets for every block of `f`.
// `use_b` and `def_b` are scratch arrays of nwords each.
static bool compute_block_liveness(const IrFunc *f, uint64_t *live_in, uint64_t *live_out,
                                   uint64_t *use_b, uint64_t *def_b, uint32_t nwords) {
    uint32_t nb = f->nblocks;
    if (nb == 0) return true;
    size_t bytes = (size_t)nwords * sizeof(uint64_t);
    memset(live_in, 0, (size_t)nb * bytes);
    memset(live_out, 0, (size_t)nb * bytes);
    bool changed = true;
    int guard = 0;
    while (changed && guard++ < 10000) {
        changed = false;
        for (int b = (int)nb - 1; b >= 0; b--) {
            const IrBlock *blk = f->blocks[b];
            memset(use_b, 0, bytes);
            memset(def_b, 0, bytes);
            for (const IrInst *i = blk->first; i; i = i->next) {
                IrVal uses[64];
                uint32_t nu = inst_uses(i, uses, 64);
                for (uint32_t k = 0; k < nu; k++) {
                    uint32_t v = uses[k];
                    if (v >= f->nvalues) continue;
                    if (!bit_get(def_b, v)) bit_set(use_b, v);
                }
                IrVal d;
                if (inst_defs(i, &d) && d < f->nvalues) bit_set(def_b, d);
            }
            uint64_t *lin = live_in + (size_t)b * nwords;
            uint64_t *lout = live_out + (size_t)b * nwords;
            uint64_t new_out[64], new_in[64];
            memset(new_out, 0, bytes);
            IrBlock *succ[64];
            uint32_t ns = inst_succs(blk->last, succ, 64);
            for (uint32_t k = 0; k < ns && k < 64; k++) {
                int idx = succ[k] ? succ[k]->id : -1;
                if (idx < 0 || (uint32_t)idx >= nb) continue;
                const uint64_t *sin = live_in + (size_t)idx * nwords;
                for (uint32_t w = 0; w < nwords; w++) new_out[w] |= sin[w];
            }
            for (uint32_t w = 0; w < nwords; w++) new_in[w] = use_b[w] | (new_out[w] & ~def_b[w]);
            if (memcmp(new_out, lout, bytes) != 0 || memcmp(new_in, lin, bytes) != 0) {
                memcpy(lout, new_out, bytes);
                memcpy(lin, new_in, bytes);
                changed = true;
            }
        }
    }
    return true;
}

// Live values immediately after `call`: walks the block backwards from its
// live-out set. Writes reference-typed live values into `out` (up to cap) and
// returns the total count.
uint32_t x64_gc_live_at(const IrFunc *f, const IrInst *call, IrVal *out, uint32_t cap) {
    if (!f || !call || !call->block) return 0;
    uint32_t nwords = (f->nvalues + 63u) / 64u;
    if (nwords == 0 || nwords > 64) return 0;
    uint32_t nb = f->nblocks;
    size_t bytes = (size_t)nwords * sizeof(uint64_t);
    uint64_t *live_in = (uint64_t *)calloc((size_t)nb * nwords, sizeof(uint64_t));
    uint64_t *live_out = (uint64_t *)calloc((size_t)nb * nwords, sizeof(uint64_t));
    uint64_t *use_b = (uint64_t *)calloc(nwords, sizeof(uint64_t));
    uint64_t *def_b = (uint64_t *)calloc(nwords, sizeof(uint64_t));
    if (!live_in || !live_out || !use_b || !def_b) {
        free(live_in); free(live_out); free(use_b); free(def_b);
        return 0;
    }
    compute_block_liveness(f, live_in, live_out, use_b, def_b, nwords);

    uint64_t live[64];
    int bid = call->block->id;
    if (bid < 0 || (uint32_t)bid >= nb) {
        free(live_in); free(live_out); free(use_b); free(def_b);
        return 0;
    }
    memcpy(live, live_out + (size_t)bid * nwords, bytes);

    // Walk backwards to just after the call.
    const IrInst *p = call->block->last;
    bool found = false;
    while (p) {
        if (p == call) { found = true; break; }
        IrVal uses[64];
        uint32_t nu = inst_uses(p, uses, 64);
        IrVal d;
        if (inst_defs(p, &d) && d < f->nvalues) bit_clr(live, d);
        for (uint32_t k = 0; k < nu; k++) {
            if (uses[k] < f->nvalues) bit_set(live, uses[k]);
        }
        p = p->prev;
    }
    uint32_t total = 0;
    if (found) {
        IrVal d;
        if (inst_defs(call, &d) && d < f->nvalues) bit_clr(live, d);
        for (uint32_t v = 0; v < f->nvalues; v++) {
            if (!bit_get(live, v)) continue;
            IrType t = f->values[v].type;
            if (!x64_gc_value_may_reference(t)) continue;
            if (total < cap) out[total] = v;
            total++;
        }
    }
    free(live_in); free(live_out); free(use_b); free(def_b);
    return total;
}

// ---- x64.c hooks: emit the map section and its records -------------------

// True once this module has emitted its begin label; reset per module so a
// second module in the same process does not inherit the first one's state.
static bool gc_maps_started;

void x64_gc_module_begin(void) { gc_maps_started = false; }

void x64_gc_module_end(X64Ctx *ctx) {
    if (!ctx || !gc_maps_started) return;
    x64_line(ctx, "\t.section tandem_gc_maps,\"a\",@progbits");
    x64_line(ctx, "\t.balign 8");
    if (!ctx->local_gc) x64_line(ctx, "\t.globl tandem_gc_maps_end");
    x64_line(ctx, "tandem_gc_maps_end:");
    x64_line(ctx, "\t.text");
    gc_maps_started = false;
}

bool x64_gc_safepoint(X64Ctx *ctx, const IrInst *i) {
    if (!ctx || !i || !x64_gc_is_safepoint_call(i)) return false;
    IrVal live[256];
    uint32_t nlive = x64_gc_live_at(ctx->fn, i, live, 256);
    uint64_t bits[TANDEM_GCMAP_MAX_WORDS];
    memset(bits, 0, sizeof bits);
    uint32_t used_words = 1;
    bool overflow = nlive > 256;
    for (uint32_t k = 0; k < nlive && k < 256; k++) {
        IrType t = ctx->fn->values[live[k]].type;
        if (!x64_gc_value_may_reference(t)) continue;
        int64_t off = x64_slot(ctx, live[k]);
        if (off >= 0 || (off % 8) != 0) continue;
        uint64_t slot = (uint64_t)(-off) / 8u;
        if (slot == 0) continue;
        uint32_t idx = (uint32_t)(slot - 1u);
        if (idx / 64u >= TANDEM_GCMAP_MAX_WORDS) {
            overflow = true;
            break;
        }
        bits[idx / 64u] |= (uint64_t)1 << (idx % 64u);
        if (idx / 64u + 1u > used_words) used_words = idx / 64u + 1u;
    }
    if (overflow) return false; // leave the frame conservatively scanned

    int lid = x64_new_label(ctx);
    // Label numbers restart per function, so the function name is part of the
    // label: two functions' maps must not collide in the assembly file.
    char pfx[128];
    {
        size_t j = 0;
        const char *nm = ctx->fn->name ? ctx->fn->name : "f";
        for (size_t i = 0; nm[i] && j + 1 < sizeof pfx; i++) {
            char c = nm[i];
            pfx[j++] = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_')
                           ? c
                           : '_';
        }
        pfx[j] = 0;
    }
    x64_line(ctx, ".Lgc_site_%s_%d:", pfx, lid);
    x64_line(ctx, "\t.section tandem_gc_maps,\"a\",@progbits");
    if (!gc_maps_started) {
        x64_line(ctx, "\t.balign 8");
        if (!ctx->local_gc) x64_line(ctx, "\t.globl tandem_gc_maps_begin");
        x64_line(ctx, "tandem_gc_maps_begin:");
        gc_maps_started = true;
    }
    x64_line(ctx, "\t.quad .Lgc_site_%s_%d", pfx, lid);
    for (uint32_t w = 0; w < TANDEM_GCMAP_MAX_WORDS; w++)
        x64_line(ctx, "\t.quad %llu", (unsigned long long)bits[w]);
    x64_line(ctx, "\t.long %u", ctx->frame_bytes);
    x64_line(ctx, "\t.long %u", used_words);
    x64_line(ctx, "\t.long %u", 0u);
    x64_line(ctx, "\t.long %u", (unsigned)TANDEM_GCMAP_VERSION);
    x64_line(ctx, "\t.text");
    return true;
}
