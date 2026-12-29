// Emits the x86-64 functions that exercise compiler/x64_layout.c's
// intrinsics, one wrapper per intrinsic, so tests/layout-tests.sh can link
// the emitted assembly into tests/layout_test.c and run the real machine code
// against the runtime's own value helpers.
//
// The wrappers use the frame-slot convention x64.c gives every IR value: each
// operand and the result lives in an 8-byte slot at a negative offset from
// %rbp. x64_line/x64_load_slot/x64_store_slot are the backend's own helpers;
// here they write into the assembly file instead of into a compile buffer.

#include "x64.h"
#include "x64_layout.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static FILE *out;

void x64_line(X64Ctx *ctx, const char *fmt, ...) {
    (void)ctx;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(out, fmt, ap);
    va_end(ap);
    fputc('\n', out);
}

int64_t x64_slot(const X64Ctx *ctx, IrVal v) {
    if (v == IR_NOVAL || v >= ctx->nslots) return 0;
    return ctx->slot[v];
}

void x64_load_slot(X64Ctx *ctx, IrVal v, const char *reg) {
    fprintf(out, "\tmovq %lld(%%rbp), %s\n", (long long)x64_slot(ctx, v), reg);
}

void x64_store_slot(X64Ctx *ctx, IrVal v, const char *reg) {
    fprintf(out, "\tmovq %s, %lld(%%rbp)\n", reg, (long long)x64_slot(ctx, v));
}

int x64_new_label(X64Ctx *ctx) { return ctx->label_seq++; }

typedef struct {
    const char *cname;
    const char *intr;
    int nargs;
    int a0_f64;   // first argument arrives in %xmm0
    int ret_f64;  // result is returned in %xmm0
} Wrapper;

static const Wrapper WRAPPERS[] = {
    {"gen_box_f64", X64_INTR_BOX_F64, 1, 1, 0},
    {"gen_unbox_f64", X64_INTR_UNBOX_F64, 1, 0, 1},
    {"gen_box_int", X64_INTR_BOX_INT, 1, 0, 0},
    {"gen_is_num", X64_INTR_IS_NUM, 1, 0, 0},
    {"gen_is_double", X64_INTR_IS_DOUBLE, 1, 0, 0},
    {"gen_is_int", X64_INTR_IS_INT, 1, 0, 0},
    {"gen_tag_of", X64_INTR_TAG_OF, 1, 0, 0},
    {"gen_tag_ptr", X64_INTR_TAG_PTR, 1, 0, 0},
    {"gen_untag_ptr", X64_INTR_UNTAG_PTR, 1, 0, 0},
    {"gen_field_ptr", X64_INTR_FIELD_PTR, 2, 0, 0},
    {"gen_elem_ptr", X64_INTR_ELEM_PTR, 2, 0, 0},
    {"gen_inst_bytes", X64_INTR_INST_BYTES, 1, 0, 0},
    {"gen_tuple_bytes", X64_INTR_TUPLE_BYTES, 1, 0, 0},
    {"gen_array_packed_bytes", X64_INTR_ARRAY_PACKED_BYTES, 1, 0, 0},
    {"gen_str_bytes", X64_INTR_STR_BYTES, 1, 0, 0},
};

int main(void) {
    out = stdout;
    x64_line(NULL, "\t.text");

    for (size_t w = 0; w < sizeof WRAPPERS / sizeof WRAPPERS[0]; w++) {
        const Wrapper *wr = &WRAPPERS[w];
        x64_line(NULL, "\t.globl %s", wr->cname);
        x64_line(NULL, "\t.type %s, @function", wr->cname);
        x64_line(NULL, "%s:", wr->cname);
        x64_line(NULL, "\tpushq %%rbp");
        x64_line(NULL, "\tmovq %%rsp, %%rbp");
        x64_line(NULL, "\tsubq $32, %%rsp");
        if (wr->nargs == 1) {
            if (wr->a0_f64)
                x64_line(NULL, "\tmovq %%xmm0, -8(%%rbp)");
            else
                x64_line(NULL, "\tmovq %%rdi, -8(%%rbp)");
        } else {
            x64_line(NULL, "\tmovq %%rdi, -8(%%rbp)");
            x64_line(NULL, "\tmovq %%rsi, -16(%%rbp)");
        }

        IrVal args[2] = {10, 11};
        IrInst inst;
        memset(&inst, 0, sizeof inst);
        inst.op = IR_CALL;
        inst.type = wr->ret_f64 ? IR_T_F64 : IR_T_I64;
        inst.id = 1;
        inst.u.call.callee = wr->intr;
        inst.u.call.args = args;
        inst.u.call.nargs = (uint32_t)wr->nargs;

        IrFunc fn;
        memset(&fn, 0, sizeof fn);
        fn.name = wr->cname;

        X64Ctx ctx;
        memset(&ctx, 0, sizeof ctx);
        ctx.fn = &fn;
        int64_t slots[16];
        memset(slots, 0, sizeof slots);
        slots[1] = -24;
        slots[10] = -8;
        slots[11] = -16;
        ctx.slot = slots;
        ctx.nslots = 16;
        ctx.label_seq = 0;

        if (!x64_layout_emit(&ctx, &inst)) {
            fprintf(stderr, "x64_layout_emit refused %s\n", wr->cname);
            return 1;
        }

        if (wr->ret_f64)
            x64_line(NULL, "\tmovq -24(%%rbp), %%xmm0");
        else
            x64_line(NULL, "\tmovq -24(%%rbp), %%rax");
        x64_line(NULL, "\tleave");
        x64_line(NULL, "\tret");
    }
    x64_line(NULL, "\t.section .note.GNU-stack,\"\",@progbits");
    return 0;
}
