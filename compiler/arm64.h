// Tandem's own arm64 (AArch64) instruction encoder.
//
// It is the arm64 half of the own backend's instruction layer: checked
// encoders for the forms the IR needs (moves and immediates, integer
// arithmetic and bitwise operations, comparisons and branches, loads and
// stores, calls and returns, and the prologue/epilogue shape). Every encoder
// returns false when an operand cannot be represented instead of emitting a
// different instruction. The module emits instruction words only; it does not
// select instructions, allocate frames or write objects. It also encodes the
// scalar f64 forms: arithmetic, comparisons, conversions and D-register
// loads/stores.

#ifndef TANDEM_ARM64_H
#define TANDEM_ARM64_H

#include <stdbool.h>
#include <stdint.h>

// Register numbers match the architecture's low five bits. ARM64_XZR is the
// zero register (31) and ARM64_SP is the stack pointer (also encoded as 31
// where the instruction accepts SP). Functions that do not accept SP refuse it.
typedef enum {
    ARM64_X0 = 0,
    ARM64_X1, ARM64_X2, ARM64_X3, ARM64_X4, ARM64_X5, ARM64_X6, ARM64_X7,
    ARM64_X8, ARM64_X9, ARM64_X10, ARM64_X11, ARM64_X12, ARM64_X13, ARM64_X14,
    ARM64_X15, ARM64_X16, ARM64_X17, ARM64_X18, ARM64_X19, ARM64_X20, ARM64_X21,
    ARM64_X22, ARM64_X23, ARM64_X24, ARM64_X25, ARM64_X26, ARM64_X27, ARM64_X28,
    ARM64_X29, ARM64_X30,
    ARM64_XZR = 31,
    ARM64_SP = 32
} Arm64Reg;

// Floating-point registers use the V-register low five bits; only D0-D31 are
// needed by the scalar f64 lowering.
typedef enum {
    ARM64_D0 = 0, ARM64_D1, ARM64_D2, ARM64_D3, ARM64_D4, ARM64_D5, ARM64_D6, ARM64_D7,
    ARM64_D8, ARM64_D9, ARM64_D10, ARM64_D11, ARM64_D12, ARM64_D13, ARM64_D14,
    ARM64_D15, ARM64_D16, ARM64_D17, ARM64_D18, ARM64_D19, ARM64_D20, ARM64_D21,
    ARM64_D22, ARM64_D23, ARM64_D24, ARM64_D25, ARM64_D26, ARM64_D27, ARM64_D28,
    ARM64_D29, ARM64_D30, ARM64_D31
} Arm64VReg;

// The low four bits of a B.cond instruction.
typedef enum {
    ARM64_COND_EQ = 0,
    ARM64_COND_NE = 1,
    ARM64_COND_CS = 2,
    ARM64_COND_CC = 3,
    ARM64_COND_MI = 4,
    ARM64_COND_PL = 5,
    ARM64_COND_VS = 6,
    ARM64_COND_VC = 7,
    ARM64_COND_HI = 8,
    ARM64_COND_LS = 9,
    ARM64_COND_GE = 10,
    ARM64_COND_LT = 11,
    ARM64_COND_GT = 12,
    ARM64_COND_LE = 13,
    ARM64_COND_AL = 14,
    ARM64_COND_NV = 15
} Arm64Cond;

// Index mode for a load/store pair.
typedef enum {
    ARM64_PAIR_OFFSET = 0,
    ARM64_PAIR_PRE = 1,
    ARM64_PAIR_POST = 2
} Arm64PairMode;

bool arm64_movz(uint32_t *out, Arm64Reg rd, uint16_t imm16, int shift, bool is64);
bool arm64_movk(uint32_t *out, Arm64Reg rd, uint16_t imm16, int shift, bool is64);
bool arm64_movn(uint32_t *out, Arm64Reg rd, uint16_t imm16, int shift, bool is64);
bool arm64_mov_reg(uint32_t *out, Arm64Reg rd, Arm64Reg rm, bool is64);
int arm64_mov_imm(uint32_t out[4], Arm64Reg rd, uint64_t imm, bool is64);

bool arm64_add_imm(uint32_t *out, Arm64Reg rd, Arm64Reg rn, uint32_t imm12, bool shift12, bool is64);
bool arm64_add_reg(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64);
bool arm64_sub_imm(uint32_t *out, Arm64Reg rd, Arm64Reg rn, uint32_t imm12, bool shift12, bool is64);
bool arm64_sub_reg(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64);
bool arm64_mul(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64);
bool arm64_sdiv(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64);
bool arm64_udiv(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64);
bool arm64_msub(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, Arm64Reg ra, bool is64);
bool arm64_and_reg(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64);
bool arm64_orr_reg(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64);
bool arm64_eor_reg(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64);
bool arm64_lslv(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64);
bool arm64_lsrv(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64);
bool arm64_asrv(uint32_t *out, Arm64Reg rd, Arm64Reg rn, Arm64Reg rm, bool is64);

bool arm64_cmp_imm(uint32_t *out, Arm64Reg rn, uint32_t imm12, bool shift12, bool is64);
bool arm64_cmp_reg(uint32_t *out, Arm64Reg rn, Arm64Reg rm, bool is64);
bool arm64_b_cond(uint32_t *out, Arm64Cond cond, int64_t byte_offset);
bool arm64_cbz(uint32_t *out, Arm64Reg rt, int64_t byte_offset, bool is64);
bool arm64_cbnz(uint32_t *out, Arm64Reg rt, int64_t byte_offset, bool is64);
bool arm64_b(uint32_t *out, int64_t byte_offset);
bool arm64_bl(uint32_t *out, int64_t byte_offset);
bool arm64_blr(uint32_t *out, Arm64Reg rn);
bool arm64_br(uint32_t *out, Arm64Reg rn);
bool arm64_ret(uint32_t *out);
bool arm64_ret_reg(uint32_t *out, Arm64Reg rn);

// A load/store width is its byte size: 1, 2, 4 or 8. The unsigned-offset
// encoding is used when the offset fits it; otherwise an unscaled LDUR/STUR
// is used when the signed 9-bit offset fits.
bool arm64_ldr(uint32_t *out, Arm64Reg rt, Arm64Reg rn, int64_t byte_offset, int size);
bool arm64_str(uint32_t *out, Arm64Reg rt, Arm64Reg rn, int64_t byte_offset, int size);

bool arm64_stp(uint32_t *out, Arm64Reg rt1, Arm64Reg rt2, Arm64Reg rn,
               int64_t byte_offset, Arm64PairMode mode, bool is64);
bool arm64_ldp(uint32_t *out, Arm64Reg rt1, Arm64Reg rt2, Arm64Reg rn,
               int64_t byte_offset, Arm64PairMode mode, bool is64);

// The standard frame shape: stp x29, x30, [sp, #-16]!; mov x29, sp; optional
// sub sp, sp, #frame. The epilogue reverses it and returns through x30.
// frame_bytes must be a multiple of 16 and at most 4095.
int arm64_prologue(uint32_t out[4], uint32_t frame_bytes);
int arm64_epilogue(uint32_t out[4], uint32_t frame_bytes);

bool arm64_fadd(uint32_t *out, Arm64VReg rd, Arm64VReg rn, Arm64VReg rm);
bool arm64_fsub(uint32_t *out, Arm64VReg rd, Arm64VReg rn, Arm64VReg rm);
bool arm64_fmul(uint32_t *out, Arm64VReg rd, Arm64VReg rn, Arm64VReg rm);
bool arm64_fdiv(uint32_t *out, Arm64VReg rd, Arm64VReg rn, Arm64VReg rm);
bool arm64_fneg(uint32_t *out, Arm64VReg rd, Arm64VReg rn);
bool arm64_fcmp(uint32_t *out, Arm64VReg rn, Arm64VReg rm);
bool arm64_scvtf(uint32_t *out, Arm64VReg rd, Arm64Reg rn, bool is64);
bool arm64_ucvtf(uint32_t *out, Arm64VReg rd, Arm64Reg rn, bool is64);
bool arm64_fcvtzs(uint32_t *out, Arm64Reg rd, Arm64VReg rn, bool is64);
bool arm64_fcvtzu(uint32_t *out, Arm64Reg rd, Arm64VReg rn, bool is64);
bool arm64_ldr_f64(uint32_t *out, Arm64VReg rt, Arm64Reg rn, int64_t byte_offset);
bool arm64_str_f64(uint32_t *out, Arm64VReg rt, Arm64Reg rn, int64_t byte_offset);

bool arm64_nop(uint32_t *out);

#endif
