// Closures, function values and indirect calls for the x86-64 backend
// (docs/without-llvm.md §2, the runtime ABI slice).
//
// A Tandem function value is a tagged i64 Value: the top 16 bits are TAG_PTR
// (0x7FFA) and the low 48 bits are the address of the Fn object the runtime
// allocates (runtime/core.c, tandem_closure_new). The Fn holds the code
// pointer of the closure body, the flags that say how to call it, and the
// array of captured cells:
//
//   offset 0   Obj             tag (T_FN = 4), size
//   offset 8   uint32_t        nparams
//   offset 12  uint32_t        flags (FN_GEN, FN_ASYNC, FN_BUILTIN, FN_MEM)
//   offset 16  void *          code: the body, in the closure convention
//   offset 24  uint32_t        ncells
//   offset 28  uint32_t        min_args
//   offset 32  uint32_t        max_args
//   offset 36  uint32_t        length (Function#length)
//   offset 40  Value[ncells]   cells: tagged pointers to Cell objects
//
// A captured variable is a Cell (T_CELL, value at OFF_CELL_VALUE = 8): the
// closure stores the cell pointer in its Fn, so every closure over the same
// variable shares one cell and reads it fresh on each access.
//
// The closure calling convention is the one irgen.c's LLVM path already uses:
//
//   i64 fn(i64 self, i32 argc, i64 a0, i64 a1, i64 a2, i64 a3, i64 a4, i64 a5)
//
//   self  the tagged closure value (the Fn pointer with TAG_PTR);
//   argc  how many arguments the caller really passed, for arity checks;
//   a0..a5 the arguments as Values, a missing one V_UNDEF (0x7FF9000000000003).
//
// Functions with more than six parameters or a rest parameter are FN_MEM: their
// code pointer takes (i64 self, i32 argc, ptr argv) and callers reach them
// through the runtime's tandem_call, not through this convention.
//
// IR representation: a closure call is an IR_CALLI whose signature is
// x64_closure_code_sig() and whose callee operand is a ptr to the Fn object
// (the tagged value masked to its low 48 bits). x64_closure_call() builds one,
// and x64_closure_emit_call() (declared in x64.h) lowers it: it loads the code
// pointer from OFF_FN_CODE and calls it with the eight arguments.

#ifndef TANDEM_X64_CLOSURE_H
#define TANDEM_X64_CLOSURE_H

#include "ir.h"
#include "x64.h"

// Value encoding the closure lowering spells out (runtime/tandem.h).
#define X64_TAG_PTR 0x7FFA000000000000ULL
#define X64_TAG_MASK 0x0000FFFFFFFFFFFFULL
#define X64_V_UNDEF 0x7FF9000000000003ULL

// Closure flags (runtime/tandem.h).
#define X64_FN_GEN 1u
#define X64_FN_ASYNC 2u
#define X64_FN_BUILTIN 4u
#define X64_FN_MEM 8u

// The Tandem arguments a closure body receives in registers and on the stack.
#define X64_CLOSURE_MAX_ARGS 6
// Machine parameters of a closure body: self, argc, a0..a5.
#define X64_CLOSURE_PARAMS 8

// Whether `sig` is the closure code signature (self, argc, a0..a5) -> i64.
bool x64_closure_is_code_sig(const IrSig *sig);

// The closure code signature for a module.
IrSig *x64_closure_code_sig(IrModule *m);

// Environment layout: the Fn the runtime allocates for `ncells` captures, and
// the byte offset of capture `index` in it.
uint32_t x64_closure_object_bytes(uint32_t ncells);
uint32_t x64_closure_cell_offset(uint32_t index);

// ---- IR construction -----------------------------------------------------
//
// Every helper appends to the builder's current block and returns IR_NOVAL if
// the builder had no block or a constant could not be made.

// Builds a closure value over `code_symbol` (a function symbol whose body has
// the closure signature): calls tandem_closure_new and returns the tagged i64.
IrVal x64_closure_new(IrBuilder *b, const char *code_symbol, uint32_t nparams,
                      uint32_t flags, uint32_t ncells, uint32_t min_args,
                      uint32_t max_args);

// The Fn pointer of a tagged closure value.
IrVal x64_closure_env(IrBuilder *b, IrVal closure);

// A capture slot of a closure: the tagged Cell pointer stored in the Fn.
void x64_closure_set_cell(IrBuilder *b, IrVal closure, uint32_t index, IrVal cell);
IrVal x64_closure_get_cell(IrBuilder *b, IrVal closure, uint32_t index);

// The Cell object: allocate one (tandem_cell_new) and read or write its value.
IrVal x64_closure_cell_new(IrBuilder *b, IrVal init);
IrVal x64_closure_cell_get(IrBuilder *b, IrVal cell);
void x64_closure_cell_set(IrBuilder *b, IrVal cell, IrVal value);

// A captured variable's value from inside the closure body, where `self` is the
// body's first parameter.
IrVal x64_closure_load_capture(IrBuilder *b, IrVal self, uint32_t index);
void x64_closure_store_capture(IrBuilder *b, IrVal self, uint32_t index, IrVal value);

// Call a closure value with up to six arguments. The callee must be an
// ordinary closure: a FN_GEN, FN_ASYNC or FN_MEM value takes the runtime's
// tandem_call path instead. Returns IR_NOVAL when nargs exceeds the closure
// convention's six slots.
IrVal x64_closure_call(IrBuilder *b, IrVal closure, const IrVal *args, uint32_t nargs,
                       uint32_t flags);

#endif
