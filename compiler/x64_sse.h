// f64 and SSE2 scalar lowering for the x86-64 own backend
// (docs/without-llvm.md §2, "A second slice adds f64 (SSE2)").
//
// The frame-slot backend stores every IR value in an 8-byte stack slot, so the
// f64 register bank is used only inside one instruction: operands are loaded
// with movsd, the operation runs in xmm0/xmm1, and the result goes back to its
// slot. Constants and conversions keep the double's exact bit pattern; a NaN
// never acquires a bit pattern in the tag range (0x7FF9..0x7FFD) because only
// the value's own bits are copied, the same bitcast the LLVM path emits.
//
// x64.c declares x64_sse_emit weakly and calls it before its integer lowering
// for every f64 constant, arithmetic, comparison, conversion, load, store, and
// bitcast.

#ifndef TANDEM_X64_SSE_H
#define TANDEM_X64_SSE_H

#include "x64.h"

// Lower one f64 instruction. Returns true when the instruction was emitted,
// false when it is not one of this unit's (the core backend then handles it).
bool x64_sse_emit(X64Ctx *ctx, const IrInst *i);

// Move an f64 value into SysV SSE argument register n (0..7) for a call.
// Used by the call sequence for runtime and user calls that carry doubles.
void x64_sse_load_arg(X64Ctx *ctx, IrVal v, int n);

// Move a call's f64 result out of xmm0 into the result value's slot.
void x64_sse_store_result(X64Ctx *ctx, IrVal dst);

#endif
