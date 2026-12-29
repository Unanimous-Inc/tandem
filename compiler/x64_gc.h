// GC stack maps for the own x86-64 backend: live-reference liveness over the
// IR and the emission of the collector's safepoint records.
//
// The emitter hook declared in x64.h, `x64_gc_safepoint(X64Ctx *, const IrInst *)`,
// is the only entry point x64.c calls. Everything else here is the analysis and
// format it builds on, exposed so the C tests can exercise the map without a
// full module.

#ifndef TANDEM_X64_GC_H
#define TANDEM_X64_GC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "x64.h"

// True for types whose runtime bits can hold a heap reference: Tandem values
// are tagged i64s (TAG_PTR), and an untagged ptr can address a payload. Fixed
// width numbers (i1..i32) and unboxed f64 never carry one.
bool x64_gc_value_may_reference(IrType t);

// A call can reach the collector unless it is marked pure. The IR flags
// allocator calls with IR_CALL_SAFEPOINT, and this accepts those as well as
// every effectful call whose callee may allocate.
bool x64_gc_is_safepoint_call(const IrInst *call);

// Conservative name-based predicate for a direct callee, for callers that do
// not have the IR instruction: runtime entry points are assumed able to
// allocate unless their name is in the non-allocating whitelist.
bool x64_gc_call_allocates(const char *callee);

// Values of `call`'s function that are live immediately after `call`
// (excluding the call's own result) and whose type may hold a reference.
// Writes up to `cap` into `out`; returns the total count.
uint32_t x64_gc_live_at(const IrFunc *f, const IrInst *call, IrVal *out, uint32_t cap);

// Assembles the x86-64 safepoint record for one call: computes the live
// reference slots, places a label on the call instruction and emits a
// TandemGcSite into the `tandem_gc_maps` section. Returns false when the call
// is not a safepoint or when a live slot lies past the record's capacity (in
// which case no record is emitted and the frame stays conservatively scanned).
bool x64_gc_safepoint(X64Ctx *ctx, const IrInst *i);

// Delimits the map section across a module. `begin` resets the per-module
// state before any function is emitted; `end` defines tandem_gc_maps_end
// after the last record (a no-op when the module emitted no records).
void x64_gc_module_begin(void);
void x64_gc_module_end(X64Ctx *ctx);

#endif // TANDEM_X64_GC_H
