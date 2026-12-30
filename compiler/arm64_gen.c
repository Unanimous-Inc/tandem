// arm64 core-subset code generation from Tandem's canonical IR.

#include "arm64_gen.h"
#include "arm64.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    FIX_NONE = 0,
    FIX_B,
    FIX_BCOND,
    FIX_CBZ,
    FIX_CBNZ
} Fixup;

typedef enum {
    ITEM_INSN = 0,
    ITEM_LABEL
} ItemKind;

typedef struct {
    ItemKind kind;
    uint32_t word;
    char *text;
    size_t word_index;
    int label;
    int label_id;
    // A fixup is resolved once the whole function has its instruction indices.
    Fixup fix;
    int target_label;
    int cond;
    Arm64Reg rt;
    bool is64;
} Item;

typedef struct {
    const IrFunc *f;
    Item *items;
    size_t nitems, capitems;
    int *label_pos; // label id -> instruction index
    size_t nlabels, caplabels;
    uint32_t *slot;
    uint32_t *alloca_off;
    uint32_t nslots;
    uint32_t frame_bytes;
    uint32_t scratch_off;
    uint32_t nscratch;
    size_t ninsns;
    bool failed;
    const char *error;
} FnGen;

typedef struct {
    size_t word_index;
    char *symbol;
} PendingReloc;

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) abort();
    return p;
}

static char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)xmalloc(n);
    memcpy(p, s, n);
    return p;
}

static uint32_t align_up(uint32_t n, uint32_t a) {
    return (n + a - 1u) & ~(a - 1u);
}

static const char *reg_name(Arm64Reg r, bool is64, char *buf, size_t cap) {
    if (r == ARM64_SP) {
        snprintf(buf, cap, "%s", is64 ? "sp" : "wsp");
    } else if (r == ARM64_XZR) {
        snprintf(buf, cap, "%s", is64 ? "xzr" : "wzr");
    } else if ((int)r >= 0 && (int)r <= 30) {
        snprintf(buf, cap, "%c%d", is64 ? 'x' : 'w', (int)r);
    } else {
        snprintf(buf, cap, "?");
    }
    return buf;
}

static const char *label_name(const FnGen *g, int id, char *buf, size_t cap) {
    if (id >= 0 && (uint32_t)id < g->f->nblocks && g->f->blocks[id])
        snprintf(buf, cap, ".L%s_%s", g->f->name, g->f->blocks[id]->label);
    else
        snprintf(buf, cap, ".L%s_%d", g->f->name, id);
    return buf;
}

static void fg_fail(FnGen *g, const char *msg) {
    if (!g->failed) {
        g->failed = true;
        g->error = msg;
    }
}

static Item *fg_add_item(FnGen *g, ItemKind kind) {
    if (g->nitems == g->capitems) {
        g->capitems = g->capitems ? g->capitems * 2 : 64;
        g->items = (Item *)realloc(g->items, g->capitems * sizeof(Item));
        if (!g->items) abort();
    }
    Item *it = &g->items[g->nitems++];
    memset(it, 0, sizeof(*it));
    it->kind = kind;
    it->label_id = -1;
    it->target_label = -1;
    return it;
}

static void fg_raw(FnGen *g, uint32_t word, const char *fmt, ...) {
    if (g->failed) return;
    Item *it = fg_add_item(g, ITEM_INSN);
    it->word = word;
    it->word_index = g->ninsns++;
    char text[192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    it->text = xstrdup(text);
}

static void fg_fixed(FnGen *g, bool ok, uint32_t word, const char *fmt, ...) {
    if (g->failed) return;
    if (!ok) {
        fg_fail(g, "arm64 encoder refused an instruction");
        return;
    }
    char text[192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    fg_raw(g, word, "%s", text);
}

static int fg_new_label(FnGen *g) {
    if (g->nlabels == g->caplabels) {
        g->caplabels = g->caplabels ? g->caplabels * 2 : 16;
        g->label_pos = (int *)realloc(g->label_pos, g->caplabels * sizeof(int));
        if (!g->label_pos) abort();
    }
    int id = (int)g->nlabels++;
    g->label_pos[id] = -1;
    return id;
}

static void fg_place_label(FnGen *g, int id) {
    if (id < 0) return;
    if ((size_t)id >= g->nlabels) {
        while (g->nlabels <= (size_t)id) fg_new_label(g);
    }
    g->label_pos[id] = (int)g->ninsns;
    Item *it = fg_add_item(g, ITEM_LABEL);
    it->label_id = id;
    it->word_index = g->ninsns;
}

static void fg_branch(FnGen *g, Fixup fix, int label, int cond, Arm64Reg rt,
                      bool is64, const char *fmt, ...) {
    if (g->failed) return;
    Item *it = fg_add_item(g, ITEM_INSN);
    it->word_index = g->ninsns++;
    it->fix = fix;
    it->target_label = label;
    it->cond = cond;
    it->rt = rt;
    it->is64 = is64;
    char text[192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    it->text = xstrdup(text);
}

static bool fg_init(FnGen *g, const IrFunc *f) {
    memset(g, 0, sizeof *g);
    g->f = f;
    g->nlabels = f->nblocks;
    g->caplabels = g->nlabels ? g->nlabels : 1;
    g->label_pos = (int *)xmalloc(g->caplabels * sizeof(int));
    for (size_t i = 0; i < g->caplabels; i++) g->label_pos[i] = -1;
    return true;
}

static void fg_free(FnGen *g) {
    for (size_t i = 0; i < g->nitems; i++) free(g->items[i].text);
    free(g->items);
    free(g->label_pos);
    free(g->slot);
    free(g->alloca_off);
}

// ---- frame layout ---------------------------------------------------------

static uint32_t max_block_phis(const IrFunc *f) {
    uint32_t max = 0;
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        const IrBlock *b = f->blocks[bi];
        uint32_t n = 0;
        for (const IrInst *i = b->first; i && i->op == IR_PHI; i = i->next) n++;
        if (n > max) max = n;
    }
    return max;
}

static bool layout_fn(FnGen *g) {
    const IrFunc *f = g->f;
    g->nslots = f->nvalues ? f->nvalues : 1;
    g->slot = (uint32_t *)xmalloc(g->nslots * sizeof(uint32_t));
    g->alloca_off = (uint32_t *)xmalloc(g->nslots * sizeof(uint32_t));
    uint32_t off = 0;
    for (uint32_t v = 0; v < f->nvalues; v++) {
        g->slot[v] = off;
        g->alloca_off[v] = 0;
        off += 8;
        const IrInst *d = f->values[v].def;
        if (d && d->op == IR_ALLOCA) {
            off = align_up(off, 16);
            g->alloca_off[v] = off;
            uint32_t bytes = d->u.alloca.bytes < 8 ? 8 : d->u.alloca.bytes;
            off += align_up(bytes, 16);
        }
    }
    g->nscratch = max_block_phis(f);
    g->scratch_off = off;
    off += g->nscratch * 8;
    g->frame_bytes = align_up(off, 16);
    if (g->frame_bytes > 4095) {
        fg_fail(g, "frame does not fit the arm64 prologue immediate");
        return false;
    }
    return true;
}

// ---- slot and immediate helpers ------------------------------------------

static void emit_slot_load(FnGen *g, Arm64Reg rt, uint32_t off, bool is64) {
    uint32_t w = 0;
    bool ok = arm64_ldr(&w, rt, ARM64_SP, (int64_t)off, 8);
    char rb[16];
    (void)is64;
    fg_fixed(g, ok, w, "ldr %s, [sp, #%u]", reg_name(rt, true, rb, sizeof rb), off);
}

static void emit_slot_store(FnGen *g, Arm64Reg rt, uint32_t off) {
    uint32_t w = 0;
    bool ok = arm64_str(&w, rt, ARM64_SP, (int64_t)off, 8);
    char rb[16];
    fg_fixed(g, ok, w, "str %s, [sp, #%u]", reg_name(rt, true, rb, sizeof rb), off);
}

static void emit_mov_imm(FnGen *g, Arm64Reg rd, uint64_t imm, bool is64) {
    uint32_t out[4];
    int n = arm64_mov_imm(out, rd, imm, is64);
    if (n == 0) {
        fg_fail(g, "arm64 immediate move refused");
        return;
    }
    char rb[16];
    for (int k = 0; k < n; k++)
        fg_raw(g, out[k], "mov %s, #0x%llx", reg_name(rd, is64, rb, sizeof rb),
               (unsigned long long)imm);
}

static int ir_mem_size(IrType t) {
    switch (t) {
        case IR_T_I1:
        case IR_T_I8: return 1;
        case IR_T_I16: return 2;
        case IR_T_I32: return 4;
        case IR_T_I64:
        case IR_T_PTR:
        case IR_T_F64: return 8;
        default: return 0;
    }
}

static Arm64Cond cond_for_pred(IrPred p) {
    switch (p) {
        case IR_ICMP_EQ: return ARM64_COND_EQ;
        case IR_ICMP_NE: return ARM64_COND_NE;
        case IR_ICMP_SLT: return ARM64_COND_LT;
        case IR_ICMP_SLE: return ARM64_COND_LE;
        case IR_ICMP_SGT: return ARM64_COND_GT;
        case IR_ICMP_SGE: return ARM64_COND_GE;
        case IR_ICMP_ULT: return ARM64_COND_CC;
        case IR_ICMP_ULE: return ARM64_COND_LS;
        case IR_ICMP_UGT: return ARM64_COND_HI;
        case IR_ICMP_UGE: return ARM64_COND_CS;
        default: return ARM64_COND_EQ;
    }
}

static const char *cond_name(Arm64Cond c) {
    switch (c) {
        case ARM64_COND_EQ: return "eq";
        case ARM64_COND_NE: return "ne";
        case ARM64_COND_CS: return "cs";
        case ARM64_COND_CC: return "cc";
        case ARM64_COND_MI: return "mi";
        case ARM64_COND_PL: return "pl";
        case ARM64_COND_VS: return "vs";
        case ARM64_COND_VC: return "vc";
        case ARM64_COND_HI: return "hi";
        case ARM64_COND_LS: return "ls";
        case ARM64_COND_GE: return "ge";
        case ARM64_COND_LT: return "lt";
        case ARM64_COND_GT: return "gt";
        case ARM64_COND_LE: return "le";
        case ARM64_COND_AL: return "al";
        default: return "nv";
    }
}

static bool is_i32(const IrFunc *f, IrVal v) {
    return ir_val_type(f, v) == IR_T_I32;
}

// ---- phi copies -----------------------------------------------------------

static void emit_phi_copies(FnGen *g, const IrBlock *from, const IrBlock *to) {
    if (!to) return;
    uint32_t n = 0;
    for (const IrInst *i = to->first; i && i->op == IR_PHI; i = i->next) n++;
    if (n == 0) return;
    if (n > g->nscratch) {
        fg_fail(g, "phi copy needs more scratch than the frame reserves");
        return;
    }
    uint32_t k = 0;
    for (const IrInst *i = to->first; i && i->op == IR_PHI; i = i->next, k++) {
        for (uint32_t a = 0; a < i->u.phi.narms; a++) {
            if (i->u.phi.arms[a].block == from) {
                emit_slot_load(g, ARM64_X9, g->slot[i->u.phi.arms[a].val], true);
                emit_slot_store(g, ARM64_X9, g->scratch_off + k * 8);
                break;
            }
        }
    }
    k = 0;
    for (const IrInst *i = to->first; i && i->op == IR_PHI; i = i->next, k++) {
        emit_slot_load(g, ARM64_X9, g->scratch_off + k * 8, true);
        emit_slot_store(g, ARM64_X9, g->slot[i->id]);
    }
}

// ---- instruction lowering -------------------------------------------------
