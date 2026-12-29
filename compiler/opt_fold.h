// Constant folding and algebraic simplification on the own IR
// (docs/without-llvm.md S5).
//
// Folds constant integer and f64 arithmetic and comparisons, the integer
// identities (x+0, x*1, x*0, x-x), and branches on a constant condition. The
// pass keeps the module valid SSA: folded results are rewritten in place to
// IR_CONST, identity results replace their uses and leave the list, and a
// folded branch prunes the dead edge's phi arms.

#ifndef TANDEM_OPT_FOLD_H
#define TANDEM_OPT_FOLD_H

#include "ir.h"

// Folds one function. Returns true when anything changed.
bool opt_fold_func(IrFunc *f);

// Folds every defined function in the module. Returns true when anything
// changed.
bool opt_fold_module(IrModule *m);

#endif
