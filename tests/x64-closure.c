// Unit test for the closure ABI translation unit (compiler/x64_closure.c): the
// Fn environment layout, the closure code signature, the IR construction
// helpers, and the x86-64 call sequence x64_closure_emit_call emits.
//
// The emitter is exercised on a hand-built IR_CALLI; its assembly is written to
// the path in argv[1] and then assembled and called by tests/x64-closure-run.c.
//
//   cc -std=c11 -I compiler tests/x64-closure.c compiler/ir.c \
//      compiler/x64_closure.c compiler/util.c -o closure-gen
//   ./closure-gen out.s
//   cc -std=c11 -I runtime tests/x64-closure-run.c out.s -o closure-run
//   ./closure-run

#include "ir.h"
#include "x64.h"
#include "x64_closure.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- the bits of x64.c this unit needs -----------------------------------

static char asm_text[1 << 15];
static size_t asm_len;

void x64_line(X64Ctx *ctx, const char *fmt, ...) {
    (void)ctx;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(asm_text + asm_len, sizeof asm_text - asm_len, fmt, ap);
    va_end(ap);
    if (n > 0) asm_len += (size_t)n;
    asm_text[asm_len++] = '\n';
    asm_text[asm_len] = 0;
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

// ---- checks ---------------------------------------------------------------

static int failures;

static void check(bool ok, const char *what) {
    if (!ok) {
        fprintf(stderr, "x64-closure: %s\n", what);
        failures++;
    }
}

static IrSig sig_of(const IrType *params, uint32_t nparams, IrType ret) {
    IrSig s;
    s.ret = ret;
    s.params = (IrType *)params;
    s.nparams = nparams;
    s.variadic = false;
    return s;
}

static void check_layout_and_signature(void) {
    check(x64_closure_object_bytes(0) == 40, "an Fn with no cells is 40 bytes");
    check(x64_closure_object_bytes(3) == 64, "three cells add 24 bytes");
    check(x64_closure_cell_offset(0) == 40, "cell 0 is at OFF_FN_CELLS");
    check(x64_closure_cell_offset(2) == 56, "cell 2 is at 40 + 16");

    IrType good[8] = {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64,
                      IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64};
    IrSig g = sig_of(good, 8, IR_T_I64);
    check(x64_closure_is_code_sig(&g), "the closure code signature is recognised");

    IrType noargc[8] = {IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64,
                        IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64};
    IrSig n = sig_of(noargc, 8, IR_T_I64);
    check(!x64_closure_is_code_sig(&n), "a signature without i32 argc is not a closure");

    IrType few[7] = {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64,
                     IR_T_I64, IR_T_I64, IR_T_I64};
    IrSig f = sig_of(few, 7, IR_T_I64);
    check(!x64_closure_is_code_sig(&f), "seven parameters is not a closure");

    IrSig v = g;
    v.variadic = true;
    check(!x64_closure_is_code_sig(&v), "a variadic signature is not a closure");
}

// ---- IR construction ------------------------------------------------------

static void check_ir_helpers(void) {
    IrModule *m = ir_module_new();
    IrType params[1] = {IR_T_I64};
    IrSig *sig = ir_sig(m, IR_T_I64, 1, params, false);
    IrFunc *f = ir_module_func(m, "caller", sig, true);
    IrBlock *entry = ir_block_new(f, "entry");
    IrBuilder b;
    ir_builder_init(&b, m, f);
    ir_builder_at(&b, entry);

    IrVal closure = 0; // the function's only parameter
    IrVal fresh = x64_closure_new(&b, "body", 8, 0, 1, 1, 8);
    check(fresh != IR_NOVAL, "a closure value can be allocated");
    IrVal cell = x64_closure_cell_new(&b, closure);
    check(cell != IR_NOVAL, "a cell can be allocated");
    x64_closure_cell_set(&b, cell, closure);
    IrVal got = x64_closure_cell_get(&b, cell);
    check(got != IR_NOVAL, "a cell value can be read");
    x64_closure_set_cell(&b, closure, 0, cell);
    IrVal slot = x64_closure_get_cell(&b, closure, 0);
    check(slot != IR_NOVAL, "a Fn capture slot can be read");
    IrVal cap = x64_closure_load_capture(&b, closure, 0);
    check(cap != IR_NOVAL, "a captured variable can be loaded");
    x64_closure_store_capture(&b, closure, 0, got);
    IrVal args[2] = {got, slot};
    IrVal r = x64_closure_call(&b, closure, args, 2, 0);
    check(r != IR_NOVAL, "a closure call has a result");
    ir_ret(&b, r);

    // The call carries the closure signature and eight operands.
    const IrInst *calli = NULL;
    for (const IrInst *i = entry->first; i; i = i->next)
        if (i->op == IR_CALLI) calli = i;
    check(calli != NULL, "a calli was emitted");
    if (calli) {
        check(x64_closure_is_code_sig(calli->u.call.sig), "the calli has the code signature");
        check(calli->u.call.nargs == 8, "the calli passes self, argc and six args");
        check(calli->u.call.args[0] == closure, "self is the closure value");
    }

    char *text = ir_module_text(m);
    check(strstr(text, "inttoptr") != NULL, "the Fn pointer is decoded with inttoptr");
    check(strstr(text, "calli") != NULL, "the closure call prints as calli");
    check(strstr(text, "tandem_closure_new") != NULL, "the closure runs through tandem_closure_new");
    check(strstr(text, "@tandem_cell_new") != NULL, "captures are allocated through tandem_cell_new");
    free(text);
    ir_module_free(m);
}

// ---- the x86-64 call sequence ---------------------------------------------

// probe(env): slot 0 is the Fn pointer the caller passed; slots 1..8 are the
// closure call's eight arguments; slot 9 is the result. The body expects
// self = TAG_PTR | env, argc = 7, a0..a5 = 1..6 and returns 98.
static void emit_probe(void) {
    X64Ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    int64_t slots[10];
    for (int k = 0; k < 10; k++) slots[k] = -8 * (k + 1);
    ctx.slot = slots;
    ctx.nslots = 10;
    ctx.frame_bytes = 80;

    IrType params[8] = {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64,
                        IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64};
    IrSig sig = sig_of(params, 8, IR_T_I64);
    IrVal args[8] = {1, 2, 3, 4, 5, 6, 7, 8};

    IrInst inst;
    memset(&inst, 0, sizeof inst);
    inst.op = IR_CALLI;
    inst.type = IR_T_I64;
    inst.id = 9;
    inst.u.call.callee_val = 0;
    inst.u.call.sig = &sig;
    inst.u.call.args = args;
    inst.u.call.nargs = 8;

    x64_line(&ctx, "\t.text");
    x64_line(&ctx, "\t.globl probe");
    x64_line(&ctx, "\t.type probe, @function");
    x64_line(&ctx, "probe:");
    x64_line(&ctx, "\tpushq %%rbp");
    x64_line(&ctx, "\tmovq %%rsp, %%rbp");
    x64_line(&ctx, "\tsubq $80, %%rsp");
    x64_line(&ctx, "\tmovq %%rdi, -8(%%rbp)");
    x64_line(&ctx, "\tmovabsq $0x7ffa000000000000, %%rax");
    x64_line(&ctx, "\torq -8(%%rbp), %%rax");
    x64_line(&ctx, "\tmovq %%rax, -16(%%rbp)");
    x64_line(&ctx, "\tmovq $7, -24(%%rbp)");
    for (int k = 1; k <= 6; k++)
        x64_line(&ctx, "\tmovq $%d, %d(%%rbp)", k, -16 - 8 * (k + 1));
    check(x64_closure_emit_call(&ctx, &inst), "the closure call is lowered");
    // A raw function-pointer call of another signature is left to the backend.
    IrSig other = sig_of(params, 2, IR_T_I64);
    IrInst plain = inst;
    plain.u.call.sig = &other;
    plain.u.call.nargs = 2;
    check(!x64_closure_emit_call(&ctx, &plain), "a non-closure calli is not claimed");
    IrInst add;
    memset(&add, 0, sizeof add);
    add.op = IR_ADD;
    check(!x64_closure_emit_call(&ctx, &add), "a non-call instruction is not claimed");
    x64_line(&ctx, "\tmovq -80(%%rbp), %%rax");
    x64_line(&ctx, "\tmovq %%rbp, %%rsp");
    x64_line(&ctx, "\tpopq %%rbp");
    x64_line(&ctx, "\tret");
    x64_line(&ctx, "\t.section .note.GNU-stack,\"\",@progbits");
}

int main(int argc, char **argv) {
    check_layout_and_signature();
    check_ir_helpers();
    if (argc > 1) {
        emit_probe();
        FILE *out = fopen(argv[1], "w");
        if (!out) {
            fprintf(stderr, "x64-closure: cannot write %s\n", argv[1]);
            return 1;
        }
        fputs(asm_text, out);
        fclose(out);
    }
    if (failures) {
        fprintf(stderr, "x64-closure: %d check(s) failed\n", failures);
        return 1;
    }
    printf("x64-closure checks ok\n");
    return 0;
}
