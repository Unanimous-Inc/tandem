// Lowers an analysed Tandem program to the own IR (compiler/ir.h).
//
// This stage covers the core tier first: scalars (i64, f64, bool), locals and
// globals, control flow, direct calls and the two core I/O builtins. The std
// and alloc tiers keep the LLVM path until the own backend replaces it.

#ifndef TANDEM_IRLOWER_H
#define TANDEM_IRLOWER_H

#include "ast.h"
#include "ir.h"

// Returns the module owning everything in the IR. On a tier or type refusal
// this reports through compile_error like the rest of the front end.
IrModule *ir_lower_core(Analyzed *a, int tier);

// Canonical text of a lowered module as a malloc'd string (caller frees it),
// or NULL when the module refused to lower. The module is freed internally.
char *ir_lower_core_text(Analyzed *a, int tier);

#endif
