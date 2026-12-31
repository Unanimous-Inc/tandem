// arm64 core-subset code generation from Tandem's canonical IR.

#include "arm64_gen.h"
#include "arm64.h"
#include "arm64_abi.h"
#include "arm64_rt.h"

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
    uint32_t callee_off;
    uint32_t nscratch;
    size_t ninsns;
    bool failed;
    const char *error;
} FnGen;

typedef struct {
    size_t word_index;
    char *symbol;
    Arm64RelocKind kind;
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
    g->callee_off = align_up(off, 8);
    off = g->callee_off + 80;
    g->frame_bytes = align_up(off, 16);
    if (g->frame_bytes > 4095) {
        fg_fail(g, "frame does not fit the arm64 prologue immediate");
        return false;
    }
    return true;
}

// ---- slot and immediate helpers ------------------------------------------

static void emit_slot_load_adj(FnGen *g, Arm64Reg rt, uint32_t off,
                               uint32_t adj, bool is64) {
    uint32_t w = 0;
    bool ok = arm64_ldr(&w, rt, ARM64_SP, (int64_t)(off + adj), 8);
    char rb[16];
    (void)is64;
    fg_fixed(g, ok, w, "ldr %s, [sp, #%u]", reg_name(rt, true, rb, sizeof rb), off + adj);
}

static void emit_slot_store_adj(FnGen *g, Arm64Reg rt, uint32_t off,
                                uint32_t adj) {
    uint32_t w = 0;
    bool ok = arm64_str(&w, rt, ARM64_SP, (int64_t)(off + adj), 8);
    char rb[16];
    fg_fixed(g, ok, w, "str %s, [sp, #%u]", reg_name(rt, true, rb, sizeof rb), off + adj);
}

static void emit_fp_slot_load_adj(FnGen *g, Arm64VReg rt, uint32_t off,
                                  uint32_t adj) {
    uint32_t w = 0;
    bool ok = arm64_ldr_f64(&w, rt, ARM64_SP, (int64_t)(off + adj));
    fg_fixed(g, ok, w, "ldr d%u, [sp, #%u]", (unsigned)rt, off + adj);
}

static void emit_fp_slot_store_adj(FnGen *g, Arm64VReg rt, uint32_t off,
                                   uint32_t adj) {
    uint32_t w = 0;
    bool ok = arm64_str_f64(&w, rt, ARM64_SP, (int64_t)(off + adj));
    fg_fixed(g, ok, w, "str d%u, [sp, #%u]", (unsigned)rt, off + adj);
}

static void emit_slot_load(FnGen *g, Arm64Reg rt, uint32_t off, bool is64) {
    emit_slot_load_adj(g, rt, off, 0, is64);
}

static void emit_slot_store(FnGen *g, Arm64Reg rt, uint32_t off) {
    emit_slot_store_adj(g, rt, off, 0);
}

static void emit_fp_slot_load(FnGen *g, Arm64VReg rt, uint32_t off) {
    emit_fp_slot_load_adj(g, rt, off, 0);
}

static void emit_fp_slot_store(FnGen *g, Arm64VReg rt, uint32_t off) {
    emit_fp_slot_store_adj(g, rt, off, 0);
}

static const Arm64Reg CALLEE_SAVED[10] = {
    ARM64_X19, ARM64_X20, ARM64_X21, ARM64_X22, ARM64_X23,
    ARM64_X24, ARM64_X25, ARM64_X26, ARM64_X27, ARM64_X28,
};

static void emit_callee_saves(FnGen *g) {
    for (int k = 0; k < 10; k++) {
        uint32_t w = 0;
        uint32_t off = g->callee_off + (uint32_t)k * 8;
        bool ok = arm64_str(&w, CALLEE_SAVED[k], ARM64_SP, (int64_t)off, 8);
        char rb[16];
        fg_fixed(g, ok, w, "str %s, [sp, #%u]",
                 reg_name(CALLEE_SAVED[k], true, rb, sizeof rb), off);
    }
}

static void emit_callee_restores(FnGen *g) {
    for (int k = 0; k < 10; k++) {
        uint32_t w = 0;
        uint32_t off = g->callee_off + (uint32_t)k * 8;
        bool ok = arm64_ldr(&w, CALLEE_SAVED[k], ARM64_SP, (int64_t)off, 8);
        char rb[16];
        fg_fixed(g, ok, w, "ldr %s, [sp, #%u]",
                 reg_name(CALLEE_SAVED[k], true, rb, sizeof rb), off);
    }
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

static void emit_binary(FnGen *g, const IrInst *i) {
    bool i32 = i->type == IR_T_I32;
    if (i->op == IR_SREM || i->op == IR_UREM) {
        emit_slot_load(g, ARM64_X11, g->slot[i->u.bin.a], !i32);
        emit_slot_load(g, ARM64_X10, g->slot[i->u.bin.b], !i32);
        uint32_t w = 0;
        char rd[16], rn[16], rm[16];
        bool ok = i->op == IR_SREM
                      ? arm64_sdiv(&w, ARM64_X9, ARM64_X11, ARM64_X10, !i32)
                      : arm64_udiv(&w, ARM64_X9, ARM64_X11, ARM64_X10, !i32);
        fg_fixed(g, ok, w, "%s %s, %s, %s", i->op == IR_SREM ? "sdiv" : "udiv",
                 reg_name(ARM64_X9, !i32, rd, sizeof rd),
                 reg_name(ARM64_X11, !i32, rn, sizeof rn),
                 reg_name(ARM64_X10, !i32, rm, sizeof rm));
        ok = arm64_msub(&w, ARM64_X9, ARM64_X9, ARM64_X10, ARM64_X11, !i32);
        fg_fixed(g, ok, w, "msub %s, %s, %s, %s",
                 reg_name(ARM64_X9, !i32, rd, sizeof rd),
                 reg_name(ARM64_X9, !i32, rn, sizeof rn),
                 reg_name(ARM64_X10, !i32, rm, sizeof rm),
                 reg_name(ARM64_X11, !i32, rd, sizeof rd));
        emit_slot_store(g, ARM64_X9, g->slot[i->id]);
        return;
    }
    emit_slot_load(g, ARM64_X9, g->slot[i->u.bin.a], !i32);
    emit_slot_load(g, ARM64_X10, g->slot[i->u.bin.b], !i32);
    uint32_t w = 0;
    bool ok = false;
    const char *mn = "add";
    switch (i->op) {
        case IR_ADD:
            mn = "add"; ok = arm64_add_reg(&w, ARM64_X9, ARM64_X9, ARM64_X10, !i32); break;
        case IR_SUB:
            mn = "sub"; ok = arm64_sub_reg(&w, ARM64_X9, ARM64_X9, ARM64_X10, !i32); break;
        case IR_MUL:
            mn = "mul"; ok = arm64_mul(&w, ARM64_X9, ARM64_X9, ARM64_X10, !i32); break;
        case IR_SDIV:
            mn = "sdiv"; ok = arm64_sdiv(&w, ARM64_X9, ARM64_X9, ARM64_X10, !i32); break;
        case IR_UDIV:
            mn = "udiv"; ok = arm64_udiv(&w, ARM64_X9, ARM64_X9, ARM64_X10, !i32); break;
        case IR_AND:
            mn = "and"; ok = arm64_and_reg(&w, ARM64_X9, ARM64_X9, ARM64_X10, !i32); break;
        case IR_OR:
            mn = "orr"; ok = arm64_orr_reg(&w, ARM64_X9, ARM64_X9, ARM64_X10, !i32); break;
        case IR_XOR:
            mn = "eor"; ok = arm64_eor_reg(&w, ARM64_X9, ARM64_X9, ARM64_X10, !i32); break;
        case IR_SHL:
            mn = "lsl"; ok = arm64_lslv(&w, ARM64_X9, ARM64_X9, ARM64_X10, !i32); break;
        case IR_LSHR:
            mn = "lsr"; ok = arm64_lsrv(&w, ARM64_X9, ARM64_X9, ARM64_X10, !i32); break;
        case IR_ASHR:
            mn = "asr"; ok = arm64_asrv(&w, ARM64_X9, ARM64_X9, ARM64_X10, !i32); break;
        default:
            fg_fail(g, "unsupported arm64 binary operation");
            return;
    }
    char r1[16], r2[16], r3[16];
    fg_fixed(g, ok, w, "%s %s, %s, %s", mn,
             reg_name(ARM64_X9, !i32, r1, sizeof r1),
             reg_name(ARM64_X9, !i32, r2, sizeof r2),
             reg_name(ARM64_X10, !i32, r3, sizeof r3));
    emit_slot_store(g, ARM64_X9, g->slot[i->id]);
}

static void emit_icmp(FnGen *g, const IrInst *i) {
    bool i32 = is_i32(g->f, i->u.cmp.a);
    emit_slot_load(g, ARM64_X9, g->slot[i->u.cmp.a], !i32);
    emit_slot_load(g, ARM64_X10, g->slot[i->u.cmp.b], !i32);
    uint32_t w = 0;
    char rb[16];
    bool ok = arm64_cmp_reg(&w, ARM64_X9, ARM64_X10, !i32);
    char rb2[16];
    fg_fixed(g, ok, w, "cmp %s, %s",
             reg_name(ARM64_X9, !i32, rb, sizeof rb),
             reg_name(ARM64_X10, !i32, rb2, sizeof rb2));
    Arm64Cond cond = cond_for_pred(i->u.cmp.pred);
    int ltrue = fg_new_label(g);
    int lend = fg_new_label(g);
    char ln[64], ln2[64];
    fg_branch(g, FIX_BCOND, ltrue, (int)cond, ARM64_XZR, true,
              "b.%s %s", cond_name(cond), label_name(g, ltrue, ln, sizeof ln));
    ok = arm64_movz(&w, ARM64_X9, 0, 0, true);
    fg_fixed(g, ok, w, "movz x9, #0");
    fg_branch(g, FIX_B, lend, 0, ARM64_XZR, true, "b %s", label_name(g, lend, ln, sizeof ln));
    fg_place_label(g, ltrue);
    ok = arm64_movz(&w, ARM64_X9, 1, 0, true);
    fg_fixed(g, ok, w, "movz x9, #1");
    fg_place_label(g, lend);
    emit_slot_store(g, ARM64_X9, g->slot[i->id]);
    (void)ln2;
}

static void emit_const(FnGen *g, const IrInst *i) {
    if (i->type == IR_T_PTR && i->u.c.is_null) {
        emit_mov_imm(g, ARM64_X9, 0, true);
    } else if (i->type == IR_T_F64) {
        uint64_t bits;
        memcpy(&bits, &i->u.c.f, sizeof bits);
        emit_mov_imm(g, ARM64_X9, bits, true);
    } else if (i->type == IR_T_I32) {
        emit_mov_imm(g, ARM64_X9, (uint64_t)(uint32_t)i->u.c.i, false);
    } else if (i->type == IR_T_I64 || i->type == IR_T_PTR || i->type == IR_T_I1 ||
               i->type == IR_T_I8 || i->type == IR_T_I16) {
        emit_mov_imm(g, ARM64_X9, (uint64_t)i->u.c.i, true);
    } else {
        fg_fail(g, "arm64 core codegen cannot materialize this constant type");
        return;
    }
    emit_slot_store(g, ARM64_X9, g->slot[i->id]);
}

static void emit_load(FnGen *g, const IrInst *i) {
    if (i->type == IR_T_F64) {
        emit_slot_load(g, ARM64_X9, g->slot[i->u.load.ptr], true);
        uint32_t w = 0;
        bool ok = arm64_ldr_f64(&w, ARM64_D0, ARM64_X9, 0);
        fg_fixed(g, ok, w, "ldr d0, [x9]");
        emit_fp_slot_store(g, ARM64_D0, g->slot[i->id]);
        return;
    }
    int size = ir_mem_size(i->type);
    if (size == 0) {
        fg_fail(g, "unsupported arm64 load type");
        return;
    }
    emit_slot_load(g, ARM64_X9, g->slot[i->u.load.ptr], true);
    uint32_t w = 0;
    bool ok = arm64_ldr(&w, ARM64_X10, ARM64_X9, 0, size);
    fg_fixed(g, ok, w, "ldr %s, [%s]", size == 8 ? "x10" : "w10", "x9");
    emit_slot_store(g, ARM64_X10, g->slot[i->id]);
}

static void emit_store(FnGen *g, const IrInst *i) {
    IrType vt = ir_val_type(g->f, i->u.store.val);
    if (vt == IR_T_F64) {
        emit_fp_slot_load(g, ARM64_D0, g->slot[i->u.store.val]);
        emit_slot_load(g, ARM64_X9, g->slot[i->u.store.ptr], true);
        uint32_t w = 0;
        bool ok = arm64_str_f64(&w, ARM64_D0, ARM64_X9, 0);
        fg_fixed(g, ok, w, "str d0, [x9]");
        return;
    }
    int size = ir_mem_size(vt);
    if (size == 0) {
        fg_fail(g, "unsupported arm64 store type");
        return;
    }
    emit_slot_load(g, ARM64_X10, g->slot[i->u.store.val], size == 8);
    emit_slot_load(g, ARM64_X9, g->slot[i->u.store.ptr], true);
    uint32_t w = 0;
    bool ok = arm64_str(&w, ARM64_X10, ARM64_X9, 0, size);
    fg_fixed(g, ok, w, "str %s, [%s]", size == 8 ? "x10" : "w10", "x9");
}

static void add_pending_reloc(PendingReloc **relocs, size_t *nrelocs,
                               size_t *caprelocs, size_t word_index,
                               const char *symbol, Arm64RelocKind kind) {
    if (*nrelocs == *caprelocs) {
        *caprelocs = *caprelocs ? *caprelocs * 2 : 16;
        *relocs = (PendingReloc *)realloc(*relocs, *caprelocs * sizeof(PendingReloc));
        if (!*relocs) abort();
    }
    (*relocs)[*nrelocs].word_index = word_index;
    (*relocs)[*nrelocs].symbol = xstrdup(symbol);
    (*relocs)[*nrelocs].kind = kind;
    (*nrelocs)++;
}

static void emit_global(FnGen *g, const IrInst *i, PendingReloc **relocs,
                        size_t *nrelocs, size_t *caprelocs) {
    size_t adrp_index = g->ninsns;
    fg_raw(g, 0x90000009u, "adrp x9, @%s@PAGE", i->u.global.name);
    add_pending_reloc(relocs, nrelocs, caprelocs, adrp_index, i->u.global.name,
                      ARM64_RELOC_PAGE21);
    size_t add_index = g->ninsns;
    uint32_t w = 0;
    bool ok = arm64_add_imm(&w, ARM64_X9, ARM64_X9, 0, false, true);
    fg_fixed(g, ok, w, "add x9, x9, @%s@PAGEOFF", i->u.global.name);
    add_pending_reloc(relocs, nrelocs, caprelocs, add_index, i->u.global.name,
                      ARM64_RELOC_PAGEOFF12);
    emit_slot_store(g, ARM64_X9, g->slot[i->id]);
}

static void emit_fp_bin(FnGen *g, const IrInst *i) {
    emit_fp_slot_load(g, ARM64_D0, g->slot[i->u.bin.a]);
    emit_fp_slot_load(g, ARM64_D1, g->slot[i->u.bin.b]);
    uint32_t w = 0;
    bool ok = false;
    const char *mn = "fadd";
    switch (i->op) {
        case IR_FADD: mn = "fadd"; ok = arm64_fadd(&w, ARM64_D0, ARM64_D0, ARM64_D1); break;
        case IR_FSUB: mn = "fsub"; ok = arm64_fsub(&w, ARM64_D0, ARM64_D0, ARM64_D1); break;
        case IR_FMUL: mn = "fmul"; ok = arm64_fmul(&w, ARM64_D0, ARM64_D0, ARM64_D1); break;
        case IR_FDIV: mn = "fdiv"; ok = arm64_fdiv(&w, ARM64_D0, ARM64_D0, ARM64_D1); break;
        default:
            fg_fail(g, "unsupported arm64 floating-point operation");
            return;
    }
    fg_fixed(g, ok, w, "%s d0, d0, d1", mn);
    emit_fp_slot_store(g, ARM64_D0, g->slot[i->id]);
}

static void emit_fneg(FnGen *g, const IrInst *i) {
    emit_fp_slot_load(g, ARM64_D0, g->slot[i->u.bin.a]);
    uint32_t w = 0;
    bool ok = arm64_fneg(&w, ARM64_D0, ARM64_D0);
    fg_fixed(g, ok, w, "fneg d0, d0");
    emit_fp_slot_store(g, ARM64_D0, g->slot[i->id]);
}

static void emit_fcmp(FnGen *g, const IrInst *i) {
    emit_fp_slot_load(g, ARM64_D0, g->slot[i->u.cmp.a]);
    emit_fp_slot_load(g, ARM64_D1, g->slot[i->u.cmp.b]);
    uint32_t w = 0;
    bool ok = arm64_fcmp(&w, ARM64_D0, ARM64_D1);
    fg_fixed(g, ok, w, "fcmp d0, d1");
    Arm64Cond conds[2];
    int ncond = 0;
    switch (i->u.cmp.pred) {
        case IR_FCMP_OEQ: conds[ncond++] = ARM64_COND_EQ; break;
        case IR_FCMP_ONE: conds[ncond++] = ARM64_COND_GT; conds[ncond++] = ARM64_COND_MI; break;
        case IR_FCMP_OLT: conds[ncond++] = ARM64_COND_MI; break;
        case IR_FCMP_OLE: conds[ncond++] = ARM64_COND_LS; break;
        case IR_FCMP_OGT: conds[ncond++] = ARM64_COND_GT; break;
        case IR_FCMP_OGE: conds[ncond++] = ARM64_COND_GE; break;
        case IR_FCMP_UEQ: conds[ncond++] = ARM64_COND_EQ; conds[ncond++] = ARM64_COND_VS; break;
        case IR_FCMP_UNE: conds[ncond++] = ARM64_COND_NE; break;
        case IR_FCMP_ULT: conds[ncond++] = ARM64_COND_LT; break;
        case IR_FCMP_ULE: conds[ncond++] = ARM64_COND_LE; break;
        case IR_FCMP_UGT: conds[ncond++] = ARM64_COND_HI; break;
        case IR_FCMP_UGE: conds[ncond++] = ARM64_COND_CS; break;
        case IR_FCMP_ORD: conds[ncond++] = ARM64_COND_VC; break;
        case IR_FCMP_UNO: conds[ncond++] = ARM64_COND_VS; break;
        default:
            fg_fail(g, "unsupported arm64 floating-point comparison");
            return;
    }
    int ltrue = fg_new_label(g);
    int lend = fg_new_label(g);
    char ln[64];
    for (int k = 0; k < ncond; k++) {
        char lb[64];
        snprintf(lb, sizeof lb, "b.%s %s", cond_name(conds[k]),
                 label_name(g, ltrue, ln, sizeof ln));
        fg_branch(g, FIX_BCOND, ltrue, (int)conds[k], ARM64_XZR, true, "%s", lb);
    }
    ok = arm64_movz(&w, ARM64_X9, 0, 0, true);
    fg_fixed(g, ok, w, "movz x9, #0");
    char ln2[64];
    fg_branch(g, FIX_B, lend, 0, ARM64_XZR, true, "b %s", label_name(g, lend, ln2, sizeof ln2));
    fg_place_label(g, ltrue);
    ok = arm64_movz(&w, ARM64_X9, 1, 0, true);
    fg_fixed(g, ok, w, "movz x9, #1");
    fg_place_label(g, lend);
    emit_slot_store(g, ARM64_X9, g->slot[i->id]);
}

static void emit_int_to_fp(FnGen *g, const IrInst *i, bool is_unsigned) {
    IrType from = ir_val_type(g->f, i->u.conv.v);
    if (from != IR_T_I32 && from != IR_T_I64) {
        fg_fail(g, "arm64 floating-point conversion does not support this integer type");
        return;
    }
    bool is64 = from == IR_T_I64;
    emit_slot_load(g, ARM64_X9, g->slot[i->u.conv.v], true);
    uint32_t w = 0;
    bool ok = is_unsigned ? arm64_ucvtf(&w, ARM64_D0, ARM64_X9, is64)
                          : arm64_scvtf(&w, ARM64_D0, ARM64_X9, is64);
    fg_fixed(g, ok, w, "%s d0, %s", is_unsigned ? "ucvtf" : "scvtf", is64 ? "x9" : "w9");
    emit_fp_slot_store(g, ARM64_D0, g->slot[i->id]);
}

static void emit_fp_to_int(FnGen *g, const IrInst *i, bool is_unsigned) {
    if (i->type != IR_T_I32 && i->type != IR_T_I64) {
        fg_fail(g, "arm64 floating-point conversion does not support this integer type");
        return;
    }
    bool is64 = i->type == IR_T_I64;
    emit_fp_slot_load(g, ARM64_D0, g->slot[i->u.conv.v]);
    uint32_t w = 0;
    bool ok = is_unsigned ? arm64_fcvtzu(&w, ARM64_X9, ARM64_D0, is64)
                          : arm64_fcvtzs(&w, ARM64_X9, ARM64_D0, is64);
    fg_fixed(g, ok, w, "%s %s, d0", is_unsigned ? "fcvtzu" : "fcvtzs", is64 ? "x9" : "w9");
    emit_slot_store(g, ARM64_X9, g->slot[i->id]);
}

static void emit_call(FnGen *g, const IrInst *i, PendingReloc **relocs,
                      size_t *nrelocs, size_t *caprelocs) {
    const IrSig *sig = i->u.call.sig;
    const Arm64RtSig *rt = NULL;
    if (i->op == IR_CALL) {
        rt = arm64_rt_find(i->u.call.callee);
        if (!rt && strncmp(i->u.call.callee, "tandem_", 7) == 0) {
            fg_fail(g, "arm64 core codegen does not know this Tandem runtime call");
            return;
        }
        if (rt && !arm64_rt_validate(i->u.call.callee, sig, NULL, 0)) {
            fg_fail(g, "arm64 runtime call signature disagrees with its prototype");
            return;
        }
    }
    bool variadic = (sig && sig->variadic) || (rt && rt->variadic);
    uint32_t nfixed = variadic
                          ? (sig ? sig->nparams : (rt ? rt->nparams : 0))
                          : i->u.call.nargs;
    uint32_t nargs = i->u.call.nargs;
    IrType *types = nargs ? (IrType *)calloc(nargs, sizeof(IrType)) : NULL;
    Arm64ArgPlace *places = nargs ? (Arm64ArgPlace *)calloc(nargs, sizeof(*places)) : NULL;
    if (nargs && (!types || !places)) {
        free(types);
        free(places);
        fg_fail(g, "out of memory classifying an arm64 call");
        return;
    }
    for (uint32_t k = 0; k < nargs; k++)
        types[k] = ir_val_type(g->f, i->u.call.args[k]);
    uint32_t area = arm64_abi_classify_args(types, nargs, nfixed, variadic, places);
    if (area > 4095) {
        free(types);
        free(places);
        fg_fail(g, "arm64 outgoing argument area does not fit the immediate");
        return;
    }
    if (area != 0) {
        uint32_t w = 0;
        bool ok = arm64_sub_imm(&w, ARM64_SP, ARM64_SP, area, false, true);
        fg_fixed(g, ok, w, "sub sp, sp, #%u", area);
    }

    // Spill stack arguments first. Slots are addressed from the outgoing sp,
    // so the frame's own slots shift by the outgoing area size.
    for (uint32_t k = 0; k < nargs; k++) {
        if (places[k].cls != ARM64_ARG_STACK) continue;
        uint32_t slot = g->slot[i->u.call.args[k]];
        if (types[k] == IR_T_F64) {
            emit_fp_slot_load_adj(g, ARM64_D0, slot, area);
            uint32_t w = 0;
            bool ok = arm64_str_f64(&w, ARM64_D0, ARM64_SP,
                                    (int64_t)places[k].stack_off);
            fg_fixed(g, ok, w, "str d0, [sp, #%u]", places[k].stack_off);
        } else {
            emit_slot_load_adj(g, ARM64_X9, slot, area, true);
            uint32_t w = 0;
            bool ok = arm64_str(&w, ARM64_X9, ARM64_SP,
                                (int64_t)places[k].stack_off, 8);
            fg_fixed(g, ok, w, "str x9, [sp, #%u]", places[k].stack_off);
        }
    }

    for (uint32_t k = 0; k < nargs; k++) {
        uint32_t slot = g->slot[i->u.call.args[k]];
        if (places[k].cls == ARM64_ARG_FPR) {
            emit_fp_slot_load_adj(g, (Arm64VReg)(ARM64_D0 + places[k].reg), slot, area);
        } else if (places[k].cls == ARM64_ARG_GPR) {
            emit_slot_load_adj(g, (Arm64Reg)(ARM64_X0 + places[k].reg), slot,
                               area, true);
        }
    }

    if (i->op == IR_CALLI) {
        emit_slot_load_adj(g, ARM64_X9, g->slot[i->u.call.callee_val], area, true);
        uint32_t w = 0;
        bool ok = arm64_blr(&w, ARM64_X9);
        fg_fixed(g, ok, w, "blr x9");
    } else {
        uint32_t w = 0;
        bool ok = arm64_bl(&w, 0);
        fg_fixed(g, ok, w, "bl %s", i->u.call.callee);
        add_pending_reloc(relocs, nrelocs, caprelocs, g->ninsns - 1,
                          i->u.call.callee, ARM64_RELOC_BRANCH26);
    }
    if (area != 0) {
        uint32_t w = 0;
        bool ok = arm64_add_imm(&w, ARM64_SP, ARM64_SP, area, false, true);
        fg_fixed(g, ok, w, "add sp, sp, #%u", area);
    }
    if (i->type != IR_T_VOID && i->id != IR_NOVAL) {
        if (i->type == IR_T_F64) emit_fp_slot_store(g, ARM64_D0, g->slot[i->id]);
        else emit_slot_store(g, ARM64_X0, g->slot[i->id]);
    }
    free(types);
    free(places);
}

static void emit_function_body(FnGen *g, const IrFunc *f, PendingReloc **relocs,
                               size_t *nrelocs, size_t *caprelocs) {
    uint32_t out[4];
    int pn = arm64_prologue(out, g->frame_bytes);
    if (pn == 0) {
        fg_fail(g, "arm64 prologue refused the frame size");
        return;
    }
    for (int k = 0; k < pn; k++) {
        if (k == 0) fg_raw(g, out[k], "stp x29, x30, [sp, #-16]!");
        else if (k == 1) fg_raw(g, out[k], "mov x29, sp");
        else fg_raw(g, out[k], "sub sp, sp, #%u", g->frame_bytes);
    }
    emit_callee_saves(g);

    uint32_t nparams = f->nparams;
    IrType *ptypes = nparams ? (IrType *)calloc(nparams, sizeof(IrType)) : NULL;
    Arm64ArgPlace *pplaces = nparams ? (Arm64ArgPlace *)calloc(nparams, sizeof(*pplaces)) : NULL;
    if (nparams && (!ptypes || !pplaces)) {
        free(ptypes);
        free(pplaces);
        fg_fail(g, "out of memory classifying arm64 parameters");
        return;
    }
    for (uint32_t k = 0; k < nparams; k++) ptypes[k] = ir_val_type(f, k);
    (void)arm64_abi_classify_args(ptypes, nparams, nparams, false, pplaces);
    for (uint32_t k = 0; k < nparams; k++) {
        if (pplaces[k].cls == ARM64_ARG_STACK) {
            uint32_t off = 16u + pplaces[k].stack_off;
            uint32_t w = 0;
            if (ptypes[k] == IR_T_F64) {
                bool ok = arm64_ldr_f64(&w, ARM64_D0, ARM64_X29, (int64_t)off);
                fg_fixed(g, ok, w, "ldr d0, [x29, #%u]", off);
                emit_fp_slot_store(g, ARM64_D0, g->slot[k]);
            } else {
                bool ok = arm64_ldr(&w, ARM64_X9, ARM64_X29, (int64_t)off, 8);
                fg_fixed(g, ok, w, "ldr x9, [x29, #%u]", off);
                emit_slot_store(g, ARM64_X9, g->slot[k]);
            }
        } else if (pplaces[k].cls == ARM64_ARG_FPR) {
            emit_fp_slot_store(g, (Arm64VReg)(ARM64_D0 + pplaces[k].reg), g->slot[k]);
        } else {
            emit_slot_store(g, (Arm64Reg)(ARM64_X0 + pplaces[k].reg), g->slot[k]);
        }
    }
    free(ptypes);
    free(pplaces);

    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        const IrBlock *b = f->blocks[bi];
        fg_place_label(g, b->id);
        for (const IrInst *i = b->first; i; i = i->next) {
            if (i->op == IR_PHI) continue;
            if (ir_op_is_terminator(i->op)) {
                if (i->op == IR_BR) {
                    emit_phi_copies(g, b, i->u.br.dest);
                    char ln[64];
                    fg_branch(g, FIX_B, i->u.br.dest->id, 0, ARM64_XZR, true,
                              "b %s", label_name(g, i->u.br.dest->id, ln, sizeof ln));
                } else if (i->op == IR_CONDBR) {
                    emit_slot_load(g, ARM64_X9, g->slot[i->u.condbr.cond], true);
                    uint32_t w = 0;
                    bool ok = arm64_cmp_imm(&w, ARM64_X9, 0, false, true);
                    fg_fixed(g, ok, w, "cmp x9, #0");
                    int lfalse = fg_new_label(g);
                    char ln[64], lt[64], lf[64];
                    fg_branch(g, FIX_BCOND, lfalse, ARM64_COND_EQ, ARM64_XZR, true,
                              "b.eq %s", label_name(g, lfalse, ln, sizeof ln));
                    emit_phi_copies(g, b, i->u.condbr.t);
                    fg_branch(g, FIX_B, i->u.condbr.t->id, 0, ARM64_XZR, true,
                              "b %s", label_name(g, i->u.condbr.t->id, lt, sizeof lt));
                    fg_place_label(g, lfalse);
                    emit_phi_copies(g, b, i->u.condbr.f);
                    fg_branch(g, FIX_B, i->u.condbr.f->id, 0, ARM64_XZR, true,
                              "b %s", label_name(g, i->u.condbr.f->id, lf, sizeof lf));
                } else if (i->op == IR_RET) {
                    if (i->u.ret.val != IR_NOVAL) {
                        if (ir_val_type(f, i->u.ret.val) == IR_T_F64)
                            emit_fp_slot_load(g, ARM64_D0, g->slot[i->u.ret.val]);
                        else
                            emit_slot_load(g, ARM64_X0, g->slot[i->u.ret.val], true);
                    }
                    emit_callee_restores(g);
                    int en = arm64_epilogue(out, g->frame_bytes);
                    if (en == 0) {
                        fg_fail(g, "arm64 epilogue refused the frame size");
                        return;
                    }
                    for (int k = 0; k < en; k++) {
                        if (k == 0 && g->frame_bytes != 0)
                            fg_raw(g, out[k], "add sp, sp, #%u", g->frame_bytes);
                        else if (k == en - 1) fg_raw(g, out[k], "ret");
                        else fg_raw(g, out[k], "ldp x29, x30, [sp], #16");
                    }
                } else {
                    fg_fail(g, "arm64 core codegen cannot lower this terminator");
                }
                continue;
            }
            switch (i->op) {
                case IR_CONST:
                    emit_const(g, i);
                    break;
                case IR_ADD: case IR_SUB: case IR_MUL: case IR_SDIV: case IR_UDIV:
                case IR_SREM: case IR_UREM: case IR_AND: case IR_OR: case IR_XOR:
                case IR_SHL: case IR_LSHR: case IR_ASHR:
                    emit_binary(g, i);
                    break;
                case IR_NEG: {
                    bool i32 = i->type == IR_T_I32;
                    emit_slot_load(g, ARM64_X9, g->slot[i->u.bin.a], !i32);
                    uint32_t w = 0;
                    char r1[16], r2[16];
                    bool ok = arm64_sub_reg(&w, ARM64_X9, ARM64_XZR, ARM64_X9, !i32);
                    fg_fixed(g, ok, w, "neg %s, %s",
                             reg_name(ARM64_X9, !i32, r1, sizeof r1),
                             reg_name(ARM64_X9, !i32, r2, sizeof r2));
                    emit_slot_store(g, ARM64_X9, g->slot[i->id]);
                    break;
                }
                case IR_FADD: case IR_FSUB: case IR_FMUL: case IR_FDIV:
                    emit_fp_bin(g, i);
                    break;
                case IR_FNEG:
                    emit_fneg(g, i);
                    break;
                case IR_FCMP:
                    emit_fcmp(g, i);
                    break;
                case IR_SITOFP:
                    emit_int_to_fp(g, i, false);
                    break;
                case IR_UITOFP:
                    emit_int_to_fp(g, i, true);
                    break;
                case IR_FPTOSI:
                    emit_fp_to_int(g, i, false);
                    break;
                case IR_FPTOUI:
                    emit_fp_to_int(g, i, true);
                    break;
                case IR_ICMP:
                    emit_icmp(g, i);
                    break;
                case IR_ALLOCA: {
                    uint32_t off = g->alloca_off[i->id];
                    uint32_t w = 0;
                    bool ok = arm64_add_imm(&w, ARM64_X9, ARM64_SP, off, false, true);
                    fg_fixed(g, ok, w, "add x9, sp, #%u", off);
                    emit_slot_store(g, ARM64_X9, g->slot[i->id]);
                    break;
                }
                case IR_LOAD:
                    emit_load(g, i);
                    break;
                case IR_STORE:
                    emit_store(g, i);
                    break;
                case IR_GLOBAL:
                    emit_global(g, i, relocs, nrelocs, caprelocs);
                    break;
                case IR_GEP: {
                    emit_slot_load(g, ARM64_X9, g->slot[i->u.gep.base], true);
                    emit_slot_load(g, ARM64_X10, g->slot[i->u.gep.off], true);
                    uint32_t w = 0;
                    bool ok = arm64_add_reg(&w, ARM64_X9, ARM64_X9, ARM64_X10, true);
                    fg_fixed(g, ok, w, "add x9, x9, x10");
                    emit_slot_store(g, ARM64_X9, g->slot[i->id]);
                    break;
                }
                case IR_CALL:
                case IR_CALLI:
                    emit_call(g, i, relocs, nrelocs, caprelocs);
                    break;
                case IR_TRUNC:
                case IR_BITCAST:
                    // In the frame-slot model a narrow value is already the low
                    // bits of its 8-byte slot; copying keeps those bits.
                    emit_slot_load(g, ARM64_X9, g->slot[i->u.conv.v], true);
                    emit_slot_store(g, ARM64_X9, g->slot[i->id]);
                    break;
                default:
                    fg_fail(g, "arm64 core codegen cannot lower this IR instruction");
                    break;
            }
            if (g->failed) return;
        }
    }
}

static void append_code(Arm64Code *out, FnGen *g, PendingReloc *relocs, size_t nrelocs) {
    size_t base = out->nwords;
    if (out->nwords + g->ninsns > out->capwords) {
        out->capwords = out->nwords + g->ninsns + 64;
        out->words = (uint32_t *)realloc(out->words, out->capwords * sizeof(uint32_t));
        if (!out->words) abort();
    }
    buf_printf(&out->listing, "%s:\n", g->f->name);
    for (size_t i = 0; i < g->nitems; i++) {
        Item *it = &g->items[i];
        if (it->kind == ITEM_LABEL) {
            char lb[128];
            buf_printf(&out->listing, "  %s:\n", label_name(g, it->label_id, lb, sizeof lb));
        } else {
            out->words[out->nwords++] = it->word;
            buf_printf(&out->listing, "  %6zu: %08x  %s\n", (base + it->word_index) * 4,
                       it->word, it->text ? it->text : "");
        }
    }
    for (size_t i = 0; i < nrelocs; i++) {
        if (out->nrelocs == out->caprelocs) {
            out->caprelocs = out->caprelocs ? out->caprelocs * 2 : 16;
            out->relocs = (struct Arm64Reloc *)realloc(
                out->relocs, out->caprelocs * sizeof(*out->relocs));
            if (!out->relocs) abort();
        }
        out->relocs[out->nrelocs].word = base + relocs[i].word_index;
        out->relocs[out->nrelocs].symbol = relocs[i].symbol;
        out->relocs[out->nrelocs].kind = relocs[i].kind;
        out->nrelocs++;
    }
    if (out->nfuncs == out->capfuncs) {
        out->capfuncs = out->capfuncs ? out->capfuncs * 2 : 8;
        out->funcs = (Arm64Func *)realloc(out->funcs, out->capfuncs * sizeof(*out->funcs));
        if (!out->funcs) abort();
    }
    Arm64Func *af = &out->funcs[out->nfuncs++];
    af->name = xstrdup(g->f->name);
    af->word = base;
    af->nwords = g->ninsns;
    af->is_internal = g->f->is_internal;
}

static bool finalize_fn(FnGen *g) {
    for (size_t i = 0; i < g->nitems; i++) {
        Item *it = &g->items[i];
        if (it->kind != ITEM_INSN || it->fix == FIX_NONE) continue;
        if (it->target_label < 0 || (size_t)it->target_label >= g->nlabels ||
            g->label_pos[it->target_label] < 0) {
            fg_fail(g, "branch target label was never placed");
            return false;
        }
        int64_t off = ((int64_t)g->label_pos[it->target_label] -
                       (int64_t)it->word_index) * 4;
        uint32_t w = 0;
        bool ok = false;
        switch (it->fix) {
            case FIX_B:
                ok = arm64_b(&w, off);
                break;
            case FIX_BCOND:
                ok = arm64_b_cond(&w, (Arm64Cond)it->cond, off);
                break;
            case FIX_CBZ:
                ok = arm64_cbz(&w, it->rt, off, it->is64);
                break;
            case FIX_CBNZ:
                ok = arm64_cbnz(&w, it->rt, off, it->is64);
                break;
            default:
                break;
        }
        if (!ok) {
            fg_fail(g, "arm64 branch encoder refused a resolved offset");
            return false;
        }
        it->word = w;
    }
    return true;
}

bool arm64_emit_module(const IrModule *m, Arm64Code *out) {
    for (const IrFunc *f = m->funcs; f; f = f->next) {
        if (f->is_decl) continue;
        FnGen g;
        fg_init(&g, f);
        if (!layout_fn(&g)) {
            fg_free(&g);
            return false;
        }
        PendingReloc *relocs = NULL;
        size_t nrelocs = 0, caprelocs = 0;
        emit_function_body(&g, f, &relocs, &nrelocs, &caprelocs);
        if (!g.failed && !finalize_fn(&g)) g.failed = true;
        if (g.failed) {
            for (size_t i = 0; i < nrelocs; i++) free(relocs[i].symbol);
            free(relocs);
            fg_free(&g);
            return false;
        }
        append_code(out, &g, relocs, nrelocs);
        free(relocs);
        fg_free(&g);
    }
    return true;
}

void arm64_code_init(Arm64Code *c) {
    memset(c, 0, sizeof *c);
    buf_init(&c->listing);
}

void arm64_code_free(Arm64Code *c) {
    free(c->words);
    if (c->listing.data) free(c->listing.data);
    for (size_t i = 0; i < c->nrelocs; i++) free(c->relocs[i].symbol);
    free(c->relocs);
    for (size_t i = 0; i < c->nfuncs; i++) free(c->funcs[i].name);
    free(c->funcs);
    memset(c, 0, sizeof *c);
}
