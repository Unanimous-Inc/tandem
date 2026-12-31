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

bool arm64_msub(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm,
                Arm64Reg ra, bool is64) {
    if (!reg_ok(rd, false) || !reg_ok(rn, false) || !reg_ok(rm, false) ||
        !reg_ok(ra, false)) return false;
    *out = (is64 ? 0x9B008000u : 0x1B008000u) |
           (reg_field(rm) << 16) | (reg_field(ra) << 10) |
           (reg_field(rn) << 5) | reg_field(rd);
    return true;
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

bool arm64_cmp_imm(uint32_t *out, Arm64Reg rn, uint32_t imm12, bool shift12, bool is64) {
    if (!reg_ok(rn, true)) return false;
    if (imm12 > 4095u) return false;
    *out = (is64 ? 0xF1000000u : 0x71000000u) |
           ((shift12 ? 1u : 0u) << 22) | (imm12 << 10) |
           (reg_field(rn) << 5) | 31u;
    return true;
}

bool arm64_cmp_reg(uint32_t *out, Arm64Reg rn, Arm64Reg rm, bool is64) {
    if (!reg_ok(rn, false) || !reg_ok(rm, false)) return false;
    *out = (is64 ? 0xEB000000u : 0x6B000000u) |
           (reg_field(rm) << 16) | (reg_field(rn) << 5) | 31u;
    return true;
}

static bool branch_imm19(int64_t byte_offset, uint32_t *imm19) {
    if ((byte_offset % 4) != 0) return false;
    int64_t words = byte_offset / 4;
    if (words < -262144 || words > 262143) return false;
    *imm19 = (uint32_t)words & 0x7FFFFu;
    return true;
}

static bool branch_imm26(int64_t byte_offset, uint32_t *imm26) {
    if ((byte_offset % 4) != 0) return false;
    int64_t words = byte_offset / 4;
    if (words < -33554432 || words > 33554431) return false;
    *imm26 = (uint32_t)words & 0x3FFFFFFu;
    return true;
}

bool arm64_b_cond(uint32_t *out, Arm64Cond cond, int64_t byte_offset) {
    if ((int)cond < 0 || (int)cond > 15) return false;
    uint32_t imm19;
    if (!branch_imm19(byte_offset, &imm19)) return false;
    *out = 0x54000000u | (imm19 << 5) | (uint32_t)cond;
    return true;
}

bool arm64_cbz(uint32_t *out, Arm64Reg rt, int64_t byte_offset, bool is64) {
    if (!reg_ok(rt, false)) return false;
    uint32_t imm19;
    if (!branch_imm19(byte_offset, &imm19)) return false;
    *out = (is64 ? 0xB4000000u : 0x34000000u) |
           (imm19 << 5) | reg_field(rt);
    return true;
}

bool arm64_cbnz(uint32_t *out, Arm64Reg rt, int64_t byte_offset, bool is64) {
    if (!reg_ok(rt, false)) return false;
    uint32_t imm19;
    if (!branch_imm19(byte_offset, &imm19)) return false;
    *out = (is64 ? 0xB5000000u : 0x35000000u) |
           (imm19 << 5) | reg_field(rt);
    return true;
}

bool arm64_b(uint32_t *out, int64_t byte_offset) {
    uint32_t imm26;
    if (!branch_imm26(byte_offset, &imm26)) return false;
    *out = 0x14000000u | imm26;
    return true;
}

bool arm64_bl(uint32_t *out, int64_t byte_offset) {
    uint32_t imm26;
    if (!branch_imm26(byte_offset, &imm26)) return false;
    *out = 0x94000000u | imm26;
    return true;
}

bool arm64_blr(uint32_t *out, Arm64Reg rn) {
    if (!reg_ok(rn, false)) return false;
    *out = 0xD63F0000u | (reg_field(rn) << 5);
    return true;
}

bool arm64_br(uint32_t *out, Arm64Reg rn) {
    if (!reg_ok(rn, false)) return false;
    *out = 0xD61F0000u | (reg_field(rn) << 5);
    return true;
}

bool arm64_ret(uint32_t *out) {
    return arm64_ret_reg(out, ARM64_X30);
}

bool arm64_ret_reg(uint32_t *out, Arm64Reg rn) {
    if (!reg_ok(rn, false)) return false;
    *out = 0xD65F0000u | (reg_field(rn) << 5);
    return true;
}

static bool load_store(uint32_t *out, Arm64Reg rt, Arm64Reg rn,
                       int64_t offset, int size, bool load) {
    if (size != 1 && size != 2 && size != 4 && size != 8) return false;
    if (!reg_ok(rt, false) || !reg_ok(rn, true)) return false;
    int log2 = size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3;
    if (offset >= 0) {
        int64_t scaled = offset / size;
        if (offset % size == 0 && scaled <= 4095) {
            uint32_t base = load ? 0x39400000u : 0x39000000u;
            *out = ((uint32_t)log2 << 30) | base |
                   ((uint32_t)scaled << 10) |
                   (reg_field(rn) << 5) | reg_field(rt);
            return true;
        }
    }
    if (offset >= -256 && offset <= 255) {
        uint32_t base = load ? 0x38400000u : 0x38000000u;
        *out = ((uint32_t)log2 << 30) | base |
               (((uint32_t)offset & 0x1FFu) << 12) |
               (reg_field(rn) << 5) | reg_field(rt);
        return true;
    }
    return false;
}

bool arm64_ldr(uint32_t *out, Arm64Reg rt, Arm64Reg rn, int64_t byte_offset, int size) {
    return load_store(out, rt, rn, byte_offset, size, true);
}

bool arm64_str(uint32_t *out, Arm64Reg rt, Arm64Reg rn, int64_t byte_offset, int size) {
    return load_store(out, rt, rn, byte_offset, size, false);
}

static bool pair(uint32_t *out, bool load, Arm64Reg rt1, Arm64Reg rt2, Arm64Reg rn,
                 int64_t offset, Arm64PairMode mode, bool is64) {
    if (!reg_ok(rt1, false) || !reg_ok(rt2, false) || !reg_ok(rn, true)) return false;
    if ((int)mode < ARM64_PAIR_OFFSET || (int)mode > ARM64_PAIR_POST) return false;
    int scale = is64 ? 8 : 4;
    if ((offset % scale) != 0) return false;
    int64_t scaled = offset / scale;
    if (scaled < -64 || scaled > 63) return false;
    uint32_t mode_bits = (mode == ARM64_PAIR_OFFSET ? 2u :
                          mode == ARM64_PAIR_POST ? 1u : 3u) << 23;
    uint32_t opc = is64 ? (2u << 30) : 0u;
    *out = opc | (0x5u << 27) | mode_bits | (load ? (1u << 22) : 0u) |
           (((uint32_t)scaled & 0x7Fu) << 15) |
           (reg_field(rt2) << 10) | (reg_field(rn) << 5) | reg_field(rt1);
    return true;
}

bool arm64_stp(uint32_t *out, Arm64Reg rt1, Arm64Reg rt2, Arm64Reg rn,
               int64_t byte_offset, Arm64PairMode mode, bool is64) {
    return pair(out, false, rt1, rt2, rn, byte_offset, mode, is64);
}

bool arm64_ldp(uint32_t *out, Arm64Reg rt1, Arm64Reg rt2, Arm64Reg rn,
               int64_t byte_offset, Arm64PairMode mode, bool is64) {
    return pair(out, true, rt1, rt2, rn, byte_offset, mode, is64);
}

int arm64_prologue(uint32_t out[4], uint32_t frame_bytes) {
    if ((frame_bytes % 16) != 0 || frame_bytes > 4095u) return 0;
    uint32_t w;
    if (!arm64_stp(&w, ARM64_X29, ARM64_X30, ARM64_SP, -16, ARM64_PAIR_PRE, true)) return 0;
    out[0] = w;
    if (!arm64_mov_reg(&w, ARM64_X29, ARM64_SP, true)) return 0;
    out[1] = w;
    if (frame_bytes == 0) return 2;
    if (!arm64_sub_imm(&w, ARM64_SP, ARM64_SP, frame_bytes, false, true)) return 0;
    out[2] = w;
    return 3;
}

int arm64_epilogue(uint32_t out[4], uint32_t frame_bytes) {
    if ((frame_bytes % 16) != 0 || frame_bytes > 4095u) return 0;
    int n = 0;
    uint32_t w;
    if (frame_bytes != 0) {
        if (!arm64_add_imm(&w, ARM64_SP, ARM64_SP, frame_bytes, false, true)) return 0;
        out[n++] = w;
    }
    if (!arm64_ldp(&w, ARM64_X29, ARM64_X30, ARM64_SP, 16, ARM64_PAIR_POST, true)) return 0;
    out[n++] = w;
    if (!arm64_ret(&w)) return 0;
    out[n++] = w;
    return n;
}

static bool vreg_ok(Arm64VReg r) {
    int v = (int)r;
    return v >= 0 && v <= 31;
}

static uint32_t vreg_field(Arm64VReg r) {
    return (uint32_t)r;
}

static bool fp2src(uint32_t *out, uint32_t base, Arm64VReg rd, Arm64VReg rn,
                   Arm64VReg rm) {
    if (!vreg_ok(rd) || !vreg_ok(rn) || !vreg_ok(rm)) return false;
    *out = base | (vreg_field(rm) << 16) | (vreg_field(rn) << 5) | vreg_field(rd);
    return true;
}

bool arm64_fadd(uint32_t *out, Arm64VReg rd, Arm64VReg rn, Arm64VReg rm) {
    return fp2src(out, 0x1E602800u, rd, rn, rm);
}

bool arm64_fsub(uint32_t *out, Arm64VReg rd, Arm64VReg rn, Arm64VReg rm) {
    return fp2src(out, 0x1E603800u, rd, rn, rm);
}

bool arm64_fmul(uint32_t *out, Arm64VReg rd, Arm64VReg rn, Arm64VReg rm) {
    return fp2src(out, 0x1E600800u, rd, rn, rm);
}

bool arm64_fdiv(uint32_t *out, Arm64VReg rd, Arm64VReg rn, Arm64VReg rm) {
    return fp2src(out, 0x1E601800u, rd, rn, rm);
}

bool arm64_fneg(uint32_t *out, Arm64VReg rd, Arm64VReg rn) {
    if (!vreg_ok(rd) || !vreg_ok(rn)) return false;
    *out = 0x1E614000u | (vreg_field(rn) << 5) | vreg_field(rd);
    return true;
}

bool arm64_fcmp(uint32_t *out, Arm64VReg rn, Arm64VReg rm) {
    if (!vreg_ok(rn) || !vreg_ok(rm)) return false;
    *out = 0x1E602000u | (vreg_field(rm) << 16) | (vreg_field(rn) << 5);
    return true;
}

static bool int_to_fp(uint32_t *out, uint32_t base64, uint32_t base32,
                      Arm64VReg rd, Arm64Reg rn, bool is64) {
    if (!vreg_ok(rd) || !reg_ok(rn, false)) return false;
    *out = (is64 ? base64 : base32) | (reg_field(rn) << 5) | vreg_field(rd);
    return true;
}

bool arm64_scvtf(uint32_t *out, Arm64VReg rd, Arm64Reg rn, bool is64) {
    return int_to_fp(out, 0x9E620000u, 0x1E620000u, rd, rn, is64);
}

bool arm64_ucvtf(uint32_t *out, Arm64VReg rd, Arm64Reg rn, bool is64) {
    return int_to_fp(out, 0x9E630000u, 0x1E630000u, rd, rn, is64);
}

static bool fp_to_int(uint32_t *out, uint32_t base64, uint32_t base32,
                      Arm64Reg rd, Arm64VReg rn, bool is64) {
    if (!reg_ok(rd, false) || !vreg_ok(rn)) return false;
    *out = (is64 ? base64 : base32) | (vreg_field(rn) << 5) | reg_field(rd);
    return true;
}

bool arm64_fcvtzs(uint32_t *out, Arm64Reg rd, Arm64VReg rn, bool is64) {
    return fp_to_int(out, 0x9E780000u, 0x1E780000u, rd, rn, is64);
}

bool arm64_fcvtzu(uint32_t *out, Arm64Reg rd, Arm64VReg rn, bool is64) {
    return fp_to_int(out, 0x9E790000u, 0x1E790000u, rd, rn, is64);
}

static bool fp_load_store(uint32_t *out, Arm64VReg rt, Arm64Reg rn,
                          int64_t byte_offset, bool load) {
    if (!vreg_ok(rt) || !reg_ok(rn, true)) return false;
    if (byte_offset < 0 || (byte_offset % 8) != 0) return false;
    int64_t scaled = byte_offset / 8;
    if (scaled > 4095) return false;
    *out = (load ? 0xFD400000u : 0xFD000000u) |
           ((uint32_t)scaled << 10) |
           (reg_field(rn) << 5) | vreg_field(rt);
    return true;
}

bool arm64_ldr_f64(uint32_t *out, Arm64VReg rt, Arm64Reg rn, int64_t byte_offset) {
    return fp_load_store(out, rt, rn, byte_offset, true);
}

bool arm64_str_f64(uint32_t *out, Arm64VReg rt, Arm64Reg rn, int64_t byte_offset) {
    return fp_load_store(out, rt, rn, byte_offset, false);
}

bool arm64_nop(uint32_t *out) {
    *out = 0xD503201Fu;
    return true;
}
