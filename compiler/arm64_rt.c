// The arm64 runtime call table.

#include "arm64_rt.h"

#include <stdio.h>
#include <string.h>

static const Arm64RtSig RUNTIME_CALLS[] = {
    {"exit", IR_T_VOID, 1, {IR_T_I32}, false},
    {"printf", IR_T_I32, 1, {IR_T_PTR}, true},
    {"tandem_add", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false},
    {"tandem_array_new", IR_T_I64, 1, {IR_T_I64}, false},
    {"tandem_builtin", IR_T_I64, 1, {IR_T_I32}, false},
    {"tandem_cabi_boot", IR_T_VOID, 0, {0}, false},
    {"tandem_cabi_sym", IR_T_PTR, 2, {IR_T_PTR, IR_T_PTR}, false},
    {"tandem_init", IR_T_VOID, 0, {0}, false},
    {"tandem_str_new", IR_T_I64, 2, {IR_T_PTR, IR_T_I64}, false},
    {"write", IR_T_I64, 3, {IR_T_I32, IR_T_PTR, IR_T_I64}, false},
};

const Arm64RtSig *arm64_rt_find(const char *name) {
    if (!name) return NULL;
    for (size_t i = 0; i < sizeof RUNTIME_CALLS / sizeof RUNTIME_CALLS[0]; i++)
        if (strcmp(RUNTIME_CALLS[i].name, name) == 0) return &RUNTIME_CALLS[i];
    return NULL;
}

bool arm64_rt_is_runtime(const char *name) { return arm64_rt_find(name) != NULL; }

static bool same_class(IrType a, IrType b) {
    if (a == IR_T_VOID || b == IR_T_VOID) return a == b;
    if (a == IR_T_F64 || b == IR_T_F64) return a == b;
    return true;
}

bool arm64_rt_validate(const char *name, const IrSig *sig, char *err,
                       size_t errcap) {
    const Arm64RtSig *e = arm64_rt_find(name);
    if (!e || !sig) return true;
    if (sig->variadic != e->variadic) {
        if (err && errcap)
            snprintf(err, errcap, "%s is %svariadic in the runtime, declared %s",
                     e->name, e->variadic ? "" : "not ",
                     sig->variadic ? "variadic" : "fixed");
        return false;
    }
    if (!same_class(sig->ret, e->ret)) {
        if (err && errcap)
            snprintf(err, errcap, "%s returns %s in the runtime, declared %s",
                     e->name, ir_type_name(e->ret), ir_type_name(sig->ret));
        return false;
    }
    if (!e->variadic && sig->nparams != e->nparams) {
        if (err && errcap)
            snprintf(err, errcap, "%s takes %u parameters, declared %u",
                     e->name, (unsigned)e->nparams, (unsigned)sig->nparams);
        return false;
    }
    if (e->variadic && sig->nparams > e->nparams) {
        if (err && errcap)
            snprintf(err, errcap,
                     "%s has %u fixed parameters, declared %u before ...",
                     e->name, (unsigned)e->nparams, (unsigned)sig->nparams);
        return false;
    }
    for (uint32_t k = 0; k < sig->nparams && k < e->nparams; k++) {
        if (!same_class(sig->params[k], e->params[k])) {
            if (err && errcap)
                snprintf(err, errcap,
                         "%s argument %u is %s in the runtime, declared %s",
                         e->name, (unsigned)(k + 1), ir_type_name(e->params[k]),
                         ir_type_name(sig->params[k]));
            return false;
        }
    }
    return true;
}
