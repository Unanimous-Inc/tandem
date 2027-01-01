#include "opt_bounds.h"
#include "opt.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define BOUNDS_CHARCODE_INBOUNDS "tandem_str_charcode_inbounds"
#define BOUNDS_ARR_GET_INBOUNDS "tandem_index_get_inbounds"
#define BOUNDS_ARR_SET_INBOUNDS "tandem_index_set_inbounds"

typedef struct {
    IrModule *m;
    IrFunc *f;
    int nb;
    int nw;
    uint64_t *dom; // nb rows of nw words
    int *reach;
    int boxed;
} Ctx;

typedef struct {
    int kind; // 0 unknown, 1 value, 2 slot
    IrVal id;
} ValKey;

typedef struct {
    IrBlock *branch;
    IrBlock *succ;
    int kind; // 0 upper idx < len(container), 1 lower idx >= k, 2 lower idx > k
    ValKey idx;
    ValKey container;
    double bound;
} Fact;

typedef struct {
    Fact *items;
    int len, cap;
} FactVec;

typedef struct {
    IrInst *inst;
    IrBlock *block;
} StoreRef;

typedef struct {
    StoreRef *items;
    int len, cap;
} StoreVec;

typedef struct {
    IrInst *call;
    int kind; // 0 charCodeAt, 1 index_get, 2 index_set
    IrVal container;
    IrVal index;
} Candidate;

static unsigned bit_get(const uint64_t *row, int i) {
    return (unsigned)((row[i >> 6] >> (i & 63)) & 1u);
}
static void bit_set(uint64_t *row, int i) { row[i >> 6] |= (uint64_t)1 << (i & 63); }

static ValKey key_unknown(void) { return (ValKey){0, 0}; }
static ValKey key_val(IrVal v) { return (ValKey){1, v}; }
static ValKey key_slot(IrVal v) { return (ValKey){2, v}; }
static int key_equal(ValKey a, ValKey b) { return a.kind == b.kind && a.id == b.id; }

static int block_idx(Ctx *c, IrBlock *b) {
    if (!b) return -1;
    if (b->id >= 0 && b->id < c->nb && c->f->blocks[b->id] == b) return b->id;
    for (int i = 0; i < c->nb; i++)
        if (c->f->blocks[i] == b) return i;
    return -1;
}

static void compute_doms(Ctx *c) {
    c->nw = (c->nb + 63) / 64;
    c->dom = calloc((size_t)c->nb * (size_t)c->nw, sizeof(uint64_t));
    c->reach = calloc((size_t)c->nb, sizeof(int));
    int *stack = malloc((size_t)c->nb * sizeof(int));
    int sp = 0;
    if (!c->nb) return;
    if (c->nb > 0) {
        stack[sp++] = 0;
        c->reach[0] = 1;
    }
    while (sp) {
        int bi = stack[--sp];
        uint32_t nsucc = ir_block_succs(c->f->blocks[bi], NULL, 0);
        IrBlock **succ = nsucc ? (IrBlock **)malloc((size_t)nsucc * sizeof *succ) : NULL;
        if (nsucc) ir_block_succs(c->f->blocks[bi], succ, nsucc);
        for (uint32_t k = 0; k < nsucc; k++) {
            int si = block_idx(c, succ[k]);
            if (si >= 0 && !c->reach[si]) {
                c->reach[si] = 1;
                stack[sp++] = si;
            }
        }
        free(succ);
    }
    free(stack);
    uint64_t *all = calloc((size_t)c->nw, sizeof(uint64_t));
    for (int i = 0; i < c->nb; i++)
        if (c->reach[i]) bit_set(all, i);
    for (int b = 0; b < c->nb; b++) {
        if (!c->reach[b]) continue;
        uint64_t *row = c->dom + (size_t)b * c->nw;
        if (b == 0) {
            memset(row, 0, (size_t)c->nw * sizeof(uint64_t));
            bit_set(row, 0);
        } else {
            memcpy(row, all, (size_t)c->nw * sizeof(uint64_t));
        }
    }
    int changed = 1;
    while (changed) {
        changed = 0;
        for (int b = 1; b < c->nb; b++) {
            if (!c->reach[b]) continue;
            uint32_t np = ir_block_preds(c->f, c->f->blocks[b], NULL, 0);
            IrBlock **preds = np ? (IrBlock **)malloc((size_t)np * sizeof *preds) : NULL;
            if (np) ir_block_preds(c->f, c->f->blocks[b], preds, np);
            uint64_t *tmp = malloc((size_t)c->nw * sizeof(uint64_t));
            for (int k = 0; k < c->nw; k++) tmp[k] = ~(uint64_t)0;
            int any = 0;
            for (uint32_t k = 0; k < np; k++) {
                int pi = block_idx(c, preds[k]);
                if (pi < 0 || !c->reach[pi]) continue;
                any = 1;
                const uint64_t *prow = c->dom + (size_t)pi * c->nw;
                for (int j = 0; j < c->nw; j++) tmp[j] &= prow[j];
            }
            free(preds);
            uint64_t *row = c->dom + (size_t)b * c->nw;
            if (!any) {
                memset(tmp, 0, (size_t)c->nw * sizeof(uint64_t));
                bit_set(tmp, b);
            } else {
                bit_set(tmp, b);
            }
            if (memcmp(row, tmp, (size_t)c->nw * sizeof(uint64_t)) != 0) {
                memcpy(row, tmp, (size_t)c->nw * sizeof(uint64_t));
                changed = 1;
            }
            free(tmp);
        }
    }
    free(all);
}

static int dominates(Ctx *c, IrBlock *a, IrBlock *b) {
    int ai = block_idx(c, a), bi = block_idx(c, b);
    if (ai < 0 || bi < 0) return 0;
    if (!c->reach[ai] || !c->reach[bi]) return 0;
    return (int)bit_get(c->dom + (size_t)bi * c->nw, ai);
}

static ValKey canon_key(Ctx *c, IrVal v) {
    if (v == IR_NOVAL) return key_unknown();
    const IrInst *d = ir_val_def(c->f, v);
    if (d && d->op == IR_LOAD) {
        IrVal p = d->u.load.ptr;
        const IrInst *pd = ir_val_def(c->f, p);
        if (pd && (pd->op == IR_ALLOCA || pd->op == IR_GLOBAL)) return key_slot(p);
    }
    return key_val(v);
}

static int inst_const_num(Ctx *c, const IrInst *d, double *out) {
    if (!d || d->op != IR_CONST) return 0;
    if (d->type != IR_T_I64 && d->type != IR_T_I32) return 0;
    uint64_t bits = (uint64_t)d->u.c.i;
    uint64_t tag = bits >> 48;
    if (tag == 0x7FFDu) {
        int64_t x = (int64_t)(bits << 16) >> 16;
        *out = (double)x;
        return 1;
    }
    if (tag >= 0x7FF9u && tag <= 0x7FFCu) return 0;
    if (c->boxed) {
        double dbl;
        memcpy(&dbl, &bits, 8);
        if (isnan(dbl) || isinf(dbl)) return 0;
        *out = dbl;
        return 1;
    }
    *out = (double)(int64_t)d->u.c.i;
    return 1;
}

static int val_const_num(Ctx *c, IrVal v, double *out) {
    return inst_const_num(c, ir_val_def(c->f, v), out);
}

static int cstr_is_length(Ctx *c, IrVal ptr) {
    const IrInst *d = ir_val_def(c->f, ptr);
    if (!d || d->op != IR_GLOBAL) return 0;
    IrGlobal *g = ir_module_find_global(c->m, d->u.global.name);
    if (!g || !g->init || g->init_len < 6) return 0;
    return memcmp(g->init, "length", 6) == 0;
}

static int length_call(Ctx *c, IrVal v, ValKey *container) {
    const IrInst *d = ir_val_def(c->f, v);
    if (!d || d->op != IR_CALL || !d->u.call.callee) return 0;
    if (strcmp(d->u.call.callee, "tandem_member_get") != 0) return 0;
    if (d->u.call.nargs != 4) return 0;
    if (!cstr_is_length(c, d->u.call.args[1])) return 0;
    *container = canon_key(c, d->u.call.args[0]);
    return container->kind != 0;
}

static int load_of_slot(Ctx *c, IrVal v, IrVal *slot) {
    const IrInst *d = ir_val_def(c->f, v);
    if (!d || d->op != IR_LOAD) return 0;
    IrVal p = d->u.load.ptr;
    const IrInst *pd = ir_val_def(c->f, p);
    if (!pd || (pd->op != IR_ALLOCA && pd->op != IR_GLOBAL)) return 0;
    *slot = p;
    return 1;
}

static int is_add_of_slot_const(Ctx *c, IrVal v, IrVal slot) {
    const IrInst *d = ir_val_def(c->f, v);
    if (!d) return 0;
    if (d->op == IR_ADD) {
        IrVal a = d->u.bin.a, b = d->u.bin.b;
        IrVal s;
        double k;
        if (load_of_slot(c, a, &s) && s == slot && val_const_num(c, b, &k) && k >= 0) return 1;
        if (load_of_slot(c, b, &s) && s == slot && val_const_num(c, a, &k) && k >= 0) return 1;
        return 0;
    }
    if (d->op == IR_CALL && d->u.call.callee &&
        strcmp(d->u.call.callee, "tandem_add") == 0 && d->u.call.nargs >= 2) {
        IrVal a = d->u.call.args[0], b = d->u.call.args[1];
        IrVal s;
        double k;
        if (load_of_slot(c, a, &s) && s == slot && val_const_num(c, b, &k) && k >= 0) return 1;
        if (load_of_slot(c, b, &s) && s == slot && val_const_num(c, a, &k) && k >= 0) return 1;
    }
    return 0;
}

static void stores_push(StoreVec *v, IrInst *in, IrBlock *b) {
    if (v->len == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 8;
        v->items = realloc(v->items, (size_t)v->cap * sizeof(StoreRef));
    }
    v->items[v->len++] = (StoreRef){in, b};
}

static void facts_push(FactVec *v, Fact f) {
    if (v->len == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 16;
        v->items = realloc(v->items, (size_t)v->cap * sizeof(Fact));
    }
    v->items[v->len++] = f;
}

// The alloca address must stay local: loads and stores only.
static int slot_escapes(Ctx *c, IrVal slot) {
    for (int bi = 0; bi < c->nb; bi++) {
        IrBlock *b = c->f->blocks[bi];
        for (IrInst *i = b->first; i; i = i->next) {
            IrVal ops[8];
            uint32_t n = ir_inst_operands(i, ops, 8);
            for (uint32_t k = 0; k < n && k < 8; k++) {
                if (ops[k] != slot) continue;
                if (i->op == IR_LOAD && k == 0) continue;
                if (i->op == IR_STORE && k == 0) continue;
                return 1;
            }
        }
    }
    return 0;
}

static int before_in_block(IrBlock *b, IrInst *a, IrInst *c2) {
    for (IrInst *i = b->first; i; i = i->next) {
        if (i == a) return 1;
        if (i == c2) return 0;
    }
    return 0;
}

static int def_before_use(Ctx *c, IrBlock *db, IrInst *di, IrBlock *ub, IrInst *ui) {
    if (!db || !ub) return 0;
    if (db == ub) return before_in_block(db, di, ui);
    return dominates(c, db, ub);
}

static int slot_nonneg(Ctx *c, IrVal slot, IrBlock *A, IrInst *at) {
    if (slot_escapes(c, slot)) return 0;
    StoreVec sv = {0};
    for (int bi = 0; bi < c->nb; bi++) {
        IrBlock *b = c->f->blocks[bi];
        for (IrInst *i = b->first; i; i = i->next) {
            if (i->op == IR_STORE && i->u.store.ptr == slot)
                stores_push(&sv, i, b);
        }
    }
    if (sv.len == 0) {
        free(sv.items);
        return 0;
    }
    int has_init = 0;
    int ok = 1;
    for (int k = 0; k < sv.len; k++) {
        IrInst *st = sv.items[k].inst;
        IrBlock *sb = sv.items[k].block;
        double d;
        if (val_const_num(c, st->u.store.val, &d)) {
            if (d < 0) { ok = 0; break; }
            if (def_before_use(c, sb, st, A, at)) has_init = 1;
            continue;
        }
        if (!is_add_of_slot_const(c, st->u.store.val, slot)) { ok = 0; break; }
    }
    free(sv.items);
    return ok && has_init;
}

static int region_ok(Ctx *c, IrBlock *S, IrBlock *A, IrInst *access, IrBlock *D,
                     ValKey idxKey, ValKey contKey, int strchar);

static int is_add_of_val_const(Ctx *c, IrVal v, IrVal base) {
    const IrInst *d = ir_val_def(c->f, v);
    if (!d) return 0;
    if (d->op == IR_ADD) {
        IrVal a = d->u.bin.a, bb = d->u.bin.b;
        double k;
        if ((a == base && val_const_num(c, bb, &k) && k >= 0) ||
            (bb == base && val_const_num(c, a, &k) && k >= 0))
            return 1;
        return 0;
    }
    if (d->op == IR_CALL && d->u.call.callee &&
        strcmp(d->u.call.callee, "tandem_add") == 0 && d->u.call.nargs >= 2) {
        IrVal a = d->u.call.args[0], bb = d->u.call.args[1];
        double k;
        if ((a == base && val_const_num(c, bb, &k) && k >= 0) ||
            (bb == base && val_const_num(c, a, &k) && k >= 0))
            return 1;
    }
    return 0;
}

static int phi_nonneg(Ctx *c, IrVal v) {
    const IrInst *d = ir_val_def(c->f, v);
    if (!d || d->op != IR_PHI) return 0;
    int has_init = 0;
    for (uint32_t k = 0; k < d->u.phi.narms; k++) {
        IrVal arm = d->u.phi.arms[k].val;
        double cst;
        if (val_const_num(c, arm, &cst)) {
            if (cst < 0) return 0;
            has_init = 1;
            continue;
        }
        if (!is_add_of_val_const(c, arm, v)) return 0;
    }
    return has_init;
}

static int val_nonneg(Ctx *c, IrVal v, IrBlock *A, IrInst *at, const FactVec *facts) {
    double d;
    if (val_const_num(c, v, &d)) return d >= 0;
    ValKey k = canon_key(c, v);
    if (k.kind == 2 && slot_nonneg(c, k.id, A, at)) return 1;
    if (k.kind == 1 && phi_nonneg(c, k.id)) return 1;
    for (int i = 0; i < facts->len; i++) {
        const Fact *f = &facts->items[i];
        if (f->kind != 1 && f->kind != 2) continue;
        if (!dominates(c, f->succ, A)) continue;
        if (!key_equal(f->idx, k)) continue;
        if (k.kind == 2) {
            ValKey none = key_unknown();
            if (!region_ok(c, f->succ, A, at, f->branch, k, none, 1)) continue;
        }
        if (f->kind == 1 && f->bound >= 0) return 1;
        if (f->kind == 2 && f->bound >= -1) return 1;
    }
    return 0;
}

static int safe_call_for_array(const char *name) {
    static const char *const ok[] = {
        "tandem_add", "tandem_sub", "tandem_mul", "tandem_div", "tandem_mod",
        "tandem_lt", "tandem_gt", "tandem_le", "tandem_ge",
        "tandem_truthy", "tandem_strict_eq", "tandem_loose_eq",
        "tandem_band", "tandem_bor", "tandem_bxor", "tandem_shl",
        "tandem_shr", "tandem_ushr", "tandem_member_get",
        "tandem_str_concat", "tandem_str_eq", "tandem_str_cmp",
        "tandem_str_length", "tandem_str_char", "tandem_to_string",
        NULL};
    if (!name) return 0;
    for (int i = 0; ok[i]; i++)
        if (strcmp(name, ok[i]) == 0) return 1;
    return 0;
}

// Checks every block on a path from S to A that does not pass through D again
// for writes to the watched slots and (for array accesses) for mutating calls.
static int region_ok(Ctx *c, IrBlock *S, IrBlock *A, IrInst *access, IrBlock *D,
                     ValKey idxKey, ValKey contKey, int strchar) {
    int ns = block_idx(c, S), na = block_idx(c, A), nd = block_idx(c, D);
    if (ns < 0 || na < 0) return 0;
    char *vis = calloc((size_t)c->nb, 1);
    int *stack = malloc((size_t)c->nb * sizeof(int));
    int sp = 0;
    stack[sp++] = ns;
    vis[ns] = 1;
    int ok = 1;
    while (sp && ok) {
        int bi = stack[--sp];
        IrBlock *b = c->f->blocks[bi];
        for (IrInst *i = b->first; i; i = i->next) {
            if (bi == na && i == access) break;
            if (i->op == IR_STORE) {
                IrVal sp = i->u.store.ptr;
                if ((idxKey.kind == 2 && sp == idxKey.id) ||
                    (contKey.kind == 2 && sp == contKey.id)) {
                    ok = 0;
                    break;
                }
                const IrInst *pd = ir_val_def(c->f, sp);
                if (pd && pd->op == IR_GEP) {
                    IrVal base = pd->u.gep.base;
                    if ((idxKey.kind == 2 && base == idxKey.id) ||
                        (contKey.kind == 2 && base == contKey.id)) {
                        ok = 0;
                        break;
                    }
                }
            }
            if (i->op == IR_MEMCPY || i->op == IR_MEMSET) { ok = 0; break; }
            if (i->op == IR_CALL && i != access) {
                const char *nm = i->u.call.callee;
                if (!safe_call_for_array(nm)) { ok = 0; break; }
            }
        }
        if (!ok) break;
        if (bi == na) continue;
        IrBlock *succ[64];
        uint32_t nsucc = ir_block_succs(b, succ, 64);
        for (uint32_t k = 0; k < nsucc; k++) {
            int si = block_idx(c, succ[k]);
            if (si < 0 || si == nd || vis[si]) continue;
            vis[si] = 1;
            stack[sp++] = si;
        }
    }
    free(vis);
    free(stack);
    return ok;
}

// Resolve a boxed string value to its const global header and report its
// length. Handles the tagged pointer `ptrtoint (global) | tag` form the std
// lowering emits.
static IrGlobal *global_from_value(Ctx *c, IrVal v, int depth) {
    if (depth > 4) return NULL;
    const IrInst *d = ir_val_def(c->f, v);
    if (!d) return NULL;
    if (d->op == IR_GLOBAL) return ir_module_find_global(c->m, d->u.global.name);
    if (d->op == IR_PTRTOI || d->op == IR_INTOP) return global_from_value(c, d->u.conv.v, depth + 1);
    if (d->op == IR_OR) {
        IrGlobal *g = global_from_value(c, d->u.bin.a, depth + 1);
        if (g) return g;
        return global_from_value(c, d->u.bin.b, depth + 1);
    }
    if (d->op == IR_BITCAST) return global_from_value(c, d->u.conv.v, depth + 1);
    return NULL;
}

static int string_global_len(Ctx *c, IrGlobal *g, double *out) {
    if (!g || !g->is_const || !g->init || g->init_len < 12) return 0;
    uint32_t kind;
    memcpy(&kind, g->init, 4);
    if (kind != 1) return 0;
    uint32_t len;
    memcpy(&len, g->init + 8, 4);
    if (len > (1u << 26)) return 0;
    *out = (double)len;
    return 1;
}

static int const_string_len(Ctx *c, IrVal container, IrBlock *A, IrInst *at, double *out) {
    ValKey k = canon_key(c, container);
    if (k.kind == 1) {
        IrGlobal *g = global_from_value(c, k.id, 0);
        return string_global_len(c, g, out);
    }
    if (k.kind != 2) return 0;
    if (slot_escapes(c, k.id)) return 0;
    StoreVec sv = {0};
    for (int bi = 0; bi < c->nb; bi++) {
        IrBlock *b = c->f->blocks[bi];
        for (IrInst *i = b->first; i; i = i->next) {
            if (i->op == IR_STORE && i->u.store.ptr == k.id)
                stores_push(&sv, i, b);
        }
    }
    int ret = 0;
    if (sv.len == 1 && def_before_use(c, sv.items[0].block, sv.items[0].inst, A, at)) {
        IrGlobal *g = global_from_value(c, sv.items[0].inst->u.store.val, 0);
        ret = string_global_len(c, g, out);
    }
    free(sv.items);
    return ret;
}

// The const int32 argument of a call, matching the lowering's literal ids.
static int arg_const_i32(Ctx *c, IrVal v, int64_t want) {
    const IrInst *d = ir_val_def(c->f, v);
    if (!d || d->op != IR_CONST || d->type != IR_T_I32) return 0;
    return d->u.c.i == want;
}

static int gep_offset_zero(Ctx *c, IrVal off) {
    const IrInst *d = ir_val_def(c->f, off);
    if (!d || d->op != IR_CONST) return 0;
    if (d->type == IR_T_I64 || d->type == IR_T_I32) return (uint64_t)d->u.c.i == 0;
    return 0;
}

static IrVal argbuf_stored_value(Ctx *c, IrBlock *b, IrInst *call, IrVal buf) {
    for (IrInst *i = call->prev; i; i = i->prev) {
        if (i->op == IR_STORE) {
            IrVal p = i->u.store.ptr;
            if (p == buf) return i->u.store.val;
            const IrInst *pd = ir_val_def(c->f, p);
            if (pd && pd->op == IR_GEP && pd->u.gep.base == buf &&
                gep_offset_zero(c, pd->u.gep.off))
                return i->u.store.val;
        }
        if (ir_op_is_terminator(i->op)) break;
    }
    return IR_NOVAL;
}

static int access_in_bounds(Ctx *c, const FactVec *facts, int kind, IrVal container,
                            IrVal index, IrBlock *A, IrInst *access) {
    ValKey ck = canon_key(c, container);
    ValKey ik = canon_key(c, index);
    if (ck.kind == 0 || ik.kind == 0) return 0;
    if (!val_nonneg(c, index, A, access, facts)) {
        return 0;
    }
    int strchar = kind == 0;

    for (int i = 0; i < facts->len; i++) {
        const Fact *f = &facts->items[i];
        if (f->kind != 0) continue;
        if (!dominates(c, f->succ, A)) continue;
        if (!key_equal(f->idx, ik) || !key_equal(f->container, ck)) continue;
        if (!region_ok(c, f->succ, A, access, f->branch, ik, ck, strchar)) continue;
        return 1;
    }

    // A constant index into a string literal whose header length is known.
    double idxv, lenv;
    if (val_const_num(c, index, &idxv) && idxv >= 0 && idxv == floor(idxv)) {
        if (const_string_len(c, container, A, access, &lenv) && idxv < lenv) return 1;
    }
    return 0;
}

static void declare_call(Ctx *c, const char *name, IrSig *sig) {
    if (!ir_module_find_func(c->m, name))
        ir_module_declare(c->m, ir_strdup(c->m, name), sig);
}

static void rewrite_char_code(Ctx *c, IrInst *call, IrVal container, IrVal index) {
    const char *nm = BOUNDS_CHARCODE_INBOUNDS;
    IrType params[2] = {IR_T_I64, IR_T_I64};
    IrSig *sig = ir_sig(c->m, IR_T_I64, 2, params, false);
    declare_call(c, nm, sig);
    IrVal *args = ir_alloc(c->m, 2 * sizeof(IrVal));
    args[0] = container;
    args[1] = index;
    call->u.call.callee = nm;
    call->u.call.sig = sig;
    call->u.call.args = args;
    call->u.call.nargs = 2;
    call->u.call.flags = 0;
}

static void rewrite_callee(Ctx *c, IrInst *call, const char *nm) {
    declare_call(c, nm, call->u.call.sig);
    call->u.call.callee = nm;
    call->u.call.flags &= ~IR_CALL_NO_FAST;
}

static int pass_func(Ctx *c) {
    int removed = 0;
    FactVec facts = {0};
    // Branch facts: conditions that dominate their successors.
    for (int bi = 0; bi < c->nb; bi++) {
        if (!c->reach[bi]) continue;
        IrBlock *b = c->f->blocks[bi];
        IrInst *t = b->last;
        if (!t || t->op != IR_CONDBR) continue;
        IrVal cond = t->u.condbr.cond;
        const IrInst *cd = ir_val_def(c->f, cond);
        IrVal cmp = IR_NOVAL;
        if (cd && cd->op == IR_CALL && cd->u.call.callee &&
            strcmp(cd->u.call.callee, "tandem_truthy") == 0 && cd->u.call.nargs == 1) {
            cmp = cd->u.call.args[0];
            cd = ir_val_def(c->f, cmp);
        }
        if (!cd || cd->op != IR_CALL || !cd->u.call.callee) continue;
        const char *nm = cd->u.call.callee;
        if (cd->u.call.nargs < 2) continue;
        IrVal a = cd->u.call.args[0], bb = cd->u.call.args[1];
        IrBlock *tsucc = t->u.condbr.t;
        if (strcmp(nm, "tandem_lt") == 0) {
            ValKey cont;
            if (length_call(c, bb, &cont)) {
                Fact f = {b, tsucc, 0, canon_key(c, a), cont, 0};
                facts_push(&facts, f);
            }
        } else if (strcmp(nm, "tandem_gt") == 0) {
            ValKey cont;
            double k;
            if (length_call(c, a, &cont)) {
                Fact f = {b, tsucc, 0, canon_key(c, bb), cont, 0};
                facts_push(&facts, f);
            } else if (val_const_num(c, bb, &k)) {
                Fact f = {b, tsucc, 2, canon_key(c, a), key_unknown(), k};
                facts_push(&facts, f);
            }
        } else if (strcmp(nm, "tandem_ge") == 0) {
            double k;
            if (val_const_num(c, bb, &k)) {
                Fact f = {b, tsucc, 1, canon_key(c, a), key_unknown(), k};
                facts_push(&facts, f);
            }
        }
    }

    // Collect candidate accesses first, then rewrite (rewriting mutates calls).
    Candidate *cands = NULL;
    int ncands = 0, cap = 0;
    for (int bi = 0; bi < c->nb; bi++) {
        IrBlock *b = c->f->blocks[bi];
        for (IrInst *i = b->first; i; i = i->next) {
            if (i->op != IR_CALL || !i->u.call.callee) continue;
            const char *nm = i->u.call.callee;
            int kind = -1;
            IrVal container = IR_NOVAL, index = IR_NOVAL;
            if (strcmp(nm, "tandem_method_call") == 0 && i->u.call.nargs == 6) {
                if (!arg_const_i32(c, i->u.call.args[0], 11)) continue;
                if (!arg_const_i32(c, i->u.call.args[2], 1)) continue;
                IrVal buf = i->u.call.args[3];
                IrVal stored = argbuf_stored_value(c, b, i, buf);
                if (stored == IR_NOVAL) continue;
                container = i->u.call.args[1];
                index = stored;
                kind = 0;
            } else if (strcmp(nm, "tandem_str_method") == 0 && i->u.call.nargs >= 4) {
                if (!arg_const_i32(c, i->u.call.args[0], 11)) continue;
                if (!arg_const_i32(c, i->u.call.args[2], 1)) continue;
                container = i->u.call.args[1];
                index = i->u.call.args[3];
                kind = 0;
            } else if (strcmp(nm, "tandem_index_get") == 0 && i->u.call.nargs == 4) {
                container = i->u.call.args[0];
                index = i->u.call.args[1];
                kind = 1;
            } else if (strcmp(nm, "tandem_index_set") == 0 && i->u.call.nargs == 5) {
                container = i->u.call.args[0];
                index = i->u.call.args[1];
                kind = 2;
            }
            if (kind < 0) continue;
            if (!access_in_bounds(c, &facts, kind, container, index, b, i)) continue;
            if (ncands == cap) {
                cap = cap ? cap * 2 : 8;
                cands = realloc(cands, (size_t)cap * sizeof(Candidate));
            }
            cands[ncands++] = (Candidate){i, kind, container, index};
        }
    }
    for (int k = 0; k < ncands; k++) {
        Candidate *cd = &cands[k];
        if (cd->kind == 0) rewrite_char_code(c, cd->call, cd->container, cd->index);
        else if (cd->kind == 1) rewrite_callee(c, cd->call, BOUNDS_ARR_GET_INBOUNDS);
        else rewrite_callee(c, cd->call, BOUNDS_ARR_SET_INBOUNDS);
        removed++;
    }
    free(cands);
    free(facts.items);
    return removed;
}

int opt_bounds_run(IrModule *m) {
    int total = 0;
    for (IrFunc *f = m->funcs; f; f = f->next) {
        if (f->is_decl || f->nblocks == 0) continue;
        Ctx c;
        memset(&c, 0, sizeof c);
        c.m = m;
        c.f = f;
        c.nb = (int)f->nblocks;
        // Boxed values are the std-tier form; the pass only matches boxed
        // runtime calls, so infer the mode from the module's imports.
        for (IrFunc *g = m->funcs; g; g = g->next) {
            if (g->name && strncmp(g->name, "tandem_", 7) == 0) {
                c.boxed = 1;
                break;
            }
        }
        compute_doms(&c);
        total += pass_func(&c);
        free(c.dom);
        free(c.reach);
    }
    return total;
}

// Pipeline hook (compiler/opt.h): the pass reports how many bounds checks it
// removed, which is the count the driver's pass record carries.
OptPassResult opt_bounds(IrModule *m) {
    OptPassResult r = {false, 0};
    int removed = opt_bounds_run(m);
    r.changed = removed > 0;
    r.edits = removed > 0 ? (uint32_t)removed : 0;
    return r;
}
