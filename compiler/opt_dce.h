// IR-level dead code elimination for Tandem's own typed SSA IR.
//
// Removes:
//   - blocks unreachable from the function entry (including blocks left behind
//     by branch folding), pruning phi arms that named them;
//   - instructions whose result value is unused, transitively, for operations
//     with no side effect and no trap.
//
// Kept on purpose:
//   - loads (a load may fault);
//   - store, memcpy, memset, calls and indirect calls unless marked pure;
//   - signed and unsigned division and remainder (may trap on zero or overflow);
//   - all control flow and terminators.
//
// The pass expects verified IR. It does not renumber value ids; removed values
// are simply no longer defined by any remaining instruction.

#ifndef TANDEM_OPT_DCE_H
#define TANDEM_OPT_DCE_H

#include "ir.h"

// Runs dead code elimination on one function. Returns the total number of
// instructions removed, including those in unreachable blocks.
uint32_t opt_dce_func(IrFunc *f);

// Runs opt_dce_func on every defined function in the module.
uint32_t opt_dce_module(IrModule *m);

#endif
