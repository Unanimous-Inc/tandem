#include "opt_dce.h"

// ---- entry points ---------------------------------------------------------

uint32_t opt_dce_func(IrFunc *f) {
    (void)f;
    return 0;
}

uint32_t opt_dce_module(IrModule *m) {
    if (!m) return 0;
    uint32_t removed = 0;
    for (IrFunc *f = m->funcs; f; f = f->next)
        removed += opt_dce_func(f);
    return removed;
}
