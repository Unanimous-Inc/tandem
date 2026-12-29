// C-ABI classification for the own backend's x86-64 emitter.
//
// The register/stack placement itself lives in x64_abi.c (one implementation
// for C calls and Tandem calls alike). This file owns the C shapes: mapping an
// IrType scalar or a flattened aggregate to an X64ArgType with the System V
// eightbyte merge rule (3.2.3 "Parameter Passing"), and the hidden sret pointer
// for an aggregate larger than two eightbytes. See x64_cabi.h.

#include "x64_cabi.h"
#include "x64.h"

#include <string.h>

static uint32_t scalar_size(IrType t) {
    switch (t) {
        case IR_T_I1:
        case IR_T_I8: return 1;
        case IR_T_I16: return 2;
        case IR_T_I32: return 4;
        case IR_T_I64:
        case IR_T_F64:
        case IR_T_PTR: return 8;
        default: return 0;
    }
}

// The same class twice stays it; NONE yields to the other; INTEGER with SSE
// (or anything with MEMORY) becomes MEMORY.
static X64Class merge_class(X64Class a, X64Class b) {
    if (a == b) return a;
    if (a == X64_CLASS_NONE) return b;
    if (b == X64_CLASS_NONE) return a;
    return X64_CLASS_MEMORY;
}

static bool to_arg_type(const X64CabiType *t, bool is_arg, X64ArgType *out) {
    if (!t) {
        *out = x64_arg_void();
        return true;
    }
    if (t->nfields == 0) {
        if (t->type == IR_T_VOID) {
            if (is_arg) return false;
            *out = x64_arg_void();
            return true;
        }
        uint32_t size = scalar_size(t->type);
        if (size == 0) return false;
        if (t->type == IR_T_F64)
            *out = x64_arg_sse();
        else
            *out = x64_arg_int((int)(t->size ? t->size : size));
        return true;
    }
    if (t->nfields > X64_CABI_MAX_FIELDS) return false;
    if (t->size == 0) {
        if (is_arg) return false;
        *out = x64_arg_void();
        return true;
    }
    if (t->size > 16) {
        *out = x64_arg_memory((int)t->size);
        return true;
    }
    int n = (int)((t->size + 7) / 8);
    X64Class cls[2] = {X64_CLASS_NONE, X64_CLASS_NONE};
    for (uint32_t i = 0; i < t->nfields; i++) {
        uint32_t width = scalar_size(t->fields[i].type);
        if (width == 0) return false;
        uint64_t lo = t->fields[i].offset;
        uint64_t hi = lo + width;
        if (hi > t->size) return false;
        X64Class fc = t->fields[i].type == IR_T_F64 ? X64_CLASS_SSE : X64_CLASS_INTEGER;
        for (int e = 0; e < n; e++) {
            uint64_t elo = (uint64_t)e * 8;
            uint64_t ehi = elo + 8;
            if (lo < ehi && hi > elo) cls[e] = merge_class(cls[e], fc);
        }
    }
    for (int e = 0; e < n; e++) {
        if (cls[e] == X64_CLASS_MEMORY) {
            *out = x64_arg_memory((int)t->size);
            return true;
        }
    }
    // An eightbyte with no field in it is not passed; compact what remains.
    X64Class kept[2] = {X64_CLASS_NONE, X64_CLASS_NONE};
    int nk = 0;
    for (int e = 0; e < n; e++) {
        if (cls[e] != X64_CLASS_NONE) kept[nk++] = cls[e];
    }
    if (nk == 0) {
        if (is_arg) return false;
        *out = x64_arg_void();
        return true;
    }
    if (nk == 1) {
        if (kept[0] == X64_CLASS_SSE)
            *out = x64_arg_sse();
        else
            *out = x64_arg_int((int)t->size);
        return true;
    }
    *out = x64_arg_struct2(kept[0], kept[1], (int)t->size);
    return true;
}

bool x64_cabi_plan_call(const X64CabiType *ret, const X64CabiType *args, uint32_t nargs,
                        X64CabiPlan *plan) {
    if (!plan || nargs > X64_CABI_MAX_ARGS) return false;
    memset(plan, 0, sizeof *plan);
    X64ArgType rtype;
    if (!to_arg_type(ret, false, &rtype)) return false;
    X64ArgType atypes[X64_CABI_MAX_ARGS];
    for (uint32_t i = 0; i < nargs; i++) {
        if (!to_arg_type(&args[i], true, &atypes[i])) return false;
    }
    x64_abi_layout_call(rtype, atypes, (int)nargs, plan->args, &plan->call);
    plan->call.args = plan->args;
    plan->ret = x64_abi_layout_ret(rtype);
    return true;
}

// The hook x64.c calls after a function's prologue for a C-ABI entry point.
// The own-IR lowering of a C-ABI export stub has not landed, so this leaves
// the incoming parameter placement to x64.c and answers false. It is a real
// definition, not an undefined weak reference: GNU ld links an undefined weak
// symbol as 0 and hides the break, while ld64 on Darwin refuses it.
bool x64_cabi_enter(X64Ctx *ctx, const IrFunc *fn) {
    (void)ctx;
    (void)fn;
    return false;
}
