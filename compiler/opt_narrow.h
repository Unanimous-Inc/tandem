// Integer induction-variable narrowing (docs/without-llvm.md, S9).
//
// An i64 induction variable whose whole range is provably inside signed 32
// bits runs as i32: the recurrence, the loop test and every use that only
// needs 32 bits. The sign/zero extensions the narrowing makes redundant are
// removed, and the x86-64 emitter selects 32-bit instructions for i32 values.
//
// The pass understands both SSA induction variables (a phi whose back-edge
// arm is `add phi, const`) and the frame-slot form the S1 core lowering emits
// before local promotion (a local alloca loaded by the loop test and
// incremented in the latch). A variable whose range cannot be proven, or
// whose uses are not a plain load/store or loop arithmetic, is left alone.

#ifndef TANDEM_OPT_NARROW_H
#define TANDEM_OPT_NARROW_H

#include "ir.h"

// Narrow every eligible i64 induction variable in the module. Returns the
// number of variables narrowed.
unsigned opt_narrow_module(IrModule *m);

// Narrow one function. Returns the number of variables narrowed.
unsigned opt_narrow_func(IrFunc *f);

#endif
