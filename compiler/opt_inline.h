// Leaf-function inlining at the own-IR level (docs/without-llvm.md S9).
//
// A callee is a candidate when its body contains no calls, is not variadic and
// costs at most OPT_INLINE_MAX_COST instructions; every direct call to it is
// replaced in place with a clone of its body. The pass runs after `ir_verify`
// and before code generation, and again after it, so every rewrite is checked.
#ifndef TANDEM_OPT_INLINE_H
#define TANDEM_OPT_INLINE_H

#include "ir.h"

// Inlines eligible leaf calls throughout the module. Returns the number of
// call sites rewritten. TANDEM_OPT_INLINE=0 turns the pass off and a positive
// integer replaces the default cost threshold.
int opt_inline_module(IrModule *m);

#endif
