// The arm64 Darwin calling convention used by the own code generator.
//
// Integer and pointer arguments use x0-x7, f64 arguments use d0-d7, and
// arguments past either register file spill to a contiguous 8-byte stack
// area starting at sp. On Darwin a variadic call puts every anonymous
// argument on the stack, including slots that would otherwise fit a register.
// The outgoing area is always rounded to 16 bytes so sp keeps the alignment a
// call requires.

#ifndef TANDEM_ARM64_ABI_H
#define TANDEM_ARM64_ABI_H

#include "ir.h"

typedef enum {
    ARM64_ARG_GPR = 0,
    ARM64_ARG_FPR,
    ARM64_ARG_STACK
} Arm64ArgClass;

typedef struct {
    Arm64ArgClass cls;
    uint8_t reg;        // register index within the argument file
    uint32_t stack_off; // byte offset from sp at the call
} Arm64ArgPlace;

// Classify a call using the first nfixed arguments as named parameters.
// `places` must hold at least nargs entries. Returns the rounded outgoing
// stack-area size in bytes (a multiple of 16).
uint32_t arm64_abi_classify_args(const IrType *types, uint32_t nargs,
                                 uint32_t nfixed, bool variadic,
                                 Arm64ArgPlace *places);

#endif
