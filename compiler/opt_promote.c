// Local promotion: non-escaping function-local allocas become SSA values.
//
// The core lowering and the x64 lowering put every source local in an
// entry-block alloca. This pass replaces such a slot, when its address is only
// ever loaded and stored, with SSA values plus phi nodes at the iterated
// dominance frontier. Slots whose address escapes (a gep, a call argument, a
// stored pointer, a memcpy, ...), that are accessed with more than one type, or
// that can be read before a store on some path stay memory slots.

#include "opt_promote.h"
#include "opt.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    IrInst *alloca_inst;
    IrVal slot;
    uint32_t bytes;
    IrType type; // IR_T_VOID until the first access
    bool touched;
    bool escape;
    bool bad_type;
    bool unreachable_use;
} Cand;

typedef struct {
    IrFunc *f;
    uint32_t nblocks;
    uint32_t words;
    uint64_t *dom;   // nblocks * words
    int *idom;
    int *child_head; // dominance tree children
    int *sibling;
    uint64_t *df;    // dominance frontier bitsets
    uint32_t **succ;
    uint32_t *nsucc;
    bool *reach;
    bool *bad_pred; // reachable block with an unreachable predecessor
} Cfg;

static bool bit_get(const uint64_t *set, uint32_t i) {
    return (set[i >> 6] >> (i & 63)) & 1u;
}

static void bit_set(uint64_t *set, uint32_t i) {
    set[i >> 6] |= 1ull << (i & 63);
}

static int popcount64(uint64_t x) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_popcountll(x);
#else
    int n = 0;
    while (x) {
        x &= x - 1;
        n++;
    }
    return n;
#endif
}

static int popcount_set(const uint64_t *set, uint32_t words) {
    int n = 0;
    for (uint32_t w = 0; w < words; w++) n += popcount64(set[w]);
    return n;
}

static void cfg_free(Cfg *c) {
    if (!c) return;
    if (c->succ) {
        for (uint32_t i = 0; i < c->nblocks; i++) free(c->succ[i]);
    }
    free(c->succ);
    free(c->nsucc);
    free(c->dom);
    free(c->idom);
    free(c->child_head);
    free(c->sibling);
    free(c->df);
    free(c->reach);
    free(c->bad_pred);
    memset(c, 0, sizeof *c);
}

static bool cfg_build(Cfg *c, IrFunc *f) {
    memset(c, 0, sizeof *c);
    c->f = f;
    c->nblocks = f->nblocks;
    uint32_t n = c->nblocks;
    if (n == 0) return true;
    c->words = (n + 63) / 64;
    c->succ = calloc(n, sizeof(*c->succ));
    c->nsucc = calloc(n, sizeof(*c->nsucc));
    c->dom = calloc((size_t)n * c->words, sizeof(uint64_t));
    c->idom = calloc(n, sizeof(int));
    c->child_head = calloc(n, sizeof(int));
    c->sibling = calloc(n, sizeof(int));
    c->df = calloc((size_t)n * c->words, sizeof(uint64_t));
    c->reach = calloc(n, sizeof(bool));
    c->bad_pred = calloc(n, sizeof(bool));
    if (!c->succ || !c->nsucc || !c->dom || !c->idom || !c->child_head ||
        !c->sibling || !c->df || !c->reach || !c->bad_pred) {
        cfg_free(c);
        return false;
    }
    IrBlock **tmp = malloc((size_t)n * sizeof(*tmp));
    if (!tmp) {
        cfg_free(c);
        return false;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = ir_block_succs(f->blocks[i], tmp, n);
        if (k) {
            c->succ[i] = malloc((size_t)k * sizeof(uint32_t));
            if (!c->succ[i]) {
                free(tmp);
                cfg_free(c);
                return false;
            }
            for (uint32_t j = 0; j < k; j++) {
                int di = tmp[j] ? tmp[j]->id : -1;
                if (di < 0 || (uint32_t)di >= n) {
                    free(tmp);
                    cfg_free(c);
                    return false;
                }
                c->succ[i][j] = (uint32_t)di;
            }
            c->nsucc[i] = k;
        }
    }
    free(tmp);

    // Reachability from the entry block.
    uint32_t *queue = malloc((size_t)n * sizeof(uint32_t));
    if (!queue) {
        cfg_free(c);
        return false;
    }
    uint32_t qh = 0, qt = 0;
    c->reach[0] = true;
    queue[qt++] = 0;
    while (qh < qt) {
        uint32_t b = queue[qh++];
        for (uint32_t k = 0; k < c->nsucc[b]; k++) {
            uint32_t s = c->succ[b][k];
            if (!c->reach[s]) {
                c->reach[s] = true;
                queue[qt++] = s;
            }
        }
    }
    free(queue);

    // Dominator sets.
    uint64_t *all = malloc((size_t)c->words * sizeof(uint64_t));
    uint64_t *tmpdom = malloc((size_t)c->words * sizeof(uint64_t));
    if (!all || !tmpdom) {
        free(all);
        free(tmpdom);
        cfg_free(c);
        return false;
    }
    for (uint32_t w = 0; w < c->words; w++) all[w] = ~0ull;
    if (n % 64) all[c->words - 1] &= (1ull << (n % 64)) - 1;
    for (uint32_t i = 0; i < n; i++) {
        memset(c->idom + i, 0, sizeof(int));
        c->idom[i] = -1;
        c->child_head[i] = -1;
        c->sibling[i] = -1;
        uint64_t *d = c->dom + (size_t)i * c->words;
        if (!c->reach[i]) continue;
        if (i == 0) {
            memset(d, 0, (size_t)c->words * sizeof(uint64_t));
            bit_set(d, 0);
        } else {
            memcpy(d, all, (size_t)c->words * sizeof(uint64_t));
        }
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t b = 1; b < n; b++) {
            if (!c->reach[b]) continue;
            bool first = true;
            for (uint32_t w = 0; w < c->words; w++) tmpdom[w] = ~0ull;
            // Intersect over reachable predecessors.
            for (uint32_t p = 0; p < n; p++) {
                if (!c->reach[p]) continue;
                bool is_pred = false;
                for (uint32_t k = 0; k < c->nsucc[p]; k++)
                    if (c->succ[p][k] == b) {
                        is_pred = true;
                        break;
                    }
                if (!is_pred) continue;
                const uint64_t *pd = c->dom + (size_t)p * c->words;
                for (uint32_t w = 0; w < c->words; w++) tmpdom[w] &= pd[w];
                first = false;
            }
            if (first) continue;
            bit_set(tmpdom, b);
            uint64_t *d = c->dom + (size_t)b * c->words;
            if (memcmp(d, tmpdom, (size_t)c->words * sizeof(uint64_t)) != 0) {
                memcpy(d, tmpdom, (size_t)c->words * sizeof(uint64_t));
                changed = true;
            }
        }
    }
    free(all);
    free(tmpdom);

    // Immediate dominators: the strict dominator whose dom set is largest.
    for (uint32_t b = 1; b < n; b++) {
        if (!c->reach[b]) continue;
        const uint64_t *db = c->dom + (size_t)b * c->words;
        int best = -1, best_count = -1;
        for (uint32_t d = 0; d < n; d++) {
            if (d == b || !c->reach[d]) continue;
            if (!bit_get(db, d)) continue;
            int cnt = popcount_set(c->dom + (size_t)d * c->words, c->words);
            if (cnt > best_count) {
                best_count = cnt;
                best = (int)d;
            }
        }
        c->idom[b] = best;
        if (best >= 0) {
            c->sibling[b] = c->child_head[best];
            c->child_head[best] = (int)b;
        }
    }

    // A reachable block with an unreachable predecessor cannot carry a phi for
    // a promoted slot without an arm for that predecessor.
    for (uint32_t b = 0; b < n; b++) {
        if (!c->reach[b]) continue;
        for (uint32_t p = 0; p < n; p++) {
            if (c->reach[p]) continue;
            for (uint32_t k = 0; k < c->nsucc[p]; k++)
                if (c->succ[p][k] == b) {
                    c->bad_pred[b] = true;
                    break;
                }
        }
    }

    // Dominance frontiers.
    for (uint32_t b = 0; b < n; b++) {
        if (!c->reach[b]) continue;
        uint32_t npred = 0;
        for (uint32_t p = 0; p < n; p++) {
            if (!c->reach[p]) continue;
            for (uint32_t k = 0; k < c->nsucc[p]; k++)
                if (c->succ[p][k] == b) {
                    npred++;
                    break;
                }
        }
        if (npred < 2) continue;
        int stop = c->idom[b];
        for (uint32_t p = 0; p < n; p++) {
            if (!c->reach[p]) continue;
            bool is_pred = false;
            for (uint32_t k = 0; k < c->nsucc[p]; k++)
                if (c->succ[p][k] == b) {
                    is_pred = true;
                    break;
                }
            if (!is_pred) continue;
            int runner = (int)p;
            while (runner != stop && runner >= 0) {
                bit_set(c->df + (size_t)runner * c->words, b);
                runner = c->idom[runner];
            }
        }
    }
    return true;
}

// Operands of an instruction into a scratch buffer; returns the count and sets
// *out to either `tmp` or a freshly allocated array the caller must free.
static uint32_t inst_operands_alloc(const IrInst *i, IrVal *tmp, uint32_t captmp,
                                    IrVal **out, bool *heap) {
    uint32_t n = ir_inst_operands(i, NULL, 0);
    if (n <= captmp) {
        if (n) ir_inst_operands(i, tmp, captmp);
        *out = tmp;
        *heap = false;
        return n;
    }
    IrVal *p = malloc((size_t)n * sizeof(IrVal));
    if (!p) {
        *out = tmp;
        *heap = false;
        return 0;
    }
    ir_inst_operands(i, p, n);
    *out = p;
    *heap = true;
    return n;
}

static void cand_access(Cand *c, IrType t) {
    if (t == IR_T_VOID) {
        c->bad_type = true;
        return;
    }
    if ((uint32_t)ir_type_bytes(t) > c->bytes) c->bad_type = true;
    if (c->type == IR_T_VOID)
        c->type = t;
    else if (c->type != t)
        c->bad_type = true;
    c->touched = true;
}

// True when the candidate may be read before any store on some path.
static bool candidate_initialised(const Cfg *cfg, Cand *cand) {
    uint32_t n = cfg->nblocks;
    if (n == 0) return true;
    char *has_store = calloc(n, 1);
    char *unsafe = calloc(n, 1);
    char *in = calloc(n, 1);
    char *out = calloc(n, 1);
    if (!has_store || !unsafe || !in || !out) {
        free(has_store);
        free(unsafe);
        free(in);
        free(out);
        return false;
    }
    for (uint32_t b = 0; b < n; b++) {
        if (!cfg->reach[b]) continue;
        bool seen = false;
        for (IrInst *i = cfg->f->blocks[b]->first; i; i = i->next) {
            if (i->op == IR_STORE && i->u.store.ptr == cand->slot) {
                seen = true;
                has_store[b] = 1;
            } else if (i->op == IR_LOAD && i->u.load.ptr == cand->slot) {
                if (!seen) unsafe[b] = 1;
            }
        }
    }
    // Must-initialised forward dataflow, entry starts uninitialised.
    for (uint32_t b = 0; b < n; b++) {
        if (!cfg->reach[b]) continue;
        in[b] = (b == 0) ? 0 : 1;
        out[b] = in[b] || has_store[b];
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t b = 1; b < n; b++) {
            if (!cfg->reach[b]) continue;
            char v = 1;
            bool any = false;
            for (uint32_t p = 0; p < n; p++) {
                if (!cfg->reach[p]) continue;
                bool is_pred = false;
                for (uint32_t k = 0; k < cfg->nsucc[p]; k++)
                    if (cfg->succ[p][k] == b) {
                        is_pred = true;
                        break;
                    }
                if (!is_pred) continue;
                any = true;
                if (!out[p]) v = 0;
            }
            if (!any) v = 0;
            if (v != in[b]) {
                in[b] = v;
                out[b] = in[b] || has_store[b];
                changed = true;
            }
        }
    }
    bool ok = true;
    for (uint32_t b = 0; b < n; b++) {
        if (!cfg->reach[b]) continue;
        if (unsafe[b] && !in[b]) {
            ok = false;
            break;
        }
    }
    free(has_store);
    free(unsafe);
    free(in);
    free(out);
    return ok;
}

// Live-in blocks for a slot: a load is reachable from the block entry before
// any store on some path.
static char *candidate_live_in(const Cfg *cfg, Cand *cand) {
    uint32_t n = cfg->nblocks;
    char *live_in = calloc(n, 1);
    char *live_out = calloc(n, 1);
    char *use = calloc(n, 1);
    char *kill = calloc(n, 1);
    if (!live_in || !live_out || !use || !kill) {
        free(live_in);
        free(live_out);
        free(use);
        free(kill);
        return NULL;
    }
    for (uint32_t b = 0; b < n; b++) {
        if (!cfg->reach[b]) continue;
        bool seen_store = false;
        for (IrInst *i = cfg->f->blocks[b]->first; i; i = i->next) {
            if (i->op == IR_STORE && i->u.store.ptr == cand->slot) {
                seen_store = true;
                kill[b] = 1;
            } else if (i->op == IR_LOAD && i->u.load.ptr == cand->slot) {
                if (!seen_store) use[b] = 1;
            }
        }
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t b = n; b-- > 0;) {
            if (!cfg->reach[b]) continue;
            char lo = 0;
            for (uint32_t k = 0; k < cfg->nsucc[b]; k++)
                if (live_in[cfg->succ[b][k]]) lo = 1;
            char li = use[b] || (!kill[b] && lo);
            if (lo != live_out[b] || li != live_in[b]) {
                live_out[b] = lo;
                live_in[b] = li;
                changed = true;
            }
        }
    }
    free(live_out);
    free(use);
    free(kill);
    return live_in;
}

typedef struct {
    IrVal from;
    IrVal to;
} Repl;

typedef struct {
    IrFunc *f;
    Cand *cand;
    IrVal slot;
    IrInst **phi_of;
    const Cfg *cfg;
    Repl *repls;
    uint32_t nrepls, caprepls;
    IrInst **loads;
    uint32_t nloads, caploads;
    IrInst **stores;
    uint32_t nstores, capstores;
    bool failed;
} Rename;

static void rename_add_repl(Rename *r, IrVal from, IrVal to) {
    if (r->nrepls == r->caprepls) {
        uint32_t nc = r->caprepls ? r->caprepls * 2 : 8;
        Repl *nr = realloc(r->repls, (size_t)nc * sizeof(Repl));
        if (!nr) {
            r->failed = true;
            return;
        }
        r->repls = nr;
        r->caprepls = nc;
    }
    r->repls[r->nrepls++] = (Repl){from, to};
}

static void rename_add_load(Rename *r, IrInst *i) {
    if (r->nloads == r->caploads) {
        uint32_t nc = r->caploads ? r->caploads * 2 : 8;
        IrInst **nl = realloc(r->loads, (size_t)nc * sizeof(IrInst *));
        if (!nl) {
            r->failed = true;
            return;
        }
        r->loads = nl;
        r->caploads = nc;
    }
    r->loads[r->nloads++] = i;
}

static void rename_add_store(Rename *r, IrInst *i) {
    if (r->nstores == r->capstores) {
        uint32_t nc = r->capstores ? r->capstores * 2 : 8;
        IrInst **ns = realloc(r->stores, (size_t)nc * sizeof(IrInst *));
        if (!ns) {
            r->failed = true;
            return;
        }
        r->stores = ns;
        r->capstores = nc;
    }
    r->stores[r->nstores++] = i;
}

static void rename_block(Rename *r, uint32_t bi, IrVal cur) {
    if (r->failed) return;
    IrBlock *b = r->f->blocks[bi];
    if (r->phi_of[bi]) cur = r->phi_of[bi]->id;
    for (IrInst *i = b->first; i; i = i->next) {
        if (i->op == IR_LOAD && i->u.load.ptr == r->slot) {
            if (cur == IR_NOVAL) {
                r->failed = true;
                return;
            }
            rename_add_repl(r, i->id, cur);
            rename_add_load(r, i);
        } else if (i->op == IR_STORE && i->u.store.ptr == r->slot) {
            cur = i->u.store.val;
            rename_add_store(r, i);
        }
    }
    for (uint32_t k = 0; k < r->cfg->nsucc[bi]; k++) {
        uint32_t s = r->cfg->succ[bi][k];
        if (r->phi_of[s]) {
            if (cur == IR_NOVAL || cur == r->phi_of[s]->id) {
                r->failed = true;
                return;
            }
            ir_phi_add(r->phi_of[s], cur, b);
        }
    }
    for (int ch = r->cfg->child_head[bi]; ch >= 0; ch = r->cfg->sibling[ch])
        rename_block(r, (uint32_t)ch, cur);
}

static IrVal resolve_repl(const Repl *repls, uint32_t n, IrVal v) {
    // Follow chains of load replacements (a store may have stored a value read
    // from the same slot). Guard against a cycle.
    for (uint32_t guard = 0; guard < n + 1; guard++) {
        IrVal next = v;
        bool found = false;
        for (uint32_t i = 0; i < n; i++) {
            if (repls[i].from == next) {
                next = repls[i].to;
                found = true;
                break;
            }
        }
        if (!found) return next;
        v = next;
    }
    return v;
}

static bool promote_one(IrFunc *f, const Cfg *cfg, Cand *cand, bool preserve_gc_roots) {
    if (cand->escape || cand->bad_type || cand->unreachable_use) return false;

    if (!cand->touched) {
        ir_inst_remove(cand->alloca_inst);
        return true;
    }

    // The collector's precise stack maps know an SSA value's frame slot, not
    // the bytes of an alloca region. A slot that may hold a tagged reference
    // stays in memory so the alloca remains a root the map covers.
    if (preserve_gc_roots && (cand->type == IR_T_I64 || cand->type == IR_T_PTR))
        return false;

    if (!candidate_initialised(cfg, cand)) return false;

    char *live_in = candidate_live_in(cfg, cand);
    if (!live_in) return false;

    uint32_t n = cfg->nblocks;
    IrInst **phi_of = calloc(n, sizeof(IrInst *));
    if (!phi_of) {
        free(live_in);
        return false;
    }

    // Which blocks can receive a phi in the iterated dominance frontier.
    bool *in_work = calloc(n, 1);
    bool ok = in_work != NULL;
    if (ok) {
        // Worklist of blocks that define the slot (stores, then phi blocks).
        uint32_t *work = malloc((size_t)(n + 1) * sizeof(uint32_t));
        if (!work) ok = false;
        uint32_t nwork = 0, capwork = n;
        for (uint32_t b = 0; ok && b < n; b++) {
            if (!cfg->reach[b]) continue;
            for (IrInst *i = f->blocks[b]->first; i; i = i->next)
                if (i->op == IR_STORE && i->u.store.ptr == cand->slot) {
                    if (!in_work[b]) {
                        in_work[b] = 1;
                        if (nwork < capwork) work[nwork++] = b;
                    }
                    break;
                }
        }
        // First check every phi block we would need has no unreachable pred.
        for (uint32_t wi = 0; ok && wi < nwork; wi++) {
            uint32_t x = work[wi];
            const uint64_t *dfx = cfg->df + (size_t)x * cfg->words;
            for (uint32_t y = 0; y < n; y++) {
                if (!bit_get(dfx, y)) continue;
                if (!cfg->reach[y]) continue;
                if (!live_in[y]) continue;
                if (cfg->bad_pred[y]) {
                    ok = false;
                    break;
                }
            }
        }
        // Place phis.
        IrBuilder b;
        ir_builder_init(&b, f->mod, f);
        for (uint32_t wi = 0; ok && wi < nwork; wi++) {
            uint32_t x = work[wi];
            const uint64_t *dfx = cfg->df + (size_t)x * cfg->words;
            for (uint32_t y = 0; y < n; y++) {
                if (!bit_get(dfx, y)) continue;
                if (!cfg->reach[y] || !live_in[y]) continue;
                if (phi_of[y]) continue;
                ir_builder_at(&b, f->blocks[y]);
                IrInst *phi = ir_phi(&b, cand->type);
                if (!phi) {
                    ok = false;
                    break;
                }
                phi_of[y] = phi;
                if (!in_work[y]) {
                    in_work[y] = 1;
                    if (nwork >= capwork) {
                        uint32_t nc = capwork ? capwork * 2 : 8;
                        uint32_t *nw = realloc(work, (size_t)nc * sizeof(uint32_t));
                        if (!nw) {
                            ok = false;
                            break;
                        }
                        work = nw;
                        capwork = nc;
                    }
                    work[nwork++] = y;
                }
            }
        }
        free(work);
    }
    free(in_work);
    if (!ok) {
        // No instruction other than phis was inserted if bad_pred refused the
        // candidate before the placement loop; if a phi landed here the pass
        // bails out of this function instead (handled by caller).
        for (uint32_t y = 0; y < n; y++)
            if (phi_of[y]) ir_inst_remove(phi_of[y]);
        free(phi_of);
        free(live_in);
        return false;
    }

    Rename r;
    memset(&r, 0, sizeof r);
    r.f = f;
    r.cand = cand;
    r.slot = cand->slot;
    r.phi_of = phi_of;
    r.cfg = cfg;
    rename_block(&r, 0, IR_NOVAL);
    if (r.failed) {
        free(r.repls);
        free(r.loads);
        free(r.stores);
        for (uint32_t y = 0; y < n; y++)
            if (phi_of[y]) ir_inst_remove(phi_of[y]);
        free(phi_of);
        free(live_in);
        return false;
    }

    // Replace every use of each load result with its reaching value, then
    // remove the loads, the stores and the slot itself.
    for (uint32_t i = 0; i < r.nrepls; i++) {
        IrVal from = r.repls[i].from;
        IrVal to = resolve_repl(r.repls, r.nrepls, r.repls[i].to);
        if (from == to) continue;
        for (uint32_t bi = 0; bi < n; bi++)
            for (IrInst *in = f->blocks[bi]->first; in; in = in->next)
                ir_inst_replace_operand(in, from, to);
    }
    for (uint32_t i = 0; i < r.nloads; i++) ir_inst_remove(r.loads[i]);
    for (uint32_t i = 0; i < r.nstores; i++) ir_inst_remove(r.stores[i]);
    ir_inst_remove(cand->alloca_inst);

    free(r.repls);
    free(r.loads);
    free(r.stores);
    free(phi_of);
    free(live_in);
    return true;
}

static int promote_func(IrFunc *f, bool preserve_gc_roots) {
    if (!f || f->is_decl || f->nblocks == 0) return 0;
    IrBlock *entry = f->blocks[0];
    uint32_t orig_nvals = f->nvalues;

    // Collect entry-block allocas.
    Cand *cands = NULL;
    uint32_t ncands = 0, capcands = 0;
    for (IrInst *i = entry->first; i; i = i->next) {
        if (i->op != IR_ALLOCA) continue;
        if (ncands == capcands) {
            uint32_t nc = capcands ? capcands * 2 : 8;
            Cand *nn = realloc(cands, (size_t)nc * sizeof(Cand));
            if (!nn) {
                free(cands);
                return 0;
            }
            cands = nn;
            capcands = nc;
        }
        Cand *c = &cands[ncands++];
        memset(c, 0, sizeof *c);
        c->alloca_inst = i;
        c->slot = i->id;
        c->bytes = i->u.alloca.bytes;
        c->type = IR_T_VOID;
    }
    if (ncands == 0) {
        free(cands);
        return 0;
    }

    Cfg cfg;
    if (!cfg_build(&cfg, f)) {
        free(cands);
        return 0;
    }

    int *slot_cand = malloc((orig_nvals ? orig_nvals : 1) * sizeof(int));
    if (!slot_cand) {
        cfg_free(&cfg);
        free(cands);
        return 0;
    }
    for (uint32_t i = 0; i < (orig_nvals ? orig_nvals : 1); i++) slot_cand[i] = -1;
    for (uint32_t k = 0; k < ncands; k++) slot_cand[cands[k].slot] = (int)k;

    // Classify every use of each candidate slot.
    IrVal tmpops[16];
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        IrBlock *blk = f->blocks[bi];
        bool reachable = cfg.reach[bi];
        for (IrInst *i = blk->first; i; i = i->next) {
            IrVal *ops = NULL;
            bool heap = false;
            uint32_t nops = inst_operands_alloc(i, tmpops, 16, &ops, &heap);
            if (i->op == IR_LOAD) {
                IrVal ptr = i->u.load.ptr;
                if (ptr < orig_nvals && slot_cand[ptr] >= 0) {
                    Cand *c = &cands[slot_cand[ptr]];
                    cand_access(c, i->type);
                    if (!reachable) c->unreachable_use = true;
                }
            } else if (i->op == IR_STORE) {
                if (i->u.store.val < orig_nvals && slot_cand[i->u.store.val] >= 0) {
                    cands[slot_cand[i->u.store.val]].escape = true;
                    if (!reachable)
                        cands[slot_cand[i->u.store.val]].unreachable_use = true;
                }
                IrVal ptr = i->u.store.ptr;
                if (ptr < orig_nvals && slot_cand[ptr] >= 0) {
                    Cand *c = &cands[slot_cand[ptr]];
                    IrType vt = i->u.store.val < orig_nvals
                                     ? ir_val_type(f, i->u.store.val)
                                     : IR_T_VOID;
                    cand_access(c, vt);
                    if (!reachable) c->unreachable_use = true;
                }
            } else {
                for (uint32_t k = 0; k < nops; k++) {
                    IrVal v = ops[k];
                    if (v >= orig_nvals) continue;
                    int ci = slot_cand[v];
                    if (ci < 0) continue;
                    cands[ci].escape = true;
                    if (!reachable) cands[ci].unreachable_use = true;
                }
            }
            if (heap) free(ops);
        }
    }
    free(slot_cand);

    int promoted = 0;
    for (uint32_t k = 0; k < ncands; k++) {
        if (promote_one(f, &cfg, &cands[k], preserve_gc_roots)) promoted++;
        if (!f->values) break;
    }

    cfg_free(&cfg);
    free(cands);
    return promoted;
}

static int promote_module(IrModule *m, bool preserve_gc_roots) {
    if (!m) return 0;
    int total = 0;
    for (IrFunc *f = m->funcs; f; f = f->next)
        total += promote_func(f, preserve_gc_roots);
    return total;
}

int ir_promote_allocas(IrModule *m) { return promote_module(m, true); }

int ir_promote_allocas_no_gc(IrModule *m) { return promote_module(m, false); }

// Pipeline hook (compiler/opt.h): the pass reports how many local slots it
// promoted, which is the count the driver's pass record carries. The core
// tier has no collector, so reference-typed slots are promoted there too.
OptPassResult opt_promote(IrModule *m) {
    OptPassResult r = {false, 0};
    int promoted = (m && m->core_tier) ? ir_promote_allocas_no_gc(m)
                                       : ir_promote_allocas(m);
    r.changed = promoted > 0;
    r.edits = promoted > 0 ? (uint32_t)promoted : 0;
    return r;
}
