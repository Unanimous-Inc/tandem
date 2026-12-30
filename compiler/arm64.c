// Tandem's own arm64 (AArch64) instruction encoder.
//
// Every form the own backend needs emits one little-endian 32-bit instruction
// word. The checks are part of the encoder: a register the form does not
// accept, an immediate outside the field, a misaligned branch or a scaled
// offset that does not divide by the access size is refused instead of being
// silently truncated. The unit test in tests/arm64_test.c pins the encodings
// against known-good words assembled by llvm-mc.

#include "arm64.h"

static bool reg_ok(Arm64Reg r, bool allow_sp) {
    if (r == ARM64_SP) return allow_sp;
    int v = (int)r;
    return v >= 0 && v <= 31;
}

static uint32_t reg_field(Arm64Reg r) {
    if (r == ARM64_SP) return 31u;
    if (r == ARM64_XZR) return 31u;
    return (uint32_t)r;
}

static bool mov_imm_common(uint32_t *out, uint32_t base64, uint32_t base32,
                           Arm64Reg rd, uint16_t imm16, int shift, bool is64) {
    if (!reg_ok(rd, false)) return false;
    if (shift != 0 && shift != 16 && shift != 32 && shift != 48) return false;
    if (!is64 && shift > 16) return false;
    uint32_t hw = (uint32_t)(shift / 16);
    *out = (is64 ? base64 : base32) | (hw << 21) | ((uint32_t)imm16 << 5) | reg_field(rd);
    return true;
}

bool arm64_movz(uint32_t *out, Arm64Reg rd, uint16_t imm16, int shift, bool is64) {
    return mov_imm_common(out, 0xD2800000u, 0x52800000u, rd, imm16, shift, is64);
}

bool arm64_movk(uint32_t *out, Arm64Reg rd, uint16_t imm16, int shift, bool is64) {
    return mov_imm_common(out, 0xF2800000u, 0x72800000u, rd, imm16, shift, is64);
}

bool arm64_movn(uint32_t *out, Arm64Reg rd, uint16_t imm16, int shift, bool is64) {
    return mov_imm_common(out, 0x92800000u, 0x12800000u, rd, imm16, shift, is64);
}

bool arm64_mov_reg(uint32_t *out, Arm64Reg rd, Arm64Reg rm, bool is64) {
    if (!reg_ok(rd, true) || !reg_ok(rm, true)) return false;
    if (rd == ARM64_SP || rm == ARM64_SP) {
        // MOV to or from SP is the ADD-immediate form with the zero immediate.
        if (!reg_ok(rd, true) || !reg_ok(rm, true)) return false;
        *out = (is64 ? 0x91000000u : 0x11000000u) |
               (reg_field(rm) << 5) | reg_field(rd);
        return true;
    }
    *out = (is64 ? 0xAA000000u : 0x2A000000u) |
           (reg_field(rm) << 16) | (31u << 5) | reg_field(rd);
    return true;
}

int arm64_mov_imm(uint32_t out[4], Arm64Reg rd, uint64_t imm, bool is64) {
    if (!reg_ok(rd, false)) return 0;
    if (!is64 && (imm >> 32) != 0) return 0;
    uint32_t w[4];
    int n = 0;
    uint16_t first = (uint16_t)(imm & 0xFFFFu);
    if (!arm64_movz(&w[n], rd, first, 0, is64)) return 0;
    n++;
    int chunks = is64 ? 4 : 2;
    for (int i = 1; i < chunks; i++) {
        uint16_t part = (uint16_t)((imm >> (16 * i)) & 0xFFFFu);
        if (part == 0) continue;
        if (!arm64_movk(&w[n], rd, part, 16 * i, is64)) return 0;
        n++;
    }
    for (int i = 0; i < n; i++) out[i] = w[i];
    return n;
}

bool arm64_add_imm(uint32_t *out, Arm64Reg rd, Arm64Reg rn, uint32_t imm12,
                   bool shift12, bool is64) {
    if (!reg_ok(rd, true) || !reg_ok(rn, true)) return false;
    if (imm12 > 4095u) return false;
    *out = (is64 ? 0x91000000u : 0x11000000u) |
           ((shift12 ? 1u : 0u) << 22) | (imm12 << 10) |
           (reg_field(rn) << 5) | reg_field(rd);
    return true;
}

bool arm64_add_reg(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64) {
    if (!reg_ok(rd, false) || !reg_ok(rn, false) || !reg_ok(rm, false)) return false;
    *out = (is64 ? 0x8B000000u : 0x0B000000u) |
           (reg_field(rm) << 16) | (reg_field(rn) << 5) | reg_field(rd);
    return true;
}

bool arm64_sub_imm(uint32_t *out, Arm64Reg rd, Arm64Reg rn, uint32_t imm12,
                   bool shift12, bool is64) {
    if (!reg_ok(rd, true) || !reg_ok(rn, true)) return false;
    if (imm12 > 4095u) return false;
    *out = (is64 ? 0xD1000000u : 0x51000000u) |
           ((shift12 ? 1u : 0u) << 22) | (imm12 << 10) |
           (reg_field(rn) << 5) | reg_field(rd);
    return true;
}

bool arm64_sub_reg(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64) {
    if (!reg_ok(rd, false) || !reg_ok(rn, false) || !reg_ok(rm, false)) return false;
    *out = (is64 ? 0xCB000000u : 0x4B000000u) |
           (reg_field(rm) << 16) | (reg_field(rn) << 5) | reg_field(rd);
    return true;
}

bool arm64_mul(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64) {
    if (!reg_ok(rd, false) || !reg_ok(rn, false) || !reg_ok(rm, false)) return false;
    *out = (is64 ? 0x9B000000u : 0x1B000000u) |
           (reg_field(rm) << 16) | (31u << 10) |
           (reg_field(rn) << 5) | reg_field(rd);
    return true;
}

static bool dp2src(uint32_t *out, uint32_t base64, uint32_t base32,
                   Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64) {
    if (!reg_ok(rd, false) || !reg_ok(rn, false) || !reg_ok(rm, false)) return false;
    *out = (is64 ? base64 : base32) |
           (reg_field(rm) << 16) | (reg_field(rn) << 5) | reg_field(rd);
    return true;
}

bool arm64_sdiv(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64) {
    return dp2src(out, 0x9AC00C00u, 0x1AC00C00u, rd, rn, rm, is64);
}

bool arm64_udiv(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64) {
    return dp2src(out, 0x9AC00800u, 0x1AC00800u, rd, rn, rm, is64);
}

bool arm64_lslv(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64) {
    return dp2src(out, 0x9AC02000u, 0x1AC02000u, rd, rn, rm, is64);
}

bool arm64_lsrv(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64) {
    return dp2src(out, 0x9AC02400u, 0x1AC02400u, rd, rn, rm, is64);
}

bool arm64_asrv(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64) {
    return dp2src(out, 0x9AC02800u, 0x1AC02800u, rd, rn, rm, is64);
}

bool arm64_and_reg(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64) {
    if (!reg_ok(rd, false) || !reg_ok(rn, false) || !reg_ok(rm, false)) return false;
    *out = (is64 ? 0x8A000000u : 0x0A000000u) |
           (reg_field(rm) << 16) | (reg_field(rn) << 5) | reg_field(rd);
    return true;
}

bool arm64_orr_reg(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64) {
    if (!reg_ok(rd, false) || !reg_ok(rn, false) || !reg_ok(rm, false)) return false;
    *out = (is64 ? 0xAA000000u : 0x2A000000u) |
           (reg_field(rm) << 16) | (reg_field(rn) << 5) | reg_field(rd);
    return true;
}

bool arm64_eor_reg(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64) {
    if (!reg_ok(rd, false) || !reg_ok(rn, false) || !reg_ok(rm, false)) return false;
    *out = (is64 ? 0xCA000000u : 0x4A000000u) |
           (reg_field(rm) << 16) | (reg_field(rn) << 5) | reg_field(rd);
    return true;
}
