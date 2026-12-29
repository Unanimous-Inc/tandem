// Calls from own-backend code into the Tandem runtime (docs/without-llvm.md §2, S3).
//
// The runtime is C with the System V x86-64 ABI, so a runtime call is an
// ordinary System V call: integer/pointer arguments in rdi, rsi, rdx, rcx, r8,
// r9, f64 arguments in xmm0-xmm7, arguments past a class's register budget on
// the stack, the integer result in rax and the f64 result in xmm0. This unit
// owns the canonical list of runtime entry points the compiler emits, the
// marshalling of their arguments, the normalisation of their result, and the
// safepoint property the collector's stack maps need at the call site.
//
// x64.c calls x64_rt_lower_call first on every IR_CALL/IR_CALLI; false means
// "not a call this unit knows" and x64.c falls back to its generic call.

#ifndef TANDEM_X64_RT_H
#define TANDEM_X64_RT_H

#include "x64.h"

// One runtime entry point. The signatures are the C prototypes in
// runtime/tandem.h (pinned by tests/x64_rt_signatures.h), mapped to IrType:
// Value/uint64_t/int64_t/size_t -> i64, int/uint32_t/int32_t -> i32, bool ->
// i1, double -> f64, any pointer -> ptr.
typedef struct X64RtSig {
    const char *name;
    IrType ret;
    uint8_t nparams;
    IrType params[9];
    bool variadic;
    bool safepoint; // may allocate or collect; live references need a stack map
} X64RtSig;

// The single lowering entry point: emits the argument loads, the call and the
// result normalisation for an IR_CALL to a runtime entry point and returns
// true. Returns false (leaving *err set when it is a runtime call this unit
// cannot lower) for indirect calls, non-runtime callees and signature errors,
// so x64.c can use its generic System V sequence.
bool x64_rt_lower_call(X64Ctx *ctx, const IrInst *i, char *err, size_t errcap);

// True when the call may run the collector (or its target is unknown), so the
// emitter must have a stack map for the call site. The IR call flag
// IR_CALL_SAFEPOINT wins; the runtime table is the fallback.
bool x64_rt_call_is_safepoint(const IrInst *i);

// Read-only access to the function list: the canonical runtime table, sorted
// by name, for the stack-map pass, tests and diagnostics.
uint32_t x64_rt_count(void);
const X64RtSig *x64_rt_at(uint32_t index);
const X64RtSig *x64_rt_find(const char *name);
bool x64_rt_is_runtime(const char *name);

#endif
