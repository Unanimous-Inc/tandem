// Test generator for compiler/x64_coro.c: checks the lowering text and writes
// an assembly file that the runner executes. The test harness supplies the
// x64.c context helpers so this unit compiles and is exercised on its own.

#include "x64.h"

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- minimal Buf / X64Ctx helpers ---------------------------------------

void buf_init(Buf *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_add(Buf *b, const char *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 256;
        while (cap < b->len + n + 1) cap *= 2;
        b->data = realloc(b->data, cap);
        assert(b->data);
        b->cap = cap;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

void buf_str(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }

void buf_vprintf(Buf *b, const char *fmt, va_list ap) {
    char tmp[1024];
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    buf_str(b, tmp);
}

void x64_line(X64Ctx *ctx, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(ctx->out, fmt, ap);
    va_end(ap);
    buf_str(ctx->out, "\n");
}

int64_t x64_slot(const X64Ctx *ctx, IrVal v) {
    if (v == IR_NOVAL || v >= ctx->nslots) return 0;
    return ctx->slot[v];
}

void x64_load_slot(X64Ctx *ctx, IrVal v, const char *reg) {
    x64_line(ctx, "\tmovq %lld(%%rbp), %s", (long long)x64_slot(ctx, v), reg);
}

void x64_store_slot(X64Ctx *ctx, IrVal v, const char *reg) {
    x64_line(ctx, "\tmovq %s, %lld(%%rbp)", reg, (long long)x64_slot(ctx, v));
}

int x64_new_label(X64Ctx *ctx) { return ctx->label_seq++; }

IrType ir_val_type(const IrFunc *f, IrVal v) {
    return (f && v < f->nvalues) ? f->values[v].type : IR_T_I64;
}

// ---- fake IR -------------------------------------------------------------

typedef struct {
    Buf out;
    IrFunc fn;
    IrValInfo vals[16];
    IrSig sig;
    IrType ptypes[16];
    IrVal args[16];
    IrInst inst;
    X64Ctx ctx;
} Snippet;

static void snippet_init(Snippet *s, const char *callee, IrType ret, uint32_t nargs,
                         const IrType *ptypes, IrVal result_id) {
    memset(s, 0, sizeof *s);
    s->fn.name = "test";
    s->fn.nvalues = result_id + 1;
    s->fn.values = s->vals;
    for (uint32_t k = 0; k < nargs; k++) s->vals[k].type = ptypes[k];
    s->vals[result_id].type = ret;
    for (uint32_t k = 0; k < nargs; k++) s->args[k] = k;
    s->sig.ret = ret;
    s->sig.params = s->ptypes;
    s->sig.nparams = nargs;
    for (uint32_t k = 0; k < nargs; k++) s->ptypes[k] = ptypes[k];
    s->inst.op = IR_CALL;
    s->inst.type = ret;
    s->inst.id = result_id;
    s->inst.u.call.callee = callee;
    s->inst.u.call.sig = &s->sig;
    s->inst.u.call.args = s->args;
    s->inst.u.call.nargs = nargs;
    s->ctx.fn = &s->fn;
    s->ctx.out = &s->out;
    s->ctx.nslots = result_id + 1;
    s->ctx.slot = calloc(s->ctx.nslots, sizeof(int64_t));
    for (uint32_t v = 0; v < s->ctx.nslots; v++)
        s->ctx.slot[v] = -(int64_t)(v + 1) * 8;
}

static void expect_contains(const char *hay, const char *needle) {
    if (!strstr(hay, needle)) {
        fprintf(stderr, "x64-coro: missing %s in:\n%s\n", needle, hay);
        exit(1);
    }
}

static void expect_not_contains(const char *hay, const char *needle) {
    if (strstr(hay, needle)) {
        fprintf(stderr, "x64-coro: unexpected %s in:\n%s\n", needle, hay);
        exit(1);
    }
}

// ---- assertions on the lowering ------------------------------------------

static void check_calls(void) {
    IrType i64[6] = {IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64};
    Snippet s;

    snippet_init(&s, "tandem_yield", IR_T_I64, 1, i64, 1);
    assert(x64_coro_emit(&s.ctx, &s.inst));
    expect_contains(s.out.data, "call tandem_yield");
    expect_contains(s.out.data, "movq -8(%rbp), %rdi");
    expect_contains(s.out.data, "movq %rax, -16(%rbp)");
    expect_not_contains(s.out.data, "subq $");

    snippet_init(&s, "tandem_await", IR_T_I64, 3, i64, 3);
    assert(x64_coro_emit(&s.ctx, &s.inst));
    expect_contains(s.out.data, "call tandem_await");
    expect_contains(s.out.data, "movq -24(%rbp), %rdx");
    expect_contains(s.out.data, "movq %rax, -32(%rbp)");

    snippet_init(&s, "tandem_coro_newm", IR_T_I64, 9, i64, 9);
    assert(x64_coro_emit(&s.ctx, &s.inst));
    expect_contains(s.out.data, "call tandem_coro_newm");
    expect_contains(s.out.data, "subq $32, %rsp"); // 3 stack args + 8 pad
    expect_contains(s.out.data, "movq %rax, 0(%rsp)");
    expect_contains(s.out.data, "movq %rax, 16(%rsp)");
    expect_contains(s.out.data, "addq $32, %rsp");

    snippet_init(&s, "tandem_coro_done", IR_T_I1, 1, i64, 1);
    assert(x64_coro_emit(&s.ctx, &s.inst));
    expect_contains(s.out.data, "movzbq %al, %rax");
    expect_contains(s.out.data, "call tandem_coro_done");

    // A call outside the coroutine surface is left to the generic lowering.
    snippet_init(&s, "tandem_str_length", IR_T_I64, 1, i64, 1);
    assert(!x64_coro_emit(&s.ctx, &s.inst));
}

static void check_frames(void) {
    IrType ptr2[2] = {IR_T_PTR, IR_T_PTR};
    IrType ptr1[1] = {IR_T_PTR};
    Snippet s;

    snippet_init(&s, "tandem_frame_push", IR_T_VOID, 2, ptr2, 2);
    assert(x64_coro_emit(&s.ctx, &s.inst));
    expect_contains(s.out.data, "tandem_here_file(%rip)");
    expect_contains(s.out.data, "tandem_here_line(%rip)");
    expect_contains(s.out.data, "tandem_here_col(%rip)");
    expect_contains(s.out.data, "movq %rax, tandem_frame_top(%rip)");

    snippet_init(&s, "tandem_frame_pop", IR_T_VOID, 1, ptr1, 1);
    assert(x64_coro_emit(&s.ctx, &s.inst));
    expect_contains(s.out.data, "tandem_frame_pop_mismatch");
    expect_contains(s.out.data, "movq %rcx, tandem_frame_top(%rip)");
}

// ---- assembly that proves frame slots survive a suspension ---------------

static void append_call_asm(Buf *out, const char *callee, IrType ret, uint32_t nargs,
                            const IrType *ptypes, const int64_t *slots) {
    Snippet s;
    snippet_init(&s, callee, ret, nargs, ptypes, nargs);
    for (uint32_t v = 0; v < s.ctx.nslots; v++) s.ctx.slot[v] = slots[v];
    if (!x64_coro_emit(&s.ctx, &s.inst)) {
        fprintf(stderr, "x64-coro: lowering failed for %s\n", callee);
        exit(1);
    }
    buf_add(out, s.out.data, s.out.len);
}

static void write_exec_asm(const char *path) {
    Buf asm_text;
    buf_init(&asm_text);
    buf_str(&asm_text,
            ".text\n"
            ".globl coro_step\n"
            ".type coro_step, @function\n"
            "coro_step:\n"
            "\tpushq %rbp\n"
            "\tmovq %rsp, %rbp\n"
            "\tsubq $80, %rsp\n"
            "\tmovq $41, -8(%rbp)\n"
            "\tmovq -8(%rbp), %rax\n"
            "\tmovq %rax, -16(%rbp)\n"
            "\tleaq .Lframe_name(%rip), %rax\n"
            "\tmovq %rax, -32(%rbp)\n"
            "\tleaq -80(%rbp), %rax\n"
            "\tmovq %rax, -40(%rbp)\n"
            "\tmovq %rax, coro_frame_ptr(%rip)\n");

    IrType ptrs[2] = {IR_T_PTR, IR_T_PTR};
    const int64_t push_slots[3] = {-40, -32, -48};
    append_call_asm(&asm_text, "tandem_frame_push", IR_T_VOID, 2, ptrs, push_slots);

    IrType one[1] = {IR_T_I64};
    const int64_t yield_slots[2] = {-16, -24};
    append_call_asm(&asm_text, "tandem_yield", IR_T_I64, 1, one, yield_slots);

    buf_str(&asm_text,
            "\tmovq tandem_frame_top(%rip), %rax\n"
            "\tmovq %rax, frame_seen_resume(%rip)\n");

    IrType ptr1[1] = {IR_T_PTR};
    const int64_t pop_slots[2] = {-40, -48};
    append_call_asm(&asm_text, "tandem_frame_pop", IR_T_VOID, 1, ptr1, pop_slots);

    buf_str(&asm_text,
            "\tmovq tandem_frame_top(%rip), %rax\n"
            "\tmovq %rax, frame_after_pop(%rip)\n"
            "\tmovq -24(%rbp), %rax\n"
            "\tmovq %rax, resume_seen(%rip)\n"
            "\tmovq -8(%rbp), %rax\n"
            "\taddq $1, %rax\n"
            "\tmovq %rax, coro_result(%rip)\n"
            "\tmovq %rbp, %rsp\n"
            "\tpopq %rbp\n"
            "\tret\n"
            "\t.size coro_step, .-coro_step\n"
            "\n"
            ".globl await_step\n"
            ".type await_step, @function\n"
            "await_step:\n"
            "\tpushq %rbp\n"
            "\tmovq %rsp, %rbp\n"
            "\tsubq $48, %rsp\n"
            "\tmovq $77, -8(%rbp)\n"
            "\tmovq -8(%rbp), %rax\n"
            "\tmovq %rax, -16(%rbp)\n"
            "\tmovq $12, %rax\n"
            "\tmovq %rax, -24(%rbp)\n"
            "\tmovq $34, %rax\n"
            "\tmovq %rax, -32(%rbp)\n");

    IrType three[3] = {IR_T_I64, IR_T_I64, IR_T_I64};
    const int64_t await_slots[4] = {-16, -24, -32, -40};
    append_call_asm(&asm_text, "tandem_await", IR_T_I64, 3, three, await_slots);

    buf_str(&asm_text,
            "\tmovq -40(%rbp), %rax\n"
            "\tmovq %rax, await_seen(%rip)\n"
            "\tmovq -8(%rbp), %rax\n"
            "\taddq $2, %rax\n"
            "\tmovq %rax, await_result(%rip)\n"
            "\tmovq %rbp, %rsp\n"
            "\tpopq %rbp\n"
            "\tret\n"
            "\t.size await_step, .-await_step\n"
            "\t.section .rodata\n"
            ".Lframe_name:\n"
            "\t.string \"coro_step\"\n"
            "\t.section .note.GNU-stack,\"\",@progbits\n");

    FILE *f = fopen(path, "w");
    if (!f) {
        perror(path);
        exit(1);
    }
    fwrite(asm_text.data, 1, asm_text.len, f);
    fclose(f);
}

int main(int argc, char **argv) {
    check_calls();
    check_frames();
    if (argc > 1) write_exec_asm(argv[1]);
    puts("x64-coro lowering ok");
    return 0;
}
