// Coroutine lowering for the own x86-64 backend (docs/without-llvm.md §2).
//
// Tandem's coroutines are stackful: a generator (fn*) or async function owns a
// stack and the runtime's tandem_coro_switch swaps the machine stack pointer and
// the six callee-saved registers. `yield` and `await` are therefore ordinary
// calls, not compiler-generated state machines. What this unit owns is the
// code that makes those calls work under the own backend:
//
//   * the coroutine entry/creation calls (tandem_coro_new*, tandem_async_new*)
//     and the method surface (next/return/done/resume) are recognised here and
//     lowered with their exact System V argument layout, including the six
//     trailing argument slots the runtime expects and stack padding for the
//     nine-argument method form;
//   * the suspend/resume calls (tandem_yield, tandem_yield_star, tandem_await)
//     load their arguments from the coroutine's own frame slots, emit the
//     aligned switch call, and write the resumed value back into the frame.
//     Because every frame-slot backend value lives below %rbp in the owning
//     coroutine's stack, and tandem_coro_switch saves %rbp/%rbx/%r12-%r15 and
//     %rsp, the frame survives the suspension unchanged;
//   * the shadow-stack frame push/pop used for Error.stack (runtime/core.c
//     struct Frame) is lowered inline. The frame lives in the function's own
//     stack slot, so a suspended coroutine keeps its own trace, and the
//     runtime saves and restores tandem_frame_top beside the stack switch.
//
// This translation unit owns compiler/x64_coro.c only; compiler/x64.c calls the
// declared weak hook x64_coro_emit before its generic lowering.

#include "x64.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// Layout of runtime/core.c's Frame, which generated code writes inline:
//   typedef struct Frame { const char *name; const char *file;
//                          int line; int col; Frame *prev; };
enum {
    FRAME_OFF_NAME = 0,
    FRAME_OFF_FILE = 8,
    FRAME_OFF_LINE = 16,
    FRAME_OFF_COL = 20,
    FRAME_OFF_PREV = 24,
};

// Optional S3 lifecycle hooks, provided weakly like in x64.c. Coroutine calls
// allocate and may suspend, so they are GC safepoints; await can raise.
extern bool x64_gc_safepoint(X64Ctx *ctx, const IrInst *i)
    __attribute__((weak));
extern bool x64_eh_after_call(X64Ctx *ctx, const IrInst *i)
    __attribute__((weak));

static const char *gp_args[6] = {"%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"};
static const char *fp_args[8] = {"%xmm0", "%xmm1", "%xmm2", "%xmm3",
                                 "%xmm4", "%xmm5", "%xmm6", "%xmm7"};

// A coroutine call is one the runtime exposes for stackful coroutines. The
// names match runtime/tandem.h and the calls compiler/irgen.c emits for the
// LLVM path, so the same IR module lowers to the same runtime behaviour.
static bool is_coroutine_call(const char *name) {
    static const char *const names[] = {
        "tandem_yield",           "tandem_yield_star",
        "tandem_await",           "tandem_coro_new",
        "tandem_coro_newm",       "tandem_coro_newv",
        "tandem_coro_newv_self",  "tandem_async_new",
        "tandem_async_newm",      "tandem_async_newv",
        "tandem_async_newv_self", "tandem_coro_next",
        "tandem_coro_return",     "tandem_coro_done",
        "tandem_coro_resume_raw", "tandem_coro_switch",
    };
    for (size_t k = 0; k < sizeof names / sizeof names[0]; k++) {
        if (strcmp(name, names[k]) == 0) return true;
    }
    return false;
}

static IrType call_arg_type(const X64Ctx *ctx, const IrInst *i, uint32_t k) {
    const IrSig *sig = i->u.call.sig;
    if (sig && k < sig->nparams) return sig->params[k];
    if (ctx->fn) return ir_val_type(ctx->fn, i->u.call.args[k]);
    return IR_T_I64;
}

// Generic System V call for the coroutine runtime surface. All arguments are
// integers or pointers in practice, but f64 is handled so a misdeclared IR
// signature cannot silently pass bits in the wrong register class.
static void emit_coroutine_call(X64Ctx *ctx, const IrInst *i) {
    if (x64_gc_safepoint) x64_gc_safepoint(ctx, i);
    uint32_t nargs = i->u.call.nargs;
    uint32_t n_gp = 0, n_fp = 0, n_stack = 0;
    bool *on_stack = nargs ? (bool *)calloc(nargs, sizeof(bool)) : NULL;
    IrType *types = nargs ? (IrType *)calloc(nargs, sizeof(IrType)) : NULL;

    for (uint32_t k = 0; k < nargs; k++) {
        IrType t = call_arg_type(ctx, i, k);
        types[k] = t;
        if (t == IR_T_F64) {
            if (n_fp < 8) n_fp++;
            else { on_stack[k] = true; n_stack++; }
        } else {
            if (n_gp < 6) n_gp++;
            else { on_stack[k] = true; n_stack++; }
        }
    }

    uint32_t stack_bytes = n_stack * 8;
    uint32_t pad = (stack_bytes % 16) ? 8 : 0;
    if (stack_bytes + pad) x64_line(ctx, "\tsubq $%u, %%rsp", stack_bytes + pad);

    uint32_t sp = 0;
    for (uint32_t k = 0; k < nargs; k++) {
        if (!on_stack[k]) continue;
        x64_load_slot(ctx, i->u.call.args[k], "%rax");
        x64_line(ctx, "\tmovq %%rax, %u(%%rsp)", sp * 8);
        sp++;
    }

    uint32_t gp = 0, fp = 0;
    for (uint32_t k = 0; k < nargs; k++) {
        if (on_stack[k]) continue;
        if (types[k] == IR_T_F64) {
            x64_load_slot(ctx, i->u.call.args[k], "%rax");
            x64_line(ctx, "\tmovq %%rax, %s", fp_args[fp++]);
        } else {
            x64_load_slot(ctx, i->u.call.args[k], gp_args[gp++]);
        }
    }
    // No coroutine entry point is variadic, but keeping %al deterministic is
    // cheap and matches the platform ABI for any future variadic addition.
    x64_line(ctx, "\tmovl $%u, %%eax", fp);

    x64_line(ctx, "\tcall %s", i->u.call.callee);

    if (stack_bytes + pad) x64_line(ctx, "\taddq $%u, %%rsp", stack_bytes + pad);

    if (i->type == IR_T_VOID) {
        // Nothing to store.
    } else if (i->type == IR_T_F64) {
        x64_line(ctx, "\tmovq %%xmm0, %%rax");
        x64_store_slot(ctx, i->id, "%rax");
    } else if (i->type == IR_T_I1) {
        // C bool returns are only defined in %al; clear the upper bits before
        // the value lands in an 8-byte frame slot that later compares whole.
        x64_line(ctx, "\tmovzbq %%al, %%rax");
        x64_store_slot(ctx, i->id, "%rax");
    } else {
        x64_store_slot(ctx, i->id, "%rax");
    }

    if (x64_eh_after_call) x64_eh_after_call(ctx, i);
    free(on_stack);
    free(types);
}

// tandem_frame_push(frame, name): the five stores runtime/core.c performs,
// written where they run. The frame is the function's own stack slot, which is
// why a trace taken after a coroutine resumes still names its callers.
static void emit_frame_push(X64Ctx *ctx, const IrInst *i) {
    if (i->u.call.nargs < 2) return;
    IrVal frame = i->u.call.args[0];
    IrVal name = i->u.call.args[1];
    x64_load_slot(ctx, frame, "%rax");
    x64_load_slot(ctx, name, "%rcx");
    x64_line(ctx, "\tmovq %%rcx, %d(%%rax)", FRAME_OFF_NAME);
    x64_line(ctx, "\tmovq tandem_here_file(%%rip), %%rcx");
    x64_line(ctx, "\tmovq %%rcx, %d(%%rax)", FRAME_OFF_FILE);
    x64_line(ctx, "\tmovl tandem_here_line(%%rip), %%ecx");
    x64_line(ctx, "\tmovl %%ecx, %d(%%rax)", FRAME_OFF_LINE);
    x64_line(ctx, "\tmovl tandem_here_col(%%rip), %%ecx");
    x64_line(ctx, "\tmovl %%ecx, %d(%%rax)", FRAME_OFF_COL);
    x64_line(ctx, "\tmovq tandem_frame_top(%%rip), %%rcx");
    x64_line(ctx, "\tmovq %%rcx, %d(%%rax)", FRAME_OFF_PREV);
    x64_line(ctx, "\tmovq %%rax, tandem_frame_top(%%rip)");
}

// tandem_frame_pop(frame): pop only when this frame is the head, matching the
// runtime's anchored assert so a mismatch aborts instead of shortening the next
// trace.
static void emit_frame_pop(X64Ctx *ctx, const IrInst *i) {
    if (i->u.call.nargs < 1) return;
    IrVal frame = i->u.call.args[0];
    x64_load_slot(ctx, frame, "%rax");
    x64_line(ctx, "\tmovq tandem_frame_top(%%rip), %%rdx");
    x64_line(ctx, "\tcmpq %%rdx, %%rax");
    int ok = x64_new_label(ctx);
    x64_line(ctx, "\tje .Lx64_coroframe_%d", ok);
    x64_line(ctx, "\tmovq %%rax, %%rdi");
    x64_line(ctx, "\tcall tandem_frame_pop_mismatch");
    x64_line(ctx, ".Lx64_coroframe_%d:", ok);
    // Reload after the call: the mismatch helper is caller-clobbering on the
    // path where NDEBUG lets it return.
    x64_load_slot(ctx, frame, "%rax");
    x64_line(ctx, "\tmovq %d(%%rax), %%rcx", FRAME_OFF_PREV);
    x64_line(ctx, "\tmovq %%rcx, tandem_frame_top(%%rip)");
}

bool x64_coro_emit(X64Ctx *ctx, const IrInst *i) {
    if (i->op != IR_CALL || !i->u.call.callee) return false;
    const char *callee = i->u.call.callee;
    if (strcmp(callee, "tandem_frame_push") == 0) {
        emit_frame_push(ctx, i);
        return true;
    }
    if (strcmp(callee, "tandem_frame_pop") == 0) {
        emit_frame_pop(ctx, i);
        return true;
    }
    if (!is_coroutine_call(callee)) return false;
    emit_coroutine_call(ctx, i);
    return true;
}
