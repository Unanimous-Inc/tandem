// Calls from arm64 own-backend code into the C runtime and the Tandem runtime.
//
// This is the small arm64 counterpart of compiler/x64_rt.c's canonical call
// list: the entry points the core arm64 unit emits calls to, with the C
// prototype's register-class signature. The C runtime is Darwin libc; the
// Tandem runtime is the same C surface the x64 backend calls.

#ifndef TANDEM_ARM64_RT_H
#define TANDEM_ARM64_RT_H

#include "ir.h"

typedef struct Arm64RtSig {
    const char *name;
    IrType ret;
    uint8_t nparams;
    IrType params[9];
    bool variadic; // C printf-style anonymous arguments
} Arm64RtSig;

const Arm64RtSig *arm64_rt_find(const char *name);
bool arm64_rt_is_runtime(const char *name);

// Check a call's IR signature against a runtime prototype. A known runtime
// entry must agree on return class, variadic form and parameter classes.
bool arm64_rt_validate(const char *name, const IrSig *sig, char *err,
                       size_t errcap);

#endif
