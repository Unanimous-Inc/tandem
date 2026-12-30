// Range-based bounds-check elision for the own IR (docs/without-llvm.md §1,
// stage S9).
//
// Three shapes are proved at an access:
//   - a loop counter initialised to a non-negative constant and only ever
//     incremented by a non-negative constant, guarded by `i < x.length`;
//   - a constant index into a string literal whose header length is known;
//   - an index guarded by a dominating `i < x.length` check.
//
// A proved access is rewritten to the unchecked intrinsic the x64 string and
// collection lowering knows (`__tandem_str_charcode_inbounds`,
// `__tandem_arr_get_inbounds`, `__tandem_arr_set_inbounds`). Every refusal
// keeps the checked path exactly, so the analysis can only fail towards a
// bounds check.

#ifndef TANDEM_OPT_BOUNDS_H
#define TANDEM_OPT_BOUNDS_H

#include "ir.h"

// Runs the pass over every defined function of the module. Returns the number
// of bounds checks that were removed.
int opt_bounds_run(IrModule *m);

#endif
