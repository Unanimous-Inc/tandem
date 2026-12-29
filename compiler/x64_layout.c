// Tagged value representation and aggregate layout lowering for the own
// x86-64 backend. See compiler/x64_layout.h.

#include "x64_layout.h"

#include <stdio.h>
#include <string.h>

// ---- layout arithmetic ----------------------------------------------------

size_t x64_layout_align_up(size_t size, size_t align) {
    return tdm_align_up(size, align);
}

size_t x64_layout_field_offset(size_t field_index) {
    return tdm_field_offset(field_index);
}

size_t x64_layout_inst_bytes(size_t nfields) {
    return tdm_inst_bytes(nfields);
}

size_t x64_layout_elem_offset(size_t index) {
    return tdm_elem_offset(index);
}

size_t x64_layout_tuple_bytes(size_t n) {
    return tdm_tuple_bytes(n);
}

size_t x64_layout_array_packed_bytes(size_t cap) {
    return tdm_array_packed_bytes(cap);
}

size_t x64_layout_str_bytes(size_t len) {
    return tdm_str_bytes(len);
}

// ---- intrinsic names ------------------------------------------------------

typedef struct {
    const char *name;
    uint32_t nargs;
} IntrSig;

static const IntrSig INTRINSICS[] = {
    {X64_INTR_BOX_F64, 1},
    {X64_INTR_UNBOX_F64, 1},
    {X64_INTR_BOX_INT, 1},
    {X64_INTR_IS_NUM, 1},
    {X64_INTR_IS_DOUBLE, 1},
    {X64_INTR_IS_INT, 1},
    {X64_INTR_TAG_OF, 1},
    {X64_INTR_TAG_PTR, 1},
    {X64_INTR_UNTAG_PTR, 1},
    {X64_INTR_FIELD_PTR, 2},
    {X64_INTR_ELEM_PTR, 2},
    {X64_INTR_INST_BYTES, 1},
    {X64_INTR_TUPLE_BYTES, 1},
    {X64_INTR_ARRAY_PACKED_BYTES, 1},
    {X64_INTR_STR_BYTES, 1},
};

static int intrinsic_index(const char *name, uint32_t nargs) {
    for (size_t k = 0; k < sizeof INTRINSICS / sizeof INTRINSICS[0]; k++) {
        if (strcmp(INTRINSICS[k].name, name) == 0 &&
            INTRINSICS[k].nargs == nargs)
            return (int)k;
    }
    return -1;
}

bool x64_layout_intrinsic_sig(const char *name, uint32_t nargs) {
    return name && intrinsic_index(name, nargs) >= 0;
}

// ---- assembly emission ----------------------------------------------------

static void store_result(X64Ctx *ctx, const IrInst *i) {
    if (i->id != IR_NOVAL) x64_store_slot(ctx, i->id, "%rax");
}

// A local label unique in the assembly file: x64.c's labels carry the
// function's name because label_seq restarts for every function.
static void layout_label(X64Ctx *ctx, int n, char *buf, size_t cap) {
    const char *name = (ctx->fn && ctx->fn->name) ? ctx->fn->name : "fn";
    char clean[64];
    size_t j = 0;
    for (size_t k = 0; name[k] && j + 1 < sizeof clean; k++) {
        char c = name[k];
        clean[j++] = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '_')
                         ? c
                         : '_';
    }
    clean[j] = 0;
    snprintf(buf, cap, ".Lx64_layout_%s_%d", clean, n);
}

// movabsq for a full 64-bit constant. A 32-bit value uses movq so the
// listing stays readable.
static void load_const(X64Ctx *ctx, const char *reg, uint64_t v) {
    int64_t sv = (int64_t)v;
    if (sv >= -2147483648LL && sv <= 2147483647LL)
        x64_line(ctx, "\tmovq $%lld, %s", (long long)sv, reg);
    else
        x64_line(ctx, "\tmovabsq $%llu, %s", (unsigned long long)v, reg);
}

static void emit_is_num(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\tshrq $48, %%rax");
    load_const(ctx, "%rcx", (uint64_t)TAG_BIAS);
    x64_line(ctx, "\taddq %%rcx, %%rax");
    x64_line(ctx, "\tcmpq $3, %%rax");
    x64_line(ctx, "\tseta %%al");
    x64_line(ctx, "\tmovzbq %%al, %%rax");
    store_result(ctx, i);
}

static void emit_is_double(X64Ctx *ctx, const IrInst *i) {
    char l_end[128], l_true[128];
    layout_label(ctx, x64_new_label(ctx), l_end, sizeof l_end);
    layout_label(ctx, x64_new_label(ctx), l_true, sizeof l_true);
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\tshrq $48, %%rax");
    x64_line(ctx, "\tcmpq $%d, %%rax", (int)(TAG_IMM >> 48));
    x64_line(ctx, "\tjb %s", l_true);
    x64_line(ctx, "\tcmpq $%d, %%rax", (int)(TAG_INT >> 48));
    x64_line(ctx, "\tja %s", l_true);
    x64_line(ctx, "\txorl %%eax, %%eax");
    x64_line(ctx, "\tjmp %s", l_end);
    x64_line(ctx, "%s:", l_true);
    x64_line(ctx, "\tmovl $1, %%eax");
    x64_line(ctx, "%s:", l_end);
    store_result(ctx, i);
}

static void emit_is_int(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\tshrq $48, %%rax");
    x64_line(ctx, "\tcmpq $%d, %%rax", (int)(TAG_INT >> 48));
    x64_line(ctx, "\tsete %%al");
    x64_line(ctx, "\tmovzbq %%al, %%rax");
    store_result(ctx, i);
}

static void emit_tag_of(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\tshrq $48, %%rax");
    store_result(ctx, i);
}

static void emit_tag_ptr(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    load_const(ctx, "%rcx", MASK48);
    x64_line(ctx, "\tandq %%rcx, %%rax");
    load_const(ctx, "%rcx", TAG_PTR);
    x64_line(ctx, "\torq %%rcx, %%rax");
    store_result(ctx, i);
}

static void emit_untag_ptr(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    load_const(ctx, "%rcx", MASK48);
    x64_line(ctx, "\tandq %%rcx, %%rax");
    store_result(ctx, i);
}

static void emit_box_int(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    load_const(ctx, "%rcx", MASK48);
    x64_line(ctx, "\tandq %%rcx, %%rax");
    load_const(ctx, "%rcx", TAG_INT);
    x64_line(ctx, "\torq %%rcx, %%rax");
    store_result(ctx, i);
}

// A double is already its own Value bits unless it is a NaN, and a NaN whose
// top 16 bits land in the tag run would be read as an immediate, pointer or
// integer. Every NaN is canonicalised to CANON_NAN, the way the runtime's
// from_double does.
static void emit_box_f64(X64Ctx *ctx, const IrInst *i) {
    char l_nan[128], l_done[128];
    layout_label(ctx, x64_new_label(ctx), l_nan, sizeof l_nan);
    layout_label(ctx, x64_new_label(ctx), l_done, sizeof l_done);
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\tmovq %%rax, %%xmm0");
    x64_line(ctx, "\tucomisd %%xmm0, %%xmm0");
    x64_line(ctx, "\tjp %s", l_nan);
    x64_line(ctx, "\tjmp %s", l_done);
    x64_line(ctx, "%s:", l_nan);
    load_const(ctx, "%rax", CANON_NAN);
    x64_line(ctx, "%s:", l_done);
    store_result(ctx, i);
}

// A Value read as a double: an integer tag converts its 48-bit payload, any
// other value is its own double bits (NaNs are already canonical).
static void emit_unbox_f64(X64Ctx *ctx, const IrInst *i) {
    char l_done[128];
    layout_label(ctx, x64_new_label(ctx), l_done, sizeof l_done);
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\tmovq %%rax, %%rcx");
    x64_line(ctx, "\tshrq $48, %%rcx");
    x64_line(ctx, "\tcmpq $%d, %%rcx", (int)(TAG_INT >> 48));
    x64_line(ctx, "\tjne %s", l_done);
    x64_line(ctx, "\tshlq $16, %%rax");
    x64_line(ctx, "\tsarq $16, %%rax");
    x64_line(ctx, "\tcvtsi2sdq %%rax, %%xmm0");
    x64_line(ctx, "\tmovq %%xmm0, %%rax");
    x64_line(ctx, "%s:", l_done);
    store_result(ctx, i);
}

static void emit_field_ptr(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_load_slot(ctx, i->u.call.args[1], "%rcx");
    x64_line(ctx, "\tleaq %u(%%rax,%%rcx,8), %%rax", (unsigned)OFF_INST_FIELDS);
    store_result(ctx, i);
}

static void emit_elem_ptr(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_load_slot(ctx, i->u.call.args[1], "%rcx");
    x64_line(ctx, "\tleaq (%%rax,%%rcx,8), %%rax");
    store_result(ctx, i);
}

static void emit_inst_bytes(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\tshlq $3, %%rax");
    x64_line(ctx, "\taddq $%u, %%rax", (unsigned)OFF_INST_FIELDS);
    store_result(ctx, i);
}

static void emit_tuple_bytes(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\tshlq $3, %%rax");
    store_result(ctx, i);
}

static void emit_array_packed_bytes(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\tshlq $3, %%rax");
    x64_line(ctx, "\taddq $%u, %%rax", (unsigned)ARR_HEADER_BYTES);
    store_result(ctx, i);
}

static void emit_str_bytes(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\taddq $%u, %%rax", (unsigned)(STR_HEADER_BYTES + 8));
    x64_line(ctx, "\tandq $-8, %%rax");
    store_result(ctx, i);
}

bool x64_layout_emit(X64Ctx *ctx, const IrInst *i) {
    if (!i || i->op != IR_CALL) return false;
    const char *name = i->u.call.callee;
    if (!name || strncmp(name, "__tdm_", 6) != 0) return false;
    int which = intrinsic_index(name, i->u.call.nargs);
    if (which < 0) return false;
    switch (which) {
        case 0: emit_box_f64(ctx, i); break;
        case 1: emit_unbox_f64(ctx, i); break;
        case 2: emit_box_int(ctx, i); break;
        case 3: emit_is_num(ctx, i); break;
        case 4: emit_is_double(ctx, i); break;
        case 5: emit_is_int(ctx, i); break;
        case 6: emit_tag_of(ctx, i); break;
        case 7: emit_tag_ptr(ctx, i); break;
        case 8: emit_untag_ptr(ctx, i); break;
        case 9: emit_field_ptr(ctx, i); break;
        case 10: emit_elem_ptr(ctx, i); break;
        case 11: emit_inst_bytes(ctx, i); break;
        case 12: emit_tuple_bytes(ctx, i); break;
        case 13: emit_array_packed_bytes(ctx, i); break;
        case 14: emit_str_bytes(ctx, i); break;
        default: return false;
    }
    return true;
}
