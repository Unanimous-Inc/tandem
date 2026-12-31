// Unit tests for compiler/arm64.c: every encoder form is pinned to a word
// assembled by llvm-mc, and invalid operands are refused instead of emitted.

#include "../compiler/arm64.h"

#include <stdio.h>

static int checks;
static int failures;

static void one(const char *name, bool ok, uint32_t got, uint32_t want) {
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "arm64_tests: %s was refused\n", name);
    } else if (got != want) {
        failures++;
        fprintf(stderr, "arm64_tests: %s got 0x%08x, want 0x%08x\n", name, got, want);
    }
}

static void refused(const char *name, bool ok) {
    checks++;
    if (ok) {
        failures++;
        fprintf(stderr, "arm64_tests: %s should have been refused\n", name);
    }
}

#define CHECK_ONE(name, want, expr) do { \
    bool ok_ = (expr); \
    one((name), ok_, w, (want)); \
} while (0)

static void seq(const char *name, int got_n, const uint32_t *got,
                int want_n, const uint32_t *want) {
    checks++;
    if (got_n != want_n) {
        failures++;
        fprintf(stderr, "arm64_tests: %s emitted %d words, want %d\n", name, got_n, want_n);
        return;
    }
    for (int i = 0; i < want_n; i++) {
        if (got[i] != want[i]) {
            failures++;
            fprintf(stderr, "arm64_tests: %s word %d got 0x%08x, want 0x%08x\n",
                    name, i, got[i], want[i]);
        }
    }
}

int main(void) {
    uint32_t w = 0, out[4];

    CHECK_ONE("movz x0, #0x1234", 0xD2824680u, arm64_movz(&w, ARM64_X0, 0x1234, 0, true));
    CHECK_ONE("movz x0, #0x1234, lsl #16", 0xD2A24680u, arm64_movz(&w, ARM64_X0, 0x1234, 16, true));
    CHECK_ONE("movz w5, #0xABCD, lsl #16", 0x52B579A5u, arm64_movz(&w, ARM64_X5, 0xABCD, 16, false));
    CHECK_ONE("movk x0, #0x5678, lsl #32", 0xF2CACF00u, arm64_movk(&w, ARM64_X0, 0x5678, 32, true));
    CHECK_ONE("movn x2, #0xFFFF", 0x929FFFE2u, arm64_movn(&w, ARM64_X2, 0xFFFF, 0, true));
    CHECK_ONE("mov x29, sp", 0x910003FDu, arm64_mov_reg(&w, ARM64_X29, ARM64_SP, true));
    CHECK_ONE("mov x3, x4", 0xAA0403E3u, arm64_mov_reg(&w, ARM64_X3, ARM64_X4, true));
    CHECK_ONE("mov w3, w4", 0x2A0403E3u, arm64_mov_reg(&w, ARM64_X3, ARM64_X4, false));

    CHECK_ONE("add x0, x1, #7", 0x91001C20u, arm64_add_imm(&w, ARM64_X0, ARM64_X1, 7, false, true));
    CHECK_ONE("add x0, x1, #7, lsl #12", 0x91401C20u, arm64_add_imm(&w, ARM64_X0, ARM64_X1, 7, true, true));
    CHECK_ONE("add w2, w3, #1", 0x11000462u, arm64_add_imm(&w, ARM64_X2, ARM64_X3, 1, false, false));
    CHECK_ONE("sub x0, x1, #7", 0xD1001C20u, arm64_sub_imm(&w, ARM64_X0, ARM64_X1, 7, false, true));
    CHECK_ONE("sub sp, sp, #32", 0xD10083FFu, arm64_sub_imm(&w, ARM64_SP, ARM64_SP, 32, false, true));
    CHECK_ONE("add sp, sp, #32", 0x910083FFu, arm64_add_imm(&w, ARM64_SP, ARM64_SP, 32, false, true));
    CHECK_ONE("add x0, x1, x2", 0x8B020020u, arm64_add_reg(&w, ARM64_X0, ARM64_X1, ARM64_X2, true));
    CHECK_ONE("add w0, w1, w2", 0x0B020020u, arm64_add_reg(&w, ARM64_X0, ARM64_X1, ARM64_X2, false));
    CHECK_ONE("sub x0, x1, x2", 0xCB020020u, arm64_sub_reg(&w, ARM64_X0, ARM64_X1, ARM64_X2, true));

    CHECK_ONE("cmp x0, #5", 0xF100141Fu, arm64_cmp_imm(&w, ARM64_X0, 5, false, true));
    CHECK_ONE("cmp x0, x1", 0xEB01001Fu, arm64_cmp_reg(&w, ARM64_X0, ARM64_X1, true));
    CHECK_ONE("cmp w0, #5", 0x7100141Fu, arm64_cmp_imm(&w, ARM64_X0, 5, false, false));
    CHECK_ONE("cmp w0, w1", 0x6B01001Fu, arm64_cmp_reg(&w, ARM64_X0, ARM64_X1, false));

    CHECK_ONE("mul x0, x1, x2", 0x9B027C20u, arm64_mul(&w, ARM64_X0, ARM64_X1, ARM64_X2, true));
    CHECK_ONE("mul w0, w1, w2", 0x1B027C20u, arm64_mul(&w, ARM64_X0, ARM64_X1, ARM64_X2, false));
    CHECK_ONE("sdiv x0, x1, x2", 0x9AC20C20u, arm64_sdiv(&w, ARM64_X0, ARM64_X1, ARM64_X2, true));
    CHECK_ONE("udiv x0, x1, x2", 0x9AC20820u, arm64_udiv(&w, ARM64_X0, ARM64_X1, ARM64_X2, true));
    CHECK_ONE("sdiv w0, w1, w2", 0x1AC20C20u, arm64_sdiv(&w, ARM64_X0, ARM64_X1, ARM64_X2, false));
    CHECK_ONE("udiv w0, w1, w2", 0x1AC20820u, arm64_udiv(&w, ARM64_X0, ARM64_X1, ARM64_X2, false));
    CHECK_ONE("msub x0, x1, x2, x3", 0x9B028C20u, arm64_msub(&w, ARM64_X0, ARM64_X1, ARM64_X2, ARM64_X3, true));
    CHECK_ONE("msub w0, w1, w2, w3", 0x1B028C20u, arm64_msub(&w, ARM64_X0, ARM64_X1, ARM64_X2, ARM64_X3, false));
    CHECK_ONE("and x0, x1, x2", 0x8A020020u, arm64_and_reg(&w, ARM64_X0, ARM64_X1, ARM64_X2, true));
    CHECK_ONE("orr x0, x1, x2", 0xAA020020u, arm64_orr_reg(&w, ARM64_X0, ARM64_X1, ARM64_X2, true));
    CHECK_ONE("eor x0, x1, x2", 0xCA020020u, arm64_eor_reg(&w, ARM64_X0, ARM64_X1, ARM64_X2, true));
    CHECK_ONE("lsl x0, x1, x2", 0x9AC22020u, arm64_lslv(&w, ARM64_X0, ARM64_X1, ARM64_X2, true));
    CHECK_ONE("lsr x0, x1, x2", 0x9AC22420u, arm64_lsrv(&w, ARM64_X0, ARM64_X1, ARM64_X2, true));
    CHECK_ONE("asr x0, x1, x2", 0x9AC22820u, arm64_asrv(&w, ARM64_X0, ARM64_X1, ARM64_X2, true));
    CHECK_ONE("lsl w0, w1, w2", 0x1AC22020u, arm64_lslv(&w, ARM64_X0, ARM64_X1, ARM64_X2, false));

    CHECK_ONE("b.eq #0", 0x54000000u, arm64_b_cond(&w, ARM64_COND_EQ, 0));
    CHECK_ONE("b.ne #-4", 0x54FFFFE1u, arm64_b_cond(&w, ARM64_COND_NE, -4));
    CHECK_ONE("b.hi #8", 0x54000048u, arm64_b_cond(&w, ARM64_COND_HI, 8));
    CHECK_ONE("cbz x0, #12", 0xB4000060u, arm64_cbz(&w, ARM64_X0, 12, true));
    CHECK_ONE("cbnz w1, #-8", 0x35FFFFC1u, arm64_cbnz(&w, ARM64_X1, -8, false));
    CHECK_ONE("b #16", 0x14000004u, arm64_b(&w, 16));
    CHECK_ONE("bl #-12", 0x97FFFFFDu, arm64_bl(&w, -12));
    CHECK_ONE("b #134217724", 0x15FFFFFFu, arm64_b(&w, 134217724));
    CHECK_ONE("blr x8", 0xD63F0100u, arm64_blr(&w, ARM64_X8));
    CHECK_ONE("br x9", 0xD61F0120u, arm64_br(&w, ARM64_X9));
    CHECK_ONE("ret", 0xD65F03C0u, arm64_ret(&w));
    CHECK_ONE("ret x10", 0xD65F0140u, arm64_ret_reg(&w, ARM64_X10));

    CHECK_ONE("ldr x0, [x1]", 0xF9400020u, arm64_ldr(&w, ARM64_X0, ARM64_X1, 0, 8));
    CHECK_ONE("ldr x0, [x1, #8]", 0xF9400420u, arm64_ldr(&w, ARM64_X0, ARM64_X1, 8, 8));
    CHECK_ONE("ldr w0, [x1, #4]", 0xB9400420u, arm64_ldr(&w, ARM64_X0, ARM64_X1, 4, 4));
    CHECK_ONE("ldrb w0, [x1, #1]", 0x39400420u, arm64_ldr(&w, ARM64_X0, ARM64_X1, 1, 1));
    CHECK_ONE("ldrh w0, [x1, #2]", 0x79400420u, arm64_ldr(&w, ARM64_X0, ARM64_X1, 2, 2));
    CHECK_ONE("str x0, [x1, #16]", 0xF9000820u, arm64_str(&w, ARM64_X0, ARM64_X1, 16, 8));
    CHECK_ONE("str w0, [x1, #4]", 0xB9000420u, arm64_str(&w, ARM64_X0, ARM64_X1, 4, 4));
    CHECK_ONE("strb w0, [x1, #1]", 0x39000420u, arm64_str(&w, ARM64_X0, ARM64_X1, 1, 1));
    CHECK_ONE("strh w0, [x1, #2]", 0x79000420u, arm64_str(&w, ARM64_X0, ARM64_X1, 2, 2));
    CHECK_ONE("ldur x0, [x1, #-8]", 0xF85F8020u, arm64_ldr(&w, ARM64_X0, ARM64_X1, -8, 8));
    CHECK_ONE("stur x1, [sp, #-8]", 0xF81F83E1u, arm64_str(&w, ARM64_X1, ARM64_SP, -8, 8));

    CHECK_ONE("stp x29, x30, [sp, #-16]!", 0xA9BF7BFDu, arm64_stp(&w, ARM64_X29, ARM64_X30, ARM64_SP, -16, ARM64_PAIR_PRE, true));
    CHECK_ONE("ldp x29, x30, [sp], #16", 0xA8C17BFDu, arm64_ldp(&w, ARM64_X29, ARM64_X30, ARM64_SP, 16, ARM64_PAIR_POST, true));
    CHECK_ONE("stp x19, x20, [sp, #16]", 0xA90153F3u, arm64_stp(&w, ARM64_X19, ARM64_X20, ARM64_SP, 16, ARM64_PAIR_OFFSET, true));
    CHECK_ONE("ldp x19, x20, [sp, #16]", 0xA94153F3u, arm64_ldp(&w, ARM64_X19, ARM64_X20, ARM64_SP, 16, ARM64_PAIR_OFFSET, true));

    CHECK_ONE("fadd d0, d1, d2", 0x1E622820u, arm64_fadd(&w, ARM64_D0, ARM64_D1, ARM64_D2));
    CHECK_ONE("fsub d0, d1, d2", 0x1E623820u, arm64_fsub(&w, ARM64_D0, ARM64_D1, ARM64_D2));
    CHECK_ONE("fmul d0, d1, d2", 0x1E620820u, arm64_fmul(&w, ARM64_D0, ARM64_D1, ARM64_D2));
    CHECK_ONE("fdiv d0, d1, d2", 0x1E621820u, arm64_fdiv(&w, ARM64_D0, ARM64_D1, ARM64_D2));
    CHECK_ONE("fneg d0, d1", 0x1E614020u, arm64_fneg(&w, ARM64_D0, ARM64_D1));
    CHECK_ONE("fcmp d0, d1", 0x1E612000u, arm64_fcmp(&w, ARM64_D0, ARM64_D1));
    CHECK_ONE("scvtf d0, x9", 0x9E620120u, arm64_scvtf(&w, ARM64_D0, ARM64_X9, true));
    CHECK_ONE("scvtf d0, w9", 0x1E620120u, arm64_scvtf(&w, ARM64_D0, ARM64_X9, false));
    CHECK_ONE("ucvtf d0, x9", 0x9E630120u, arm64_ucvtf(&w, ARM64_D0, ARM64_X9, true));
    CHECK_ONE("fcvtzs x9, d0", 0x9E780009u, arm64_fcvtzs(&w, ARM64_X9, ARM64_D0, true));
    CHECK_ONE("fcvtzs w9, d0", 0x1E780009u, arm64_fcvtzs(&w, ARM64_X9, ARM64_D0, false));
    CHECK_ONE("fcvtzu x9, d0", 0x9E790009u, arm64_fcvtzu(&w, ARM64_X9, ARM64_D0, true));
    CHECK_ONE("ldr d0, [sp, #8]", 0xFD4007E0u, arm64_ldr_f64(&w, ARM64_D0, ARM64_SP, 8));
    CHECK_ONE("str d0, [sp, #8]", 0xFD0007E0u, arm64_str_f64(&w, ARM64_D0, ARM64_SP, 8));
    CHECK_ONE("ldr d0, [x9]", 0xFD400120u, arm64_ldr_f64(&w, ARM64_D0, ARM64_X9, 0));
    CHECK_ONE("str d0, [x9]", 0xFD000120u, arm64_str_f64(&w, ARM64_D0, ARM64_X9, 0));
    CHECK_ONE("nop", 0xD503201Fu, arm64_nop(&w));

    {
        const uint32_t want[4] = {0xD29BDE00u, 0xF2B35780u, 0xF2CACF00u, 0xF2E24680u};
        int n = arm64_mov_imm(out, ARM64_X0, 0x123456789ABCDEF0ULL, true);
        seq("mov_imm x0, #0x123456789ABCDEF0", n, out, 4, want);
    }
    {
        const uint32_t want[2] = {0x528ACF01u, 0x72A24681u};
        int n = arm64_mov_imm(out, ARM64_X1, 0x12345678ULL, false);
        seq("mov_imm w1, #0x12345678", n, out, 2, want);
    }
    {
        const uint32_t want[1] = {0xD2800002u};
        int n = arm64_mov_imm(out, ARM64_X2, 0, true);
        seq("mov_imm x2, #0", n, out, 1, want);
    }
    {
        const uint32_t want[2] = {0xA9BF7BFDu, 0x910003FDu};
        int n = arm64_prologue(out, 0);
        seq("prologue frame 0", n, out, 2, want);
    }
    {
        const uint32_t want[3] = {0xA9BF7BFDu, 0x910003FDu, 0xD10083FFu};
        int n = arm64_prologue(out, 32);
        seq("prologue frame 32", n, out, 3, want);
    }
    {
        const uint32_t want[2] = {0xA8C17BFDu, 0xD65F03C0u};
        int n = arm64_epilogue(out, 0);
        seq("epilogue frame 0", n, out, 2, want);
    }
    {
        const uint32_t want[3] = {0x910083FFu, 0xA8C17BFDu, 0xD65F03C0u};
        int n = arm64_epilogue(out, 32);
        seq("epilogue frame 32", n, out, 3, want);
    }

    refused("movz shift 8", arm64_movz(&w, ARM64_X0, 1, 8, true));
    refused("movz w0 shift 32", arm64_movz(&w, ARM64_X0, 1, 32, false));
    refused("add imm 4096", arm64_add_imm(&w, ARM64_X0, ARM64_X1, 4096, false, true));
    refused("add reg sp", arm64_add_reg(&w, ARM64_X0, ARM64_SP, ARM64_X1, true));
    refused("cmp imm 4096", arm64_cmp_imm(&w, ARM64_X0, 4096, false, true));
    refused("b.cond misaligned", arm64_b_cond(&w, ARM64_COND_EQ, 2));
    refused("b.cond too far", arm64_b_cond(&w, ARM64_COND_EQ, 4 * 262144));
    refused("cbz sp", arm64_cbz(&w, ARM64_SP, 0, true));
    refused("ldr size 3", arm64_ldr(&w, ARM64_X0, ARM64_X1, 0, 3));
    refused("str offset out of range", arm64_str(&w, ARM64_X0, ARM64_X1, 32776, 8));
    refused("stp misaligned", arm64_stp(&w, ARM64_X19, ARM64_X20, ARM64_SP, 4, ARM64_PAIR_OFFSET, true));
    refused("mov_imm 32 high bits", arm64_mov_imm(out, ARM64_X0, 0x100000000ULL, false) != 0);
    refused("prologue frame misaligned", arm64_prologue(out, 8) != 0);
    refused("prologue frame too large", arm64_prologue(out, 4096) != 0);
    refused("ldr d0 misaligned", arm64_ldr_f64(&w, ARM64_D0, ARM64_X1, 4));
    refused("str d0 negative", arm64_str_f64(&w, ARM64_D0, ARM64_SP, -8));
    refused("fadd invalid vreg", arm64_fadd(&w, (Arm64VReg)32, ARM64_D0, ARM64_D1));

    if (failures) {
        fprintf(stderr, "arm64_tests: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("arm64_tests: %d checks passed\n", checks);
    return 0;
}
