// The C ABI on the own backend's x86-64 emitter: the value shapes that cross
// between Tandem and C, classified into System V eightbyte classes and placed
// through x64_abi's call layout.
//
// A scalar comes straight from IrType (integers and pointers are one INTEGER
// eightbyte, f64 is one SSE eightbyte). An aggregate is described by its size
// and its scalar fields at byte offsets; its eightbytes are classified with the
// ABI's merge rule (INTEGER/SSE, either mixed -> MEMORY, more than 16 bytes or
// any MEMORY eightbyte -> MEMORY). A Tandem `tdm_str`/`tdm_slice` is a 16-byte
// aggregate of `ptr` at offset 0 and `i64` at offset 8: two INTEGER eightbytes,
// passed in the next two integer registers and returned in rax:rdx.
//
// One declared entry point, `x64_cabi_plan_call`: it fills an X64CabiPlan that
// carries x64_abi's X64CallLayout (which register or outgoing stack slot each
// argument goes to) and X64RetLoc (rax:rdx, xmm0:xmm1, or the hidden sret
// pointer in rdi). Nothing here emits code.
//
// The own IR carries scalars, so the lowering splits a C-ABI aggregate that the
// ABI passes in registers into its eightbytes in declaration order: a 16-byte
// `tdm_str`/`tdm_slice` becomes two adjacent i64 values (pointer first, length
// second). Unsplit they occupy consecutive integer registers (rdi/rsi, then
// rdx/rcx, ...) and two-register returns come back in rax:rdx; an aggregate of
// more than 16 bytes keeps a memory shape and uses the hidden sret pointer in
// rdi. The lowering asks this planner for the classification rather than
// guessing it.

#ifndef TANDEM_X64_CABI_H
#define TANDEM_X64_CABI_H

#include <stdbool.h>
#include <stdint.h>

#include "ir.h"
#include "x64_abi.h"

#define X64_CABI_MAX_ARGS 32
#define X64_CABI_MAX_FIELDS 8

typedef struct X64CabiField {
    uint32_t offset; // byte offset of the field inside the aggregate
    IrType type;     // scalar field type
} X64CabiField;

typedef struct X64CabiType {
    // nfields == 0: a scalar whose type is `type` (i1..i64, f64, ptr).
    // nfields > 0: an aggregate of `size` bytes made of the scalar fields
    // listed, flattened in declaration order.
    IrType type;
    uint32_t size;
    uint32_t nfields;
    X64CabiField fields[X64_CABI_MAX_FIELDS];
} X64CabiType;

typedef struct X64CabiPlan {
    X64ArgLoc args[X64_CABI_MAX_ARGS];
    X64CallLayout call; // .args points into the array above
    X64RetLoc ret;      // rax:rdx / xmm0:xmm1 / memory through rdi
} X64CabiPlan;

// Plans one C-ABI call. `ret` may be NULL for void; `args` may be NULL when
// nargs is 0. Returns false and zeroes the plan for a description the ABI
// cannot carry: a void argument, a field outside the aggregate, more than
// X64_CABI_MAX_FIELDS fields, or more than X64_CABI_MAX_ARGS arguments.
bool x64_cabi_plan_call(const X64CabiType *ret, const X64CabiType *args,
                        uint32_t nargs, X64CabiPlan *plan);

#endif
