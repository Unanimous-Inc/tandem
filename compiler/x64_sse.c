// f64 and SSE2 scalar lowering for the x86-64 own backend.
//
// Every value lives in an 8-byte frame slot (the frame-slot oracle), so each
// instruction below moves its operands through xmm0/xmm1 and writes the result
// back to its slot. The semantics are the ones the LLVM path gives doubles:
//
//   * arithmetic is IEEE-754 binary64 (addsd/subsd/mulsd/divsd); `frem` is C's
//     fmod, which LLVM lowers to a libm call too;
//   * comparisons use ucomisd's flags. Unordered results set ZF=PF=CF=1, so a
//     predicate that is false for NaN masks with setnp and one that is true for
//     NaN ORs in setp. `NaN === NaN` is false, `NaN !== NaN` is true;
//   * sitofp is cvtsi2sd; uitofp of an i64 splits at the sign bit so values
//     at or above 2^63 keep their magnitude; fptosi is cvttsd2si (out of range
//     and NaN answer the hardware's indefinite 0x8000000000000000, the value
//     clang's x86-64 sequence produces); fptoui subtracts 2^63 above the sign
//     bit and flips the sign bit back;
//   * fneg flips the sign bit in the integer domain, so -0 and NaN payloads are
//     exact and no memory constant is needed;
//   * boxing and unboxing are bitcasts (movq between the slot and an SSE
//     register); no instruction changes the bits.

#include "x64_sse.h"

#include <inttypes.h>
#include <string.h>

static void ld_xmm(X64Ctx *ctx, IrVal v, const char *xmm) {
    x64_line(ctx, "\tmovsd %" PRId64 "(%%rbp), %s", (int64_t)x64_slot(ctx, v), xmm);
}

static void st_xmm(X64Ctx *ctx, IrVal v, const char *xmm) {
    x64_line(ctx, "\tmovsd %s, %" PRId64 "(%%rbp)", xmm, (int64_t)x64_slot(ctx, v));
}

static bool emit_const(X64Ctx *ctx, const IrInst *i) {
    uint64_t bits;
    memcpy(&bits, &i->u.c.f, sizeof bits);
    x64_line(ctx, "\tmovabsq $0x%016" PRIx64 ", %%rax", bits);
    x64_store_slot(ctx, i->id, "%rax");
    return true;
}

static bool emit_arith(X64Ctx *ctx, const IrInst *i) {
    const char *insn = i->op == IR_FADD   ? "addsd"
                       : i->op == IR_FSUB ? "subsd"
                       : i->op == IR_FMUL ? "mulsd"
                       : i->op == IR_FDIV ? "divsd"
                                          : NULL;
    ld_xmm(ctx, i->u.bin.a, "%xmm0");
    ld_xmm(ctx, i->u.bin.b, "%xmm1");
    if (insn) {
        x64_line(ctx, "\t%s %%xmm1, %%xmm0", insn);
    } else {
        x64_line(ctx, "\tcall fmod");
    }
    st_xmm(ctx, i->id, "%xmm0");
    return true;
}

static bool emit_fneg(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.bin.a, "%rax");
    x64_line(ctx, "\tmovabsq $0x8000000000000000, %%rcx");
    x64_line(ctx, "\txorq %%rcx, %%rax");
    x64_store_slot(ctx, i->id, "%rax");
    return true;
}

// ucomisd a, b sets ZF when equal (and when unordered), CF on less-than (and
// unordered), PF on unordered. Each predicate below is the exact flag
// combination LLVM's fcmp defines, with the NaN case handled explicitly.
static bool emit_fcmp(X64Ctx *ctx, const IrInst *i) {
    ld_xmm(ctx, i->u.cmp.a, "%xmm0");
    ld_xmm(ctx, i->u.cmp.b, "%xmm1");
    x64_line(ctx, "\tucomisd %%xmm1, %%xmm0");
    switch (i->u.cmp.pred) {
        case IR_FCMP_OEQ:
            x64_line(ctx, "\tsete %%al");
            x64_line(ctx, "\tsetnp %%cl");
            x64_line(ctx, "\tandb %%cl, %%al");
            break;
        case IR_FCMP_ONE:
            x64_line(ctx, "\tsetne %%al");
            x64_line(ctx, "\tsetnp %%cl");
            x64_line(ctx, "\tandb %%cl, %%al");
            break;
        case IR_FCMP_OLT:
            x64_line(ctx, "\tsetb %%al");
            x64_line(ctx, "\tsetnp %%cl");
            x64_line(ctx, "\tandb %%cl, %%al");
            break;
        case IR_FCMP_OLE:
            x64_line(ctx, "\tsetbe %%al");
            x64_line(ctx, "\tsetnp %%cl");
            x64_line(ctx, "\tandb %%cl, %%al");
            break;
        case IR_FCMP_OGT:
            x64_line(ctx, "\tseta %%al");
            break;
        case IR_FCMP_OGE:
            x64_line(ctx, "\tsetae %%al");
            break;
        case IR_FCMP_UEQ:
            x64_line(ctx, "\tsete %%al");
            break;
        case IR_FCMP_UNE:
            x64_line(ctx, "\tsetne %%al");
            x64_line(ctx, "\tsetp %%cl");
            x64_line(ctx, "\torb %%cl, %%al");
            break;
        case IR_FCMP_ULT:
            x64_line(ctx, "\tsetb %%al");
            break;
        case IR_FCMP_ULE:
            x64_line(ctx, "\tsetbe %%al");
            break;
        case IR_FCMP_UGT:
            x64_line(ctx, "\tseta %%al");
            x64_line(ctx, "\tsetp %%cl");
            x64_line(ctx, "\torb %%cl, %%al");
            break;
        case IR_FCMP_UGE:
            x64_line(ctx, "\tsetae %%al");
            x64_line(ctx, "\tsetp %%cl");
            x64_line(ctx, "\torb %%cl, %%al");
            break;
        case IR_FCMP_ORD:
            x64_line(ctx, "\tsetnp %%al");
            break;
        case IR_FCMP_UNO:
            x64_line(ctx, "\tsetp %%al");
            break;
        default:
            return false;
    }
    x64_line(ctx, "\tmovzbq %%al, %%rax");
    x64_store_slot(ctx, i->id, "%rax");
    return true;
}

// Load the integer conversion source into rax, zero- or sign-extended from its
// IR width, so cvtsi2sdq sees the value the IR means.
static bool load_int_for_si_fp(X64Ctx *ctx, IrType t, IrVal v, bool sign) {
    int64_t off = x64_slot(ctx, v);
    switch (t) {
        case IR_T_I1:
            x64_line(ctx, "\tmovzbq %" PRId64 "(%%rbp), %%rax", off);
            return true;
        case IR_T_I8:
            x64_line(ctx, sign ? "\tmovsbq %" PRId64 "(%%rbp), %%rax"
                               : "\tmovzbq %" PRId64 "(%%rbp), %%rax", off);
            return true;
        case IR_T_I16:
            x64_line(ctx, sign ? "\tmovswq %" PRId64 "(%%rbp), %%rax"
                               : "\tmovzwq %" PRId64 "(%%rbp), %%rax", off);
            return true;
        case IR_T_I32:
            x64_line(ctx, sign ? "\tmovslq %" PRId64 "(%%rbp), %%rax"
                               : "\tmovl %" PRId64 "(%%rbp), %%eax", off);
            return true;
        case IR_T_I64:
            x64_load_slot(ctx, v, "%rax");
            return true;
        default:
            return false;
    }
}

static bool emit_sitofp(X64Ctx *ctx, const IrInst *i) {
    IrType from = ir_val_type(ctx->fn, i->u.conv.v);
    if (!load_int_for_si_fp(ctx, from, i->u.conv.v, true)) return false;
    x64_line(ctx, "\tcvtsi2sdq %%rax, %%xmm0");
    st_xmm(ctx, i->id, "%xmm0");
    return true;
}

// unsigned i64 -> f64: values below 2^63 convert directly; at or above it the
// sign bit is cleared for conversion and the result doubled, rounding once at
// the conversion like LLVM's own split (x>>1 | x&1, then doubled).
static void emit_uitofp64(X64Ctx *ctx, IrVal v) {
    int big = x64_new_label(ctx), done = x64_new_label(ctx);
    x64_load_slot(ctx, v, "%rax");
    x64_line(ctx, "\ttestq %%rax, %%rax");
    x64_line(ctx, "\tjs .Lx86_%d", big);
    x64_line(ctx, "\tcvtsi2sdq %%rax, %%xmm0");
    x64_line(ctx, "\tjmp .Lx86_%d", done);
    x64_line(ctx, ".Lx86_%d:", big);
    x64_line(ctx, "\tmovq %%rax, %%rcx");
    x64_line(ctx, "\tshrq $1, %%rcx");
    x64_line(ctx, "\tandq $1, %%rax");
    x64_line(ctx, "\torq %%rcx, %%rax");
    x64_line(ctx, "\tcvtsi2sdq %%rax, %%xmm0");
    x64_line(ctx, "\taddsd %%xmm0, %%xmm0");
    x64_line(ctx, ".Lx86_%d:", done);
}

static bool emit_uitofp(X64Ctx *ctx, const IrInst *i) {
    IrType from = ir_val_type(ctx->fn, i->u.conv.v);
    if (from == IR_T_I64) {
        emit_uitofp64(ctx, i->u.conv.v);
        st_xmm(ctx, i->id, "%xmm0");
        return true;
    }
    if (!load_int_for_si_fp(ctx, from, i->u.conv.v, false)) return false;
    x64_line(ctx, "\tcvtsi2sdq %%rax, %%xmm0");
    st_xmm(ctx, i->id, "%xmm0");
    return true;
}

static bool emit_fptosi(X64Ctx *ctx, const IrInst *i) {
    ld_xmm(ctx, i->u.conv.v, "%xmm0");
    switch (i->type) {
        case IR_T_I64:
            x64_line(ctx, "\tcvttsd2siq %%xmm0, %%rax");
            break;
        case IR_T_I32:
            x64_line(ctx, "\tcvttsd2sil %%xmm0, %%eax");
            x64_line(ctx, "\tmovslq %%eax, %%rax");
            break;
        case IR_T_I16:
            x64_line(ctx, "\tcvttsd2sil %%xmm0, %%eax");
            x64_line(ctx, "\tmovswl %%ax, %%eax");
            x64_line(ctx, "\tmovslq %%eax, %%rax");
            break;
        case IR_T_I8:
            x64_line(ctx, "\tcvttsd2sil %%xmm0, %%eax");
            x64_line(ctx, "\tmovsbl %%al, %%eax");
            x64_line(ctx, "\tmovslq %%eax, %%rax");
            break;
        case IR_T_I1:
            x64_line(ctx, "\tcvttsd2siq %%xmm0, %%rax");
            x64_line(ctx, "\tandq $1, %%rax");
            break;
        default:
            return false;
    }
    x64_store_slot(ctx, i->id, "%rax");
    return true;
}

// unsigned f64 -> i64: below 2^63 cvttsd2si is exact; at or above it the value
// is shifted down by 2^63, converted and the sign bit put back.
static void emit_fptoui64(X64Ctx *ctx, IrVal v) {
    int big = x64_new_label(ctx), done = x64_new_label(ctx);
    ld_xmm(ctx, v, "%xmm0");
    x64_line(ctx, "\tmovabsq $0x43E0000000000000, %%rax");
    x64_line(ctx, "\tmovq %%rax, %%xmm1");
    x64_line(ctx, "\tucomisd %%xmm1, %%xmm0");
    x64_line(ctx, "\tjae .Lx86_%d", big);
    x64_line(ctx, "\tcvttsd2siq %%xmm0, %%rax");
    x64_line(ctx, "\tjmp .Lx86_%d", done);
    x64_line(ctx, ".Lx86_%d:", big);
    x64_line(ctx, "\tsubsd %%xmm1, %%xmm0");
    x64_line(ctx, "\tcvttsd2siq %%xmm0, %%rax");
    x64_line(ctx, "\tmovabsq $0x8000000000000000, %%rcx");
    x64_line(ctx, "\txorq %%rcx, %%rax");
    x64_line(ctx, ".Lx86_%d:", done);
}

static bool emit_fptoui(X64Ctx *ctx, const IrInst *i) {
    emit_fptoui64(ctx, i->u.conv.v);
    switch (i->type) {
        case IR_T_I64:
            break;
        case IR_T_I32:
            x64_line(ctx, "\tmovl %%eax, %%eax");
            break;
        case IR_T_I16:
            x64_line(ctx, "\tmovzwq %%ax, %%rax");
            break;
        case IR_T_I8:
            x64_line(ctx, "\tmovzbq %%al, %%rax");
            break;
        case IR_T_I1:
            x64_line(ctx, "\tandq $1, %%rax");
            break;
        default:
            return false;
    }
    x64_store_slot(ctx, i->id, "%rax");
    return true;
}

static bool emit_bitcast(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.conv.v, "%rax");
    x64_store_slot(ctx, i->id, "%rax");
    return true;
}

static bool emit_load_f64(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.load.ptr, "%rax");
    x64_line(ctx, "\tmovsd (%%rax), %%xmm0");
    st_xmm(ctx, i->id, "%xmm0");
    return true;
}

static bool emit_store_f64(X64Ctx *ctx, const IrInst *i) {
    if (ir_val_type(ctx->fn, i->u.store.val) != IR_T_F64) return false;
    ld_xmm(ctx, i->u.store.val, "%xmm0");
    x64_load_slot(ctx, i->u.store.ptr, "%rax");
    x64_line(ctx, "\tmovsd %%xmm0, (%%rax)");
    return true;
}

bool x64_sse_emit(X64Ctx *ctx, const IrInst *i) {
    switch (i->op) {
        case IR_CONST:
            return i->type == IR_T_F64 && emit_const(ctx, i);
        case IR_FADD:
        case IR_FSUB:
        case IR_FMUL:
        case IR_FDIV:
        case IR_FREM:
            return emit_arith(ctx, i);
        case IR_FNEG:
            return emit_fneg(ctx, i);
        case IR_FCMP:
            return emit_fcmp(ctx, i);
        case IR_SITOFP:
            return i->type == IR_T_F64 && emit_sitofp(ctx, i);
        case IR_UITOFP:
            return i->type == IR_T_F64 && emit_uitofp(ctx, i);
        case IR_FPTOSI:
            return emit_fptosi(ctx, i);
        case IR_FPTOUI:
            return emit_fptoui(ctx, i);
        case IR_BITCAST:
            return emit_bitcast(ctx, i);
        case IR_LOAD:
            return i->type == IR_T_F64 && emit_load_f64(ctx, i);
        case IR_STORE:
            return emit_store_f64(ctx, i);
        default:
            return false;
    }
}

void x64_sse_load_arg(X64Ctx *ctx, IrVal v, int n) {
    char reg[8];
    if (n < 0 || n > 7) return;
    snprintf(reg, sizeof reg, "%%xmm%d", n);
    ld_xmm(ctx, v, reg);
}

void x64_sse_store_result(X64Ctx *ctx, IrVal dst) {
    st_xmm(ctx, dst, "%xmm0");
}
