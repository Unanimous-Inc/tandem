// arm64 Darwin call argument placement.

#include "arm64_abi.h"

#include <string.h>

static uint32_t align16(uint32_t n) { return (n + 15u) & ~15u; }

uint32_t arm64_abi_classify_args(const IrType *types, uint32_t nargs,
                                 uint32_t nfixed, bool variadic,
                                 Arm64ArgPlace *places) {
    if (nfixed > nargs) nfixed = nargs;
    uint32_t gp = 0, fp = 0, stack_words = 0;
    for (uint32_t k = 0; k < nargs; k++) {
        Arm64ArgPlace *p = &places[k];
        memset(p, 0, sizeof *p);
        bool anonymous = variadic && k >= nfixed;
        if (types[k] == IR_T_F64) {
            if (!anonymous && fp < 8) {
                p->cls = ARM64_ARG_FPR;
                p->reg = (uint8_t)fp++;
            } else {
                p->cls = ARM64_ARG_STACK;
                p->stack_off = stack_words++ * 8;
            }
        } else {
            if (!anonymous && gp < 8) {
                p->cls = ARM64_ARG_GPR;
                p->reg = (uint8_t)gp++;
            } else {
                p->cls = ARM64_ARG_STACK;
                p->stack_off = stack_words++ * 8;
            }
        }
    }
    return align16(stack_words * 8);
}
