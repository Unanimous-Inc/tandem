// Tandem's x86-64 instruction encoder, decoder, listing and AT&T assembler.
//
// The forms table below is the whole instruction set the own backend emits for
// the integer core (S2). Every row names its operand shapes and its encoding
// recipe; `find_form` matches operands against the rows in order, so a short
// immediate form (83 /digit ib) is tried before its 32-bit twin (81 /digit id)
// and the encoder emits what GNU as would. Anything no row can encode is
// refused with a sentence, never a silently wrong byte.

#define _GNU_SOURCE
#include "x64asm.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

// ---- operand constructors ------------------------------------------------

static X64Op blank_op(void) {
    X64Op o;
    memset(&o, 0, sizeof o);
    o.kind = X64_OP_NONE;
    o.reg = X64_REG_NONE;
    o.base = X64_REG_NONE;
    o.index = X64_REG_NONE;
    o.scale = 1;
    return o;
}

X64Op x64_reg(X64Reg reg, int size) {
    X64Op o = blank_op();
    o.kind = X64_OP_REG;
    o.reg = reg;
    o.size = size;
    return o;
}

X64Op x64_imm(int64_t value) {
    X64Op o = blank_op();
    o.kind = X64_OP_IMM;
    o.imm = value;
    return o;
}

X64Op x64_mem(X64Reg base, int64_t disp, int size) {
    X64Op o = blank_op();
    o.kind = X64_OP_MEM;
    o.base = base;
    o.disp = disp;
    o.size = size;
    return o;
}

X64Op x64_mem_sib(X64Reg base, X64Reg index, int scale, int64_t disp, int size) {
    X64Op o = x64_mem(base, disp, size);
    o.index = index;
    o.scale = scale;
    return o;
}

X64Op x64_rip(int64_t disp, int size) {
    X64Op o = x64_mem(X64_REG_NONE, disp, size);
    o.rip = 1;
    return o;
}

X64Op x64_rip_label(const char *label, int size) {
    X64Op o = x64_rip(0, size);
    o.label = label;
    return o;
}

X64Op x64_label(const char *label) {
    X64Op o = blank_op();
    o.kind = X64_OP_LABEL;
    o.label = label;
    return o;
}

X64Insn x64_insn0(X64Mnem op) {
    X64Insn in;
    memset(&in, 0, sizeof in);
    in.op = op;
    for (int i = 0; i < 3; i++) in.ops[i] = blank_op();
    return in;
}

X64Insn x64_insn1(X64Mnem op, X64Op a) {
    X64Insn in = x64_insn0(op);
    in.ops[0] = a;
    in.nops = 1;
    return in;
}

X64Insn x64_insn2(X64Mnem op, X64Op a, X64Op b) {
    X64Insn in = x64_insn0(op);
    in.ops[0] = a;
    in.ops[1] = b;
    in.nops = 2;
    return in;
}

X64Insn x64_insn3(X64Mnem op, X64Op a, X64Op b, X64Op c) {
    X64Insn in = x64_insn0(op);
    in.ops[0] = a;
    in.ops[1] = b;
    in.ops[2] = c;
    in.nops = 3;
    return in;
}

// ---- forms table ---------------------------------------------------------

enum {
    SH_NONE = 0,
    SH_REG, // a general-purpose register
    SH_XMM, // an SSE register
    SH_RM,  // register or memory
    SH_MEM, // memory only
    SH_IMM,
    SH_REL, // label or relative displacement
    SH_CL,  // %cl
};

enum {
    IMM_NONE = 0,
    IMM_8,     // signed byte: -128..127
    IMM_8U,    // byte value: -128..255
    IMM_SHIFT, // shift count: 0..255
    IMM_32,    // int32; for a 4-byte operand also allows uint32
    IMM_64,
    IMM_REL32,
};

typedef struct {
    X64Mnem op;
    uint8_t nops;
    uint8_t kind[3];
    uint16_t sz[3]; // allowed data widths per operand (0 = any)
    uint8_t tied;   // REG/RM operands share one width, in sz[0]
    uint8_t opbytes[3];
    uint8_t nop;
    int8_t digit; // /digit when reg_op < 0
    int8_t reg_op;
    int8_t rm_op;
    int8_t imm_op;
    int8_t plus_reg_op;
    uint8_t imm;
    uint8_t w; // 0 none, 1 REX.W when an operand is 8 bytes, 2 forced REX.W
    uint8_t prefix; // mandatory legacy prefix (F2/F3/66), 0 when none
} X64Form;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverride-init"
#define SB(w) (1u << (w))
#define BASE                                                                   \
    .digit = 0, .reg_op = -1, .rm_op = -1, .imm_op = -1, .plus_reg_op = -1,    \
    .imm = IMM_NONE, .prefix = 0

#define ALU_ROWS(m, base, digit_)                                              \
    { BASE, .op = m, .nops = 2, .kind = {SH_REG, SH_RM},                       \
      .sz = {SB(1), SB(1)}, .tied = 1, .opbytes = {base}, .nop = 1,            \
      .reg_op = 0, .rm_op = 1 },                                               \
    { BASE, .op = m, .nops = 2, .kind = {SH_REG, SH_RM},                       \
      .sz = {SB(4) | SB(8), SB(4) | SB(8)}, .tied = 1,                         \
      .opbytes = {base + 1}, .nop = 1, .reg_op = 0, .rm_op = 1, .w = 1 },      \
    { BASE, .op = m, .nops = 2, .kind = {SH_RM, SH_REG},                       \
      .sz = {SB(1), SB(1)}, .tied = 1, .opbytes = {base + 2}, .nop = 1,        \
      .reg_op = 1, .rm_op = 0 },                                               \
    { BASE, .op = m, .nops = 2, .kind = {SH_RM, SH_REG},                       \
      .sz = {SB(4) | SB(8), SB(4) | SB(8)}, .tied = 1,                         \
      .opbytes = {base + 3}, .nop = 1, .reg_op = 1, .rm_op = 0, .w = 1 },      \
    { BASE, .op = m, .nops = 2, .kind = {SH_IMM, SH_RM},                       \
      .sz = {0, SB(1)}, .opbytes = {0x80}, .nop = 1, .digit = digit_,          \
      .rm_op = 1, .imm_op = 0, .imm = IMM_8 },                                 \
    { BASE, .op = m, .nops = 2, .kind = {SH_IMM, SH_RM},                       \
      .sz = {0, SB(4) | SB(8)}, .tied = 1, .opbytes = {0x83}, .nop = 1,        \
      .digit = digit_, .rm_op = 1, .imm_op = 0, .imm = IMM_8, .w = 1 },        \
    { BASE, .op = m, .nops = 2, .kind = {SH_IMM, SH_RM},                       \
      .sz = {0, SB(4) | SB(8)}, .tied = 1, .opbytes = {0x81}, .nop = 1,        \
      .digit = digit_, .rm_op = 1, .imm_op = 0, .imm = IMM_32, .w = 1 }

#define SETCC_ROW(m, cc)                                                       \
    { BASE, .op = m, .nops = 1, .kind = {SH_RM}, .sz = {SB(1), 0, 0},          \
      .opbytes = {0x0F, 0x90 + (cc)}, .nop = 2, .digit = 0, .rm_op = 0 }

#define JCC_ROW(m, cc)                                                         \
    { BASE, .op = m, .nops = 1, .kind = {SH_REL}, .opbytes = {0x0F, 0x80 + (cc)}, \
      .nop = 2, .imm_op = 0, .imm = IMM_REL32 }

#define SHIFT_ROWS(m, digit_)                                                  \
    { BASE, .op = m, .nops = 2, .kind = {SH_IMM, SH_RM},                       \
      .sz = {0, SB(1)}, .opbytes = {0xC0}, .nop = 1, .digit = digit_,          \
      .rm_op = 1, .imm_op = 0, .imm = IMM_SHIFT },                             \
    { BASE, .op = m, .nops = 2, .kind = {SH_IMM, SH_RM},                       \
      .sz = {0, SB(4) | SB(8)}, .tied = 1, .opbytes = {0xC1}, .nop = 1,        \
      .digit = digit_, .rm_op = 1, .imm_op = 0, .imm = IMM_SHIFT, .w = 1 },    \
    { BASE, .op = m, .nops = 2, .kind = {SH_CL, SH_RM},                        \
      .sz = {SB(1), SB(1)}, .tied = 1, .opbytes = {0xD2}, .nop = 1,            \
      .digit = digit_, .rm_op = 1 },                                           \
    { BASE, .op = m, .nops = 2, .kind = {SH_CL, SH_RM},                        \
      .sz = {SB(1), SB(4) | SB(8)}, .tied = 1, .opbytes = {0xD3}, .nop = 1,    \
      .digit = digit_, .rm_op = 1, .w = 1 }

static const X64Form forms[] = {
    // mov (AT&T order: source, destination)
    { BASE, .op = X64_MOV, .nops = 2, .kind = {SH_REG, SH_RM},
      .sz = {SB(1), SB(1)}, .tied = 1, .opbytes = {0x88}, .nop = 1,
      .reg_op = 0, .rm_op = 1 },
    { BASE, .op = X64_MOV, .nops = 2, .kind = {SH_REG, SH_RM},
      .sz = {SB(4) | SB(8), SB(4) | SB(8)}, .tied = 1,
      .opbytes = {0x89}, .nop = 1, .reg_op = 0, .rm_op = 1, .w = 1 },
    { BASE, .op = X64_MOV, .nops = 2, .kind = {SH_RM, SH_REG},
      .sz = {SB(1), SB(1)}, .tied = 1, .opbytes = {0x8A}, .nop = 1,
      .reg_op = 1, .rm_op = 0 },
    { BASE, .op = X64_MOV, .nops = 2, .kind = {SH_RM, SH_REG},
      .sz = {SB(4) | SB(8), SB(4) | SB(8)}, .tied = 1,
      .opbytes = {0x8B}, .nop = 1, .reg_op = 1, .rm_op = 0, .w = 1 },
    { BASE, .op = X64_MOV, .nops = 2, .kind = {SH_IMM, SH_REG},
      .sz = {0, SB(1)}, .opbytes = {0xB0}, .nop = 1, .plus_reg_op = 1,
      .imm_op = 0, .imm = IMM_8U },
    { BASE, .op = X64_MOV, .nops = 2, .kind = {SH_IMM, SH_REG},
      .sz = {0, SB(4)}, .opbytes = {0xB8}, .nop = 1, .plus_reg_op = 1,
      .imm_op = 0, .imm = IMM_32 },
    { BASE, .op = X64_MOV, .nops = 2, .kind = {SH_IMM, SH_REG},
      .sz = {0, SB(8)}, .opbytes = {0xC7}, .nop = 1, .digit = 0, .rm_op = 1,
      .imm_op = 0, .imm = IMM_32, .w = 1 },
    { BASE, .op = X64_MOV, .nops = 2, .kind = {SH_IMM, SH_REG},
      .sz = {0, SB(8)}, .opbytes = {0xB8}, .nop = 1, .plus_reg_op = 1,
      .imm_op = 0, .imm = IMM_64, .w = 2 },
    { BASE, .op = X64_MOVABS, .nops = 2, .kind = {SH_IMM, SH_REG},
      .sz = {0, SB(8)}, .opbytes = {0xB8}, .nop = 1, .plus_reg_op = 1,
      .imm_op = 0, .imm = IMM_64, .w = 2 },
    { BASE, .op = X64_MOV, .nops = 2, .kind = {SH_IMM, SH_MEM},
      .sz = {0, SB(1)}, .opbytes = {0xC6}, .nop = 1, .digit = 0, .rm_op = 1,
      .imm_op = 0, .imm = IMM_8U },
    { BASE, .op = X64_MOV, .nops = 2, .kind = {SH_IMM, SH_MEM},
      .sz = {0, SB(4) | SB(8)}, .tied = 1, .opbytes = {0xC7}, .nop = 1,
      .digit = 0, .rm_op = 1, .imm_op = 0, .imm = IMM_32, .w = 1 },

    // movzx / movsx
    { BASE, .op = X64_MOVZXB, .nops = 2, .kind = {SH_RM, SH_REG},
      .sz = {SB(1), SB(4) | SB(8)}, .opbytes = {0x0F, 0xB6}, .nop = 2,
      .reg_op = 1, .rm_op = 0, .w = 1 },
    { BASE, .op = X64_MOVZXW, .nops = 2, .kind = {SH_RM, SH_REG},
      .sz = {SB(2), SB(4) | SB(8)}, .opbytes = {0x0F, 0xB7}, .nop = 2,
      .reg_op = 1, .rm_op = 0, .w = 1 },
    { BASE, .op = X64_MOVSXB, .nops = 2, .kind = {SH_RM, SH_REG},
      .sz = {SB(1), SB(4) | SB(8)}, .opbytes = {0x0F, 0xBE}, .nop = 2,
      .reg_op = 1, .rm_op = 0, .w = 1 },
    { BASE, .op = X64_MOVSXW, .nops = 2, .kind = {SH_RM, SH_REG},
      .sz = {SB(2), SB(4) | SB(8)}, .opbytes = {0x0F, 0xBF}, .nop = 2,
      .reg_op = 1, .rm_op = 0, .w = 1 },
    { BASE, .op = X64_MOVSXD, .nops = 2, .kind = {SH_RM, SH_REG},
      .sz = {SB(4), SB(8)}, .opbytes = {0x63}, .nop = 1,
      .reg_op = 1, .rm_op = 0, .w = 1 },

    // lea
    { BASE, .op = X64_LEA, .nops = 2, .kind = {SH_MEM, SH_REG},
      .sz = {0, SB(4) | SB(8)}, .opbytes = {0x8D}, .nop = 1,
      .reg_op = 1, .rm_op = 0, .w = 1 },

    // add, and, sub, xor, cmp (digit order matches the /digit field)
    ALU_ROWS(X64_ADD, 0x00, 0),
    ALU_ROWS(X64_OR, 0x08, 1),
    ALU_ROWS(X64_AND, 0x20, 4),
    ALU_ROWS(X64_SUB, 0x28, 5),
    ALU_ROWS(X64_XOR, 0x30, 6),
    ALU_ROWS(X64_CMP, 0x38, 7),

    // test
    { BASE, .op = X64_TEST, .nops = 2, .kind = {SH_RM, SH_REG},
      .sz = {SB(1), SB(1)}, .tied = 1, .opbytes = {0x84}, .nop = 1,
      .reg_op = 1, .rm_op = 0 },
    { BASE, .op = X64_TEST, .nops = 2, .kind = {SH_RM, SH_REG},
      .sz = {SB(4) | SB(8), SB(4) | SB(8)}, .tied = 1,
      .opbytes = {0x85}, .nop = 1, .reg_op = 1, .rm_op = 0, .w = 1 },
    { BASE, .op = X64_TEST, .nops = 2, .kind = {SH_IMM, SH_RM},
      .sz = {0, SB(1)}, .opbytes = {0xF6}, .nop = 1, .digit = 0, .rm_op = 1,
      .imm_op = 0, .imm = IMM_8U },
    { BASE, .op = X64_TEST, .nops = 2, .kind = {SH_IMM, SH_RM},
      .sz = {0, SB(4) | SB(8)}, .tied = 1, .opbytes = {0xF7}, .nop = 1,
      .digit = 0, .rm_op = 1, .imm_op = 0, .imm = IMM_32, .w = 1 },

    // one-operand multiply/divide and unary forms
    { BASE, .op = X64_IMUL, .nops = 1, .kind = {SH_RM},
      .sz = {SB(4) | SB(8)}, .opbytes = {0xF7}, .nop = 1, .digit = 5,
      .rm_op = 0, .w = 1 },
    { BASE, .op = X64_MUL, .nops = 1, .kind = {SH_RM},
      .sz = {SB(4) | SB(8)}, .opbytes = {0xF7}, .nop = 1, .digit = 4,
      .rm_op = 0, .w = 1 },
    { BASE, .op = X64_DIV, .nops = 1, .kind = {SH_RM},
      .sz = {SB(4) | SB(8)}, .opbytes = {0xF7}, .nop = 1, .digit = 6,
      .rm_op = 0, .w = 1 },
    { BASE, .op = X64_IDIV, .nops = 1, .kind = {SH_RM},
      .sz = {SB(4) | SB(8)}, .opbytes = {0xF7}, .nop = 1, .digit = 7,
      .rm_op = 0, .w = 1 },
    { BASE, .op = X64_NEG, .nops = 1, .kind = {SH_RM}, .sz = {SB(1)},
      .opbytes = {0xF6}, .nop = 1, .digit = 3, .rm_op = 0 },
    { BASE, .op = X64_NEG, .nops = 1, .kind = {SH_RM},
      .sz = {SB(4) | SB(8)}, .opbytes = {0xF7}, .nop = 1, .digit = 3,
      .rm_op = 0, .w = 1 },
    { BASE, .op = X64_NOT, .nops = 1, .kind = {SH_RM}, .sz = {SB(1)},
      .opbytes = {0xF6}, .nop = 1, .digit = 2, .rm_op = 0 },
    { BASE, .op = X64_NOT, .nops = 1, .kind = {SH_RM},
      .sz = {SB(4) | SB(8)}, .opbytes = {0xF7}, .nop = 1, .digit = 2,
      .rm_op = 0, .w = 1 },
    { BASE, .op = X64_INC, .nops = 1, .kind = {SH_RM}, .sz = {SB(1)},
      .opbytes = {0xFE}, .nop = 1, .digit = 0, .rm_op = 0 },
    { BASE, .op = X64_INC, .nops = 1, .kind = {SH_RM},
      .sz = {SB(4) | SB(8)}, .opbytes = {0xFF}, .nop = 1, .digit = 0,
      .rm_op = 0, .w = 1 },
    { BASE, .op = X64_DEC, .nops = 1, .kind = {SH_RM}, .sz = {SB(1)},
      .opbytes = {0xFE}, .nop = 1, .digit = 1, .rm_op = 0 },
    { BASE, .op = X64_DEC, .nops = 1, .kind = {SH_RM},
      .sz = {SB(4) | SB(8)}, .opbytes = {0xFF}, .nop = 1, .digit = 1,
      .rm_op = 0, .w = 1 },

    // two- and three-operand imul
    { BASE, .op = X64_IMUL, .nops = 2, .kind = {SH_RM, SH_REG},
      .sz = {SB(4) | SB(8), SB(4) | SB(8)}, .tied = 1,
      .opbytes = {0x0F, 0xAF}, .nop = 2, .reg_op = 1, .rm_op = 0, .w = 1 },
    { BASE, .op = X64_IMUL, .nops = 3, .kind = {SH_IMM, SH_RM, SH_REG},
      .sz = {0, SB(4) | SB(8), SB(4) | SB(8)}, .tied = 1,
      .opbytes = {0x6B}, .nop = 1, .rm_op = 1, .reg_op = 2, .imm_op = 0,
      .imm = IMM_8, .w = 1 },
    { BASE, .op = X64_IMUL, .nops = 3, .kind = {SH_IMM, SH_RM, SH_REG},
      .sz = {0, SB(4) | SB(8), SB(4) | SB(8)}, .tied = 1,
      .opbytes = {0x69}, .nop = 1, .rm_op = 1, .reg_op = 2, .imm_op = 0,
      .imm = IMM_32, .w = 1 },

    // shifts
    SHIFT_ROWS(X64_SHL, 4),
    SHIFT_ROWS(X64_SHR, 5),
    SHIFT_ROWS(X64_SAR, 7),

    // sign extension of rax into rdx
    { BASE, .op = X64_CDQ, .nops = 0, .opbytes = {0x99}, .nop = 1 },
    { BASE, .op = X64_CQO, .nops = 0, .opbytes = {0x99}, .nop = 1, .w = 2 },

    // setcc
    SETCC_ROW(X64_SETO, 0),
    SETCC_ROW(X64_SETNO, 1),
    SETCC_ROW(X64_SETB, 2),
    SETCC_ROW(X64_SETAE, 3),
    SETCC_ROW(X64_SETE, 4),
    SETCC_ROW(X64_SETNE, 5),
    SETCC_ROW(X64_SETBE, 6),
    SETCC_ROW(X64_SETA, 7),
    SETCC_ROW(X64_SETS, 8),
    SETCC_ROW(X64_SETNS, 9),
    SETCC_ROW(X64_SETP, 10),
    SETCC_ROW(X64_SETNP, 11),
    SETCC_ROW(X64_SETL, 12),
    SETCC_ROW(X64_SETGE, 13),
    SETCC_ROW(X64_SETLE, 14),
    SETCC_ROW(X64_SETG, 15),

    // jcc
    JCC_ROW(X64_JO, 0),
    JCC_ROW(X64_JNO, 1),
    JCC_ROW(X64_JB, 2),
    JCC_ROW(X64_JAE, 3),
    JCC_ROW(X64_JE, 4),
    JCC_ROW(X64_JNE, 5),
    JCC_ROW(X64_JBE, 6),
    JCC_ROW(X64_JA, 7),
    JCC_ROW(X64_JS, 8),
    JCC_ROW(X64_JNS, 9),
    JCC_ROW(X64_JP, 10),
    JCC_ROW(X64_JNP, 11),
    JCC_ROW(X64_JL, 12),
    JCC_ROW(X64_JGE, 13),
    JCC_ROW(X64_JLE, 14),
    JCC_ROW(X64_JG, 15),

    { BASE, .op = X64_JMP, .nops = 1, .kind = {SH_REL},
      .opbytes = {0xE9}, .nop = 1, .imm_op = 0, .imm = IMM_REL32 },
    { BASE, .op = X64_CALL, .nops = 1, .kind = {SH_REL},
      .opbytes = {0xE8}, .nop = 1, .imm_op = 0, .imm = IMM_REL32 },
    { BASE, .op = X64_RET, .nops = 0, .opbytes = {0xC3}, .nop = 1 },
    { BASE, .op = X64_LEAVE, .nops = 0, .opbytes = {0xC9}, .nop = 1 },
    { BASE, .op = X64_NOP, .nops = 0, .opbytes = {0x90}, .nop = 1 },
    { BASE, .op = X64_SYSCALL, .nops = 0, .opbytes = {0x0F, 0x05}, .nop = 2 },
    { BASE, .op = X64_UD2, .nops = 0, .opbytes = {0x0F, 0x0B}, .nop = 2 },
    { BASE, .op = X64_INT3, .nops = 0, .opbytes = {0xCC}, .nop = 1 },

    // push / pop
    { BASE, .op = X64_PUSH, .nops = 1, .kind = {SH_REG}, .sz = {SB(8)},
      .opbytes = {0x50}, .nop = 1, .plus_reg_op = 0 },
    { BASE, .op = X64_POP, .nops = 1, .kind = {SH_REG}, .sz = {SB(8)},
      .opbytes = {0x58}, .nop = 1, .plus_reg_op = 0 },
    { BASE, .op = X64_PUSH, .nops = 1, .kind = {SH_IMM},
      .opbytes = {0x6A}, .nop = 1, .imm_op = 0, .imm = IMM_8 },
    { BASE, .op = X64_PUSH, .nops = 1, .kind = {SH_IMM},
      .opbytes = {0x68}, .nop = 1, .imm_op = 0, .imm = IMM_32 },
    // SSE2 scalar doubles, as compiler/x64_sse.c emits them.
    { BASE, .op = X64_MOVSD, .nops = 2, .kind = {SH_MEM, SH_XMM},
      .sz = {SB(8), SB(8)}, .tied = 1, .opbytes = {0x0F, 0x10}, .nop = 2,
      .prefix = 0xF2, .reg_op = 1, .rm_op = 0 },
    { BASE, .op = X64_MOVSD, .nops = 2, .kind = {SH_XMM, SH_MEM},
      .sz = {SB(8), SB(8)}, .tied = 1, .opbytes = {0x0F, 0x11}, .nop = 2,
      .prefix = 0xF2, .reg_op = 0, .rm_op = 1 },
    { BASE, .op = X64_MOVSD, .nops = 2, .kind = {SH_XMM, SH_XMM},
      .sz = {SB(8), SB(8)}, .tied = 1, .opbytes = {0x0F, 0x10}, .nop = 2,
      .prefix = 0xF2, .reg_op = 1, .rm_op = 0 },
    { BASE, .op = X64_MOV, .nops = 2, .kind = {SH_REG, SH_XMM},
      .sz = {SB(8), SB(8)}, .opbytes = {0x0F, 0x6E}, .nop = 2,
      .prefix = 0x66, .reg_op = 1, .rm_op = 0, .w = 2 },
    { BASE, .op = X64_MOV, .nops = 2, .kind = {SH_XMM, SH_REG},
      .sz = {SB(8), SB(8)}, .opbytes = {0x0F, 0x7E}, .nop = 2,
      .prefix = 0x66, .reg_op = 0, .rm_op = 1, .w = 2 },
    { BASE, .op = X64_ADDSD, .nops = 2, .kind = {SH_XMM, SH_XMM},
      .sz = {SB(8), SB(8)}, .tied = 1, .opbytes = {0x0F, 0x58}, .nop = 2,
      .prefix = 0xF2, .reg_op = 1, .rm_op = 0 },
    { BASE, .op = X64_SUBSD, .nops = 2, .kind = {SH_XMM, SH_XMM},
      .sz = {SB(8), SB(8)}, .tied = 1, .opbytes = {0x0F, 0x5C}, .nop = 2,
      .prefix = 0xF2, .reg_op = 1, .rm_op = 0 },
    { BASE, .op = X64_MULSD, .nops = 2, .kind = {SH_XMM, SH_XMM},
      .sz = {SB(8), SB(8)}, .tied = 1, .opbytes = {0x0F, 0x59}, .nop = 2,
      .prefix = 0xF2, .reg_op = 1, .rm_op = 0 },
    { BASE, .op = X64_DIVSD, .nops = 2, .kind = {SH_XMM, SH_XMM},
      .sz = {SB(8), SB(8)}, .tied = 1, .opbytes = {0x0F, 0x5E}, .nop = 2,
      .prefix = 0xF2, .reg_op = 1, .rm_op = 0 },
    { BASE, .op = X64_UCOMISD, .nops = 2, .kind = {SH_XMM, SH_XMM},
      .sz = {SB(8), SB(8)}, .tied = 1, .opbytes = {0x0F, 0x2E}, .nop = 2,
      .prefix = 0x66, .reg_op = 1, .rm_op = 0 },
    { BASE, .op = X64_CVTSI2SDQ, .nops = 2, .kind = {SH_REG, SH_XMM},
      .sz = {SB(8), SB(8)}, .opbytes = {0x0F, 0x2A}, .nop = 2,
      .prefix = 0xF2, .reg_op = 1, .rm_op = 0, .w = 1 },
    { BASE, .op = X64_CVttSD2SIQ, .nops = 2, .kind = {SH_XMM, SH_REG},
      .sz = {SB(8), SB(8)}, .opbytes = {0x0F, 0x2C}, .nop = 2,
      .prefix = 0xF2, .reg_op = 1, .rm_op = 0, .w = 1 },
    { BASE, .op = X64_CVttSD2SIL, .nops = 2, .kind = {SH_XMM, SH_REG},
      .sz = {SB(8), SB(4)}, .opbytes = {0x0F, 0x2C}, .nop = 2,
      .prefix = 0xF2, .reg_op = 1, .rm_op = 0 },

};

#pragma GCC diagnostic pop

#define NFORM ((int)(sizeof forms / sizeof forms[0]))

// ---- register names ------------------------------------------------------

static const char *const reg_names_b[16] = {
    "al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil",
    "r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"};
static const char *const reg_names_d[16] = {
    "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
    "r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"};
static const char *const reg_names_q[16] = {
    "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
    "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};

static bool is_xmm_reg(X64Reg r) {
    return (int)r >= X64_XMM0 && (int)r <= X64_XMM15;
}

static const char *const xmm_names[16] = {
    "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
    "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15"};

const char *x64_reg_name(X64Reg r, int size) {
    if (is_xmm_reg(r)) return size == 8 ? xmm_names[(int)r - X64_XMM0] : NULL;
    if (r < 0 || r > 15) return NULL;
    if (size == 1) return reg_names_b[r];
    if (size == 4) return reg_names_d[r];
    if (size == 8) return reg_names_q[r];
    return NULL;
}

static bool reg_from_name(const char *s, X64Reg *out, int *size) {
    for (int r = 0; r < 16; r++) {
        if (strcmp(s, xmm_names[r]) == 0) {
            *out = (X64Reg)(X64_XMM0 + r);
            *size = 8;
            return true;
        }
    }
    for (int r = 0; r < 16; r++) {
        if (strcmp(s, reg_names_b[r]) == 0) {
            *out = (X64Reg)r;
            *size = 1;
            return true;
        }
        if (strcmp(s, reg_names_d[r]) == 0) {
            *out = (X64Reg)r;
            *size = 4;
            return true;
        }
        if (strcmp(s, reg_names_q[r]) == 0) {
            *out = (X64Reg)r;
            *size = 8;
            return true;
        }
    }
    return false;
}

// ---- form matching -------------------------------------------------------

static bool imm_fits(uint8_t imm, int64_t v, int width) {
    switch (imm) {
    case IMM_NONE:
        return true;
    case IMM_8:
        return v >= INT8_MIN && v <= INT8_MAX;
    case IMM_8U:
        return v >= INT8_MIN && v <= UINT8_MAX;
    case IMM_SHIFT:
        return v >= 0 && v <= 255;
    case IMM_32:
        if (width == 8) return v >= INT32_MIN && v <= INT32_MAX;
        return v >= INT32_MIN && v <= (int64_t)UINT32_MAX;
    case IMM_64:
        return true;
    case IMM_REL32:
        return v >= INT32_MIN && v <= INT32_MAX;
    }
    return false;
}

// Matches `in` against one row. On success fills `dataw` (the operation
// width) and `why`/`whysz` only matter for the closest miss, which is not
// needed: the caller reports the operand shapes it saw when nothing matches.
static bool form_matches(const X64Form *f, const X64Insn *in, int *dataw) {
    if (f->op != in->op || f->nops != in->nops) return false;
    for (int i = 0; i < f->nops; i++) {
        const X64Op *o = &in->ops[i];
        switch (f->kind[i]) {
        case SH_NONE:
            break;
        case SH_REG:
            if (o->kind != X64_OP_REG || is_xmm_reg(o->reg)) return false;
            break;
        case SH_XMM:
            if (o->kind != X64_OP_REG || !is_xmm_reg(o->reg)) return false;
            break;
        case SH_RM:
            if (o->kind != X64_OP_REG && o->kind != X64_OP_MEM) return false;
            if (o->kind == X64_OP_REG && is_xmm_reg(o->reg)) return false;
            break;
        case SH_MEM:
            if (o->kind != X64_OP_MEM) return false;
            break;
        case SH_IMM:
            if (o->kind != X64_OP_IMM) return false;
            break;
        case SH_REL:
            if (o->kind != X64_OP_LABEL && o->kind != X64_OP_IMM) return false;
            break;
        case SH_CL:
            if (o->kind != X64_OP_REG || o->reg != X64_RCX || o->size != 1)
                return false;
            break;
        }
    }
    int w = 0;
    if (f->tied) {
        for (int i = 0; i < f->nops; i++) {
            const X64Op *o = &in->ops[i];
            if (f->kind[i] != SH_REG && f->kind[i] != SH_XMM &&
                f->kind[i] != SH_RM && f->kind[i] != SH_MEM)
                continue;
            if (o->kind == X64_OP_REG || o->kind == X64_OP_MEM) {
                if (!o->size) {
                    if (f->op == X64_LEA && o->kind == X64_OP_MEM) continue;
                    return false;
                }
                if (f->sz[i] && !(f->sz[i] & SB(o->size))) return false;
                if (w && o->size != w) return false;
                w = o->size;
            }
        }
    } else {
        for (int i = 0; i < f->nops; i++) {
            const X64Op *o = &in->ops[i];
            if (f->kind[i] != SH_REG && f->kind[i] != SH_XMM &&
                f->kind[i] != SH_RM && f->kind[i] != SH_MEM)
                continue;
            if (o->kind == X64_OP_REG || o->kind == X64_OP_MEM) {
                if (f->sz[i] && !(f->sz[i] & SB(o->size))) return false;
                if (!w && o->size) w = o->size;
            }
        }
    }
    if (f->imm_op >= 0) {
        const X64Op *o = &in->ops[f->imm_op];
        if (f->imm == IMM_REL32) {
            if (o->kind != X64_OP_LABEL &&
                !(o->kind == X64_OP_IMM && imm_fits(IMM_REL32, o->imm, 0)))
                return false;
        } else {
            if (o->kind != X64_OP_IMM) return false;
            if (!imm_fits(f->imm, o->imm, w ? w : 4)) return false;
        }
    }
    *dataw = w;
    return true;
}

static const X64Form *find_form(const X64Insn *in, int *dataw) {
    for (int i = 0; i < NFORM; i++)
        if (form_matches(&forms[i], in, dataw)) return &forms[i];
    return NULL;
}

// ---- encoding ------------------------------------------------------------

typedef struct {
    int n;
    int off[2];
    char label[2][64];
} EncFixup;

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put_i32(uint8_t *p, int32_t v) { put_u32(p, (uint32_t)v); }

static void put_u64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static bool encode_core(const X64Insn *in, uint8_t out[15], int *out_len, EncFixup *fx,
                        bool allow_labels, char *err, size_t errsz) {
    if (in->op < 0 || in->op >= X64_MNEM_COUNT) {
        snprintf(err, errsz, "unknown mnemonic");
        return false;
    }
    if (in->nops < 0 || in->nops > 3) {
        snprintf(err, errsz, "at most three operands");
        return false;
    }
    int dataw = 0;
    const X64Form *f = find_form(in, &dataw);
    if (!f) {
        snprintf(err, errsz, "no encoding for this operand combination");
        return false;
    }
    if (fx) fx->n = 0;

    int digit = f->digit;
    uint8_t rex = 0; // 8=W 4=R 2=X 1=B
    bool need_rex = false;
    int reg_field = 0;
    X64Op rm = blank_op();
    int have_rm = 0;

    if (f->reg_op >= 0) {
        const X64Op *o = &in->ops[f->reg_op];
        if (o->kind != X64_OP_REG) {
            snprintf(err, errsz, "expected a register in the /r field");
            return false;
        }
        if (is_xmm_reg(o->reg)) {
            int xr = (int)o->reg - X64_XMM0;
            if (xr & 8) rex |= 4;
            reg_field = xr & 7;
        } else {
            if (o->size == 1 && o->reg >= X64_RSP) need_rex = true;
            if (o->reg & 8) rex |= 4;
            reg_field = (int)o->reg & 7;
        }
    } else {
        reg_field = digit & 7;
    }
    if (f->rm_op >= 0) {
        rm = in->ops[f->rm_op];
        have_rm = 1;
        if (rm.kind == X64_OP_REG) {
            if (is_xmm_reg(rm.reg)) {
                int xr = (int)rm.reg - X64_XMM0;
                if (xr & 8) rex |= 1;
                rm.reg = (X64Reg)(xr & 7);
            } else {
                if (rm.size == 1 && rm.reg >= X64_RSP) need_rex = true;
                if (rm.size != 1 && rm.size != 4 && rm.size != 8 &&
                    rm.size != 2) {
                    snprintf(err, errsz, "bad register width %d", rm.size);
                    return false;
                }
                if (rm.reg & 8) rex |= 1;
            }
        } else if (rm.kind == X64_OP_MEM) {
            if (rm.rip) {
                if (rm.base != X64_REG_NONE || rm.index != X64_REG_NONE) {
                    snprintf(err, errsz, "a rip-relative operand takes no base or index");
                    return false;
                }
                if (!rm.label && (rm.disp < INT32_MIN || rm.disp > INT32_MAX)) {
                    snprintf(err, errsz, "rip displacement does not fit 32 bits");
                    return false;
                }
                if (rm.label && !allow_labels) {
                    snprintf(err, errsz, "a symbol operand needs X64Code");
                    return false;
                }
            } else {
                if (rm.base == X64_REG_NONE && rm.index == X64_REG_NONE) {
                    snprintf(err, errsz,
                             "memory operand needs a base or index register");
                    return false;
                }
                if (rm.index != X64_REG_NONE) {
                    if (rm.index == X64_RSP) {
                        snprintf(err, errsz,
                                 "rsp cannot be an index register");
                        return false;
                    }
                    if (rm.scale != 1 && rm.scale != 2 && rm.scale != 4 &&
                        rm.scale != 8) {
                        snprintf(err, errsz, "scale must be 1, 2, 4 or 8");
                        return false;
                    }
                    if (rm.scale > 1 && (rm.scale & (rm.scale - 1)) != 0) {
                        snprintf(err, errsz, "scale must be 1, 2, 4 or 8");
                        return false;
                    }
                    if (rm.index & 8) rex |= 2;
                }
                if (rm.base != X64_REG_NONE && (rm.base & 8)) rex |= 1;
                if (rm.base == X64_REG_NONE && rm.scale > 1) {
                    snprintf(err, errsz, "index-only memory cannot set a scale");
                    return false;
                }
            }
        } else {
            snprintf(err, errsz, "expected a register or memory operand");
            return false;
        }
    }
    if (f->plus_reg_op >= 0) {
        const X64Op *o = &in->ops[f->plus_reg_op];
        if (o->kind != X64_OP_REG) {
            snprintf(err, errsz, "expected a register encoded in the opcode");
            return false;
        }
        if (o->size == 1 && o->reg >= X64_RSP) need_rex = true;
        if (o->reg & 8) rex |= 1;
    }
    if (f->w == 2) rex |= 8;
    else if (f->w == 1) {
        bool any8 = dataw == 8;
        for (int i = 0; i < in->nops; i++) {
            const X64Op *o = &in->ops[i];
            if ((o->kind == X64_OP_REG || o->kind == X64_OP_MEM) &&
                o->size == 8 && !(o->kind == X64_OP_REG && is_xmm_reg(o->reg)))
                any8 = true;
        }
        if (any8) rex |= 8;
    }

    int n = 0;
    if (f->prefix) out[n++] = f->prefix;
    if (rex || need_rex) out[n++] = (uint8_t)(0x40 | rex);
    for (int i = 0; i < f->nop; i++) out[n++] = f->opbytes[i];
    if (f->plus_reg_op >= 0) {
        const X64Op *o = &in->ops[f->plus_reg_op];
        out[n - 1] = (uint8_t)(out[n - 1] + ((int)o->reg & 7));
    }

    int fixup_at = -1;
    if (have_rm) {
        int mod, rmfield;
        int sib = -1; // -1 none
        int need_disp = 0;
        int disp_size = 0;
        int32_t disp = 0;
        if (rm.kind == X64_OP_REG) {
            mod = 3;
            rmfield = (int)rm.reg & 7;
        } else if (rm.rip) {
            mod = 0;
            rmfield = 5;
            need_disp = 1;
            disp_size = 4;
            disp = rm.label ? 0 : (int32_t)rm.disp;
            if (rm.label) fixup_at = -1; // filled in below after bytes land
        } else {
            int base = rm.base == X64_REG_NONE ? -1 : (int)rm.base;
            int index = rm.index == X64_REG_NONE ? -1 : (int)rm.index;
            int use_sib = index >= 0 || base < 0 || (base & 7) == 4;
            if (!use_sib) {
                rmfield = base & 7;
                if (rm.disp == 0 && (base & 7) != 5) {
                    mod = 0;
                } else if (rm.disp >= INT8_MIN && rm.disp <= INT8_MAX) {
                    mod = 1;
                    disp_size = 1;
                    disp = (int32_t)rm.disp;
                    need_disp = 1;
                } else {
                    if (rm.disp < INT32_MIN || rm.disp > INT32_MAX) {
                        snprintf(err, errsz,
                                 "displacement does not fit in 32 bits");
                        return false;
                    }
                    mod = 2;
                    disp_size = 4;
                    disp = (int32_t)rm.disp;
                    need_disp = 1;
                }
            } else {
                int indexfield = index >= 0 ? (index & 7) : 4;
                int scalefield = 0;
                if (index >= 0) {
                    switch (rm.scale) {
                    case 1: scalefield = 0; break;
                    case 2: scalefield = 1; break;
                    case 4: scalefield = 2; break;
                    case 8: scalefield = 3; break;
                    }
                }
                if (base < 0) {
                    mod = 0;
                    rmfield = 4;
                    sib = (scalefield << 6) | (indexfield << 3) | 5;
                    need_disp = 1;
                    disp_size = 4;
                    if (rm.disp < INT32_MIN || rm.disp > INT32_MAX) {
                        snprintf(err, errsz,
                                 "displacement does not fit in 32 bits");
                        return false;
                    }
                    disp = (int32_t)rm.disp;
                } else {
                    if (rm.disp == 0 && (base & 7) != 5) {
                        mod = 0;
                    } else if (rm.disp >= INT8_MIN && rm.disp <= INT8_MAX) {
                        mod = 1;
                        disp_size = 1;
                        disp = (int32_t)rm.disp;
                        need_disp = 1;
                    } else {
                        if (rm.disp < INT32_MIN || rm.disp > INT32_MAX) {
                            snprintf(err, errsz,
                                     "displacement does not fit in 32 bits");
                            return false;
                        }
                        mod = 2;
                        disp_size = 4;
                        disp = (int32_t)rm.disp;
                        need_disp = 1;
                    }
                    rmfield = 4;
                    sib = (scalefield << 6) | (indexfield << 3) | (base & 7);
                }
            }
        }
        out[n++] = (uint8_t)((mod << 6) | ((reg_field & 7) << 3) | rmfield);
        if (sib >= 0) out[n++] = (uint8_t)sib;
        if (need_disp) {
            if (rm.rip && rm.label) fixup_at = n;
            if (disp_size == 1)
                out[n++] = (uint8_t)(disp & 0xff);
            else {
                put_i32(out + n, disp);
                n += 4;
            }
        }
    }

    if (f->imm_op >= 0) {
        const X64Op *o = &in->ops[f->imm_op];
        if (f->imm == IMM_REL32) {
            if (o->kind == X64_OP_LABEL) {
                if (!allow_labels) {
                    snprintf(err, errsz, "a label target needs X64Code");
                    return false;
                }
                if (fx->n >= 2) {
                    snprintf(err, errsz, "too many fixups in one instruction");
                    return false;
                }
                fx->off[fx->n] = n;
                snprintf(fx->label[fx->n], sizeof fx->label[0], "%s", o->label);
                fx->n++;
                put_u32(out + n, 0);
                n += 4;
            } else {
                if (o->imm < INT32_MIN || o->imm > INT32_MAX) {
                    snprintf(err, errsz, "relative displacement does not fit 32 bits");
                    return false;
                }
                put_i32(out + n, (int32_t)o->imm);
                n += 4;
            }
        } else {
            int64_t v = o->imm;
            switch (f->imm) {
            case IMM_8:
            case IMM_8U:
            case IMM_SHIFT:
                out[n++] = (uint8_t)(v & 0xff);
                break;
            case IMM_32:
                put_i32(out + n, (int32_t)v);
                n += 4;
                break;
            case IMM_64:
                put_u64(out + n, (uint64_t)v);
                n += 8;
                break;
            default:
                break;
            }
        }
    }
    if (fixup_at >= 0) {
        const X64Op *o = &in->ops[f->rm_op];
        if (!allow_labels) {
            snprintf(err, errsz, "a symbol operand needs X64Code");
            return false;
        }
        if (!fx || fx->n >= 2) {
            snprintf(err, errsz, "too many fixups in one instruction");
            return false;
        }
        fx->off[fx->n] = fixup_at;
        snprintf(fx->label[fx->n], sizeof fx->label[0], "%s", o->label);
        fx->n++;
    }
    if (n > 15) {
        snprintf(err, errsz, "instruction is longer than 15 bytes");
        return false;
    }
    *out_len = n;
    return true;
}

bool x64_encode(const X64Insn *in, uint8_t out[15], int *out_len, char *err, size_t errsz) {
    char local[160];
    if (!err) {
        err = local;
        errsz = sizeof local;
    }
    err[0] = 0;
    EncFixup fx;
    memset(&fx, 0, sizeof fx);
    if (!encode_core(in, out, out_len, &fx, false, err, errsz)) return false;
    return true;
}

// ---- decoding ------------------------------------------------------------

static bool dec_fail(char *err, size_t errsz, const char *what) {
    if (err && errsz) snprintf(err, errsz, "%s", what);
    return false;
}

static bool read_u8(const uint8_t *p, size_t avail, size_t *i, uint8_t *v,
                    char *err, size_t errsz) {
    if (*i >= avail) return dec_fail(err, errsz, "truncated instruction");
    *v = p[(*i)++];
    return true;
}

static bool read_i8(const uint8_t *p, size_t avail, size_t *i, int64_t *v,
                    char *err, size_t errsz) {
    uint8_t b;
    if (!read_u8(p, avail, i, &b, err, errsz)) return false;
    *v = (int8_t)b;
    return true;
}

static bool read_i32(const uint8_t *p, size_t avail, size_t *i, int64_t *v,
                     char *err, size_t errsz) {
    if (*i + 4 > avail) return dec_fail(err, errsz, "truncated instruction");
    uint32_t x = (uint32_t)p[*i] | (uint32_t)p[*i + 1] << 8 |
                 (uint32_t)p[*i + 2] << 16 | (uint32_t)p[*i + 3] << 24;
    *i += 4;
    *v = (int32_t)x;
    return true;
}

static bool read_u64(const uint8_t *p, size_t avail, size_t *i, uint64_t *v,
                     char *err, size_t errsz) {
    if (*i + 8 > avail) return dec_fail(err, errsz, "truncated instruction");
    uint64_t x = 0;
    for (int k = 0; k < 8; k++) x |= (uint64_t)p[*i + k] << (8 * k);
    *i += 8;
    *v = x;
    return true;
}

// Decodes a ModRM byte (and SIB/displacement). Sets rm kind/reg/or memory but
// not its data width; the caller sets that from the opcode.
static bool decode_modrm(const uint8_t *p, size_t avail, size_t *i, int rex,
                         uint8_t mb, X64Op *rm, int *regfield, char *err,
                         size_t errsz) {
    int mod = mb >> 6;
    *regfield = ((mb >> 3) & 7) | ((rex & 4) ? 8 : 0);
    int low = mb & 7;
    *rm = blank_op();
    rm->size = 0;
    if (mod == 3) {
        rm->kind = X64_OP_REG;
        rm->reg = (X64Reg)(low | ((rex & 1) ? 8 : 0));
        return true;
    }
    rm->kind = X64_OP_MEM;
    rm->base = X64_REG_NONE;
    rm->index = X64_REG_NONE;
    rm->scale = 1;
    if (low == 4) {
        uint8_t sib;
        if (!read_u8(p, avail, i, &sib, err, errsz)) return false;
        int scale = 1 << (sib >> 6);
        int idx = ((sib >> 3) & 7) | ((rex & 2) ? 8 : 0);
        int baselow = sib & 7;
        if (idx != 4) {
            rm->index = (X64Reg)idx;
            rm->scale = scale;
        }
        if (mod == 0 && baselow == 5) {
            rm->base = X64_REG_NONE;
            int64_t d;
            if (!read_i32(p, avail, i, &d, err, errsz)) return false;
            rm->disp = d;
            rm->disp_explicit = 1;
            return true;
        }
        rm->base = (X64Reg)(baselow | ((rex & 1) ? 8 : 0));
    } else if (mod == 0 && low == 5) {
        rm->rip = 1;
        rm->base = X64_REG_NONE;
        int64_t d;
        if (!read_i32(p, avail, i, &d, err, errsz)) return false;
        rm->disp = d;
        rm->disp_explicit = 1;
        return true;
    } else {
        rm->base = (X64Reg)(low | ((rex & 1) ? 8 : 0));
    }
    if (mod == 1) {
        int64_t d;
        if (!read_i8(p, avail, i, &d, err, errsz)) return false;
        rm->disp = d;
        rm->disp_explicit = 1;
    } else if (mod == 2) {
        int64_t d;
        if (!read_i32(p, avail, i, &d, err, errsz)) return false;
        rm->disp = d;
        rm->disp_explicit = 1;
    }
    return true;
}

static void rm_set_size(X64Op *rm, int size) { rm->size = size; }

static X64Mnem alu_mnem(int digit) {
    switch (digit) {
    case 0: return X64_ADD;
    case 1: return X64_OR;
    case 4: return X64_AND;
    case 5: return X64_SUB;
    case 6: return X64_XOR;
    case 7: return X64_CMP;
    }
    return X64_MNEM_COUNT;
}

bool x64_decode(const uint8_t *p, size_t avail, X64Insn *out, int *used, char *err,
                size_t errsz) {
    char local[160];
    if (!err) {
        err = local;
        errsz = sizeof local;
    }
    if (!avail) return dec_fail(err, errsz, "empty input");
    size_t i = 0;
    int rex = 0;
    for (;;) {
        if (i >= avail) return dec_fail(err, errsz, "truncated instruction");
        uint8_t b = p[i];
        if (b == 0x66 || b == 0x67 || b == 0x2E || b == 0x3E || b == 0x26 ||
            b == 0x36 || b == 0x64 || b == 0x65 || b == 0xF0 || b == 0xF2 ||
            b == 0xF3) {
            return dec_fail(err, errsz, "legacy prefix is not supported here");
        }
        if ((b & 0xF0) == 0x40) {
            rex = b;
            i++;
            continue;
        }
        break;
    }
    int rex_w = (rex & 8) ? 1 : 0;
    int size64 = rex_w ? 8 : 4;
    size_t op_at = i;
    uint8_t op;
    if (!read_u8(p, avail, &i, &op, err, errsz)) return false;
    X64Insn in = x64_insn0(X64_RET);
    int regfield = 0;
    X64Op rm = blank_op();

#define GET_MODRM()                                                            \
    do {                                                                       \
        uint8_t mb_;                                                           \
        if (!read_u8(p, avail, &i, &mb_, err, errsz)) return false;            \
        if (!decode_modrm(p, avail, &i, rex, mb_, &rm, &regfield, err, errsz)) \
            return false;                                                      \
    } while (0)

    if (op <= 0x3F && (op & 7) <= 3) {
        // binary ALU forms
        int group = op >> 3;
        int kind = op & 3;
        X64Mnem m = X64_MNEM_COUNT;
        if (group == 0) m = X64_ADD;
        else if (group == 1) m = X64_OR;
        else if (group == 4) m = X64_AND;
        else if (group == 5) m = X64_SUB;
        else if (group == 6) m = X64_XOR;
        else if (group == 7) m = X64_CMP;
        if (m == X64_MNEM_COUNT)
            return dec_fail(err, errsz, "unsupported opcode");
        int w = (kind == 0 || kind == 2) ? 1 : size64;
        GET_MODRM();
        rm_set_size(&rm, w);
        in.op = m;
        in.nops = 2;
        if (kind < 2) {
            in.ops[0] = x64_reg((X64Reg)regfield, w);
            in.ops[1] = rm;
        } else {
            in.ops[0] = rm;
            in.ops[1] = x64_reg((X64Reg)regfield, w);
        }
    } else if (op == 0x80 || op == 0x81 || op == 0x83) {
        int w = op == 0x80 ? 1 : size64;
        uint8_t mb;
        if (!read_u8(p, avail, &i, &mb, err, errsz)) return false;
        int digit = (mb >> 3) & 7;
        X64Mnem m = alu_mnem(digit);
        if (m == X64_MNEM_COUNT)
            return dec_fail(err, errsz, "unsupported ALU /digit");
        if (!decode_modrm(p, avail, &i, rex, mb, &rm, &regfield, err, errsz))
            return false;
        rm_set_size(&rm, w);
        int64_t v;
        if (op == 0x81) {
            if (!read_i32(p, avail, &i, &v, err, errsz)) return false;
        } else {
            if (!read_i8(p, avail, &i, &v, err, errsz)) return false;
        }
        in.op = m;
        in.nops = 2;
        in.ops[0] = x64_imm(v);
        in.ops[1] = rm;
    } else if (op >= 0x50 && op <= 0x5F) {
        int r = (op & 7) | ((rex & 1) ? 8 : 0);
        in.op = op < 0x58 ? X64_PUSH : X64_POP;
        in.nops = 1;
        in.ops[0] = x64_reg((X64Reg)r, 8);
    } else if ((op >= 0xB0 && op <= 0xB7)) {
        int r = (op - 0xB0) | ((rex & 1) ? 8 : 0);
        uint8_t v;
        if (!read_u8(p, avail, &i, &v, err, errsz)) return false;
        in.op = X64_MOV;
        in.nops = 2;
        in.ops[0] = x64_imm(v);
        in.ops[1] = x64_reg((X64Reg)r, 1);
    } else if (op >= 0xB8 && op <= 0xBF) {
        int r = (op - 0xB8) | ((rex & 1) ? 8 : 0);
        in.op = rex_w ? X64_MOVABS : X64_MOV;
        in.nops = 2;
        in.ops[1] = x64_reg((X64Reg)r, size64);
        if (rex_w) {
            uint64_t v;
            if (!read_u64(p, avail, &i, &v, err, errsz)) return false;
            in.ops[0] = x64_imm((int64_t)v);
        } else {
            int64_t v;
            if (!read_i32(p, avail, &i, &v, err, errsz)) return false;
            in.ops[0] = x64_imm(v);
        }
    } else if (op == 0x88 || op == 0x89 || op == 0x8A || op == 0x8B) {
        int w = (op == 0x88 || op == 0x8A) ? 1 : size64;
        GET_MODRM();
        rm_set_size(&rm, w);
        in.op = X64_MOV;
        in.nops = 2;
        if (op == 0x88 || op == 0x89) {
            in.ops[0] = x64_reg((X64Reg)regfield, w);
            in.ops[1] = rm;
        } else {
            in.ops[0] = rm;
            in.ops[1] = x64_reg((X64Reg)regfield, w);
        }
    } else if (op == 0x8D) {
        GET_MODRM();
        rm_set_size(&rm, 0);
        in.op = X64_LEA;
        in.nops = 2;
        in.ops[0] = rm;
        in.ops[1] = x64_reg((X64Reg)regfield, size64);
    } else if (op == 0x63) {
        GET_MODRM();
        rm_set_size(&rm, 4);
        in.op = X64_MOVSXD;
        in.nops = 2;
        in.ops[0] = rm;
        in.ops[1] = x64_reg((X64Reg)regfield, 8);
    } else if (op == 0x84 || op == 0x85) {
        int w = op == 0x84 ? 1 : size64;
        GET_MODRM();
        rm_set_size(&rm, w);
        in.op = X64_TEST;
        in.nops = 2;
        in.ops[0] = rm;
        in.ops[1] = x64_reg((X64Reg)regfield, w);
    } else if (op == 0xC6 || op == 0xC7) {
        int w = op == 0xC6 ? 1 : size64;
        uint8_t mb;
        if (!read_u8(p, avail, &i, &mb, err, errsz)) return false;
        if (((mb >> 3) & 7) != 0)
            return dec_fail(err, errsz, "unsupported C6/C7 /digit");
        if (!decode_modrm(p, avail, &i, rex, mb, &rm, &regfield, err, errsz))
            return false;
        rm_set_size(&rm, w);
        int64_t v;
        if (op == 0xC6) {
            uint8_t b;
            if (!read_u8(p, avail, &i, &b, err, errsz)) return false;
            v = (int8_t)b;
        } else {
            if (!read_i32(p, avail, &i, &v, err, errsz)) return false;
        }
        in.op = X64_MOV;
        in.nops = 2;
        in.ops[0] = x64_imm(v);
        in.ops[1] = rm;
    } else if (op == 0xF6 || op == 0xF7) {
        int w = op == 0xF6 ? 1 : size64;
        uint8_t mb;
        if (!read_u8(p, avail, &i, &mb, err, errsz)) return false;
        int digit = (mb >> 3) & 7;
        if (!decode_modrm(p, avail, &i, rex, mb, &rm, &regfield, err, errsz))
            return false;
        rm_set_size(&rm, w);
        in.nops = 1;
        in.ops[0] = rm;
        if (digit == 0) {
            int64_t v;
            if (op == 0xF6) {
                uint8_t b;
                if (!read_u8(p, avail, &i, &b, err, errsz)) return false;
                v = (int8_t)b;
            } else {
                if (!read_i32(p, avail, &i, &v, err, errsz)) return false;
            }
            in.op = X64_TEST;
            in.nops = 2;
            in.ops[0] = x64_imm(v);
            in.ops[1] = rm;
        } else if (digit == 2) in.op = X64_NOT;
        else if (digit == 3) in.op = X64_NEG;
        else if (digit == 4) in.op = X64_MUL;
        else if (digit == 5) in.op = X64_IMUL;
        else if (digit == 6) in.op = X64_DIV;
        else if (digit == 7) in.op = X64_IDIV;
        else return dec_fail(err, errsz, "unsupported F6/F7 /digit");
    } else if (op == 0xFE || op == 0xFF) {
        int w = op == 0xFE ? 1 : size64;
        uint8_t mb;
        if (!read_u8(p, avail, &i, &mb, err, errsz)) return false;
        int digit = (mb >> 3) & 7;
        if (digit != 0 && digit != 1)
            return dec_fail(err, errsz, "unsupported FE/FF /digit");
        if (!decode_modrm(p, avail, &i, rex, mb, &rm, &regfield, err, errsz))
            return false;
        rm_set_size(&rm, w);
        in.op = digit == 0 ? X64_INC : X64_DEC;
        in.nops = 1;
        in.ops[0] = rm;
    } else if (op == 0xC0 || op == 0xC1 || op == 0xD0 || op == 0xD1 ||
               op == 0xD2 || op == 0xD3) {
        int w = (op == 0xC0 || op == 0xD0 || op == 0xD2) ? 1 : size64;
        uint8_t mb;
        if (!read_u8(p, avail, &i, &mb, err, errsz)) return false;
        int digit = (mb >> 3) & 7;
        X64Mnem m = digit == 4 ? X64_SHL : digit == 5 ? X64_SHR
                                : digit == 7 ? X64_SAR : X64_MNEM_COUNT;
        if (m == X64_MNEM_COUNT)
            return dec_fail(err, errsz, "unsupported shift /digit");
        if (!decode_modrm(p, avail, &i, rex, mb, &rm, &regfield, err, errsz))
            return false;
        rm_set_size(&rm, w);
        in.op = m;
        in.nops = 2;
        if (op == 0xD2 || op == 0xD3) {
            in.ops[0] = x64_reg(X64_RCX, 1);
            in.ops[1] = rm;
        } else if (op == 0xD0 || op == 0xD1) {
            in.ops[0] = x64_imm(1);
            in.ops[1] = rm;
        } else {
            uint8_t v;
            if (!read_u8(p, avail, &i, &v, err, errsz)) return false;
            in.ops[0] = x64_imm(v);
            in.ops[1] = rm;
        }
    } else if (op == 0x69 || op == 0x6B) {
        GET_MODRM();
        rm_set_size(&rm, size64);
        int64_t v;
        if (op == 0x69) {
            if (!read_i32(p, avail, &i, &v, err, errsz)) return false;
        } else {
            uint8_t b;
            if (!read_u8(p, avail, &i, &b, err, errsz)) return false;
            v = (int8_t)b;
        }
        in.op = X64_IMUL;
        in.nops = 3;
        in.ops[0] = x64_imm(v);
        in.ops[1] = rm;
        in.ops[2] = x64_reg((X64Reg)regfield, size64);
    } else if (op == 0x99) {
        in.op = rex_w ? X64_CQO : X64_CDQ;
        in.nops = 0;
    } else if (op == 0xE8 || op == 0xE9) {
        int64_t v;
        if (!read_i32(p, avail, &i, &v, err, errsz)) return false;
        in.op = op == 0xE8 ? X64_CALL : X64_JMP;
        in.nops = 1;
        in.ops[0] = x64_imm(v);
    } else if (op == 0xEB) {
        int64_t v;
        if (!read_i8(p, avail, &i, &v, err, errsz)) return false;
        in.op = X64_JMP;
        in.nops = 1;
        in.ops[0] = x64_imm(v);
    } else if (op == 0x6A || op == 0x68) {
        int64_t v;
        if (op == 0x6A) {
            uint8_t b;
            if (!read_u8(p, avail, &i, &b, err, errsz)) return false;
            v = (int8_t)b;
        } else {
            if (!read_i32(p, avail, &i, &v, err, errsz)) return false;
        }
        in.op = X64_PUSH;
        in.nops = 1;
        in.ops[0] = x64_imm(v);
    } else if (op == 0xC3) {
        in.op = X64_RET;
        in.nops = 0;
    } else if (op == 0xC9) {
        in.op = X64_LEAVE;
        in.nops = 0;
    } else if (op == 0x90) {
        in.op = X64_NOP;
        in.nops = 0;
    } else if (op == 0xCC) {
        in.op = X64_INT3;
        in.nops = 0;
    } else if (op == 0x0F) {
        uint8_t op2;
        if (!read_u8(p, avail, &i, &op2, err, errsz)) return false;
        if (op2 >= 0x80 && op2 <= 0x8F) {
            int64_t v;
            if (!read_i32(p, avail, &i, &v, err, errsz)) return false;
            in.op = (X64Mnem)(X64_JO + (op2 - 0x80));
            in.nops = 1;
            in.ops[0] = x64_imm(v);
        } else if (op2 >= 0x90 && op2 <= 0x9F) {
            GET_MODRM();
            rm_set_size(&rm, 1);
            in.op = (X64Mnem)(X64_SETO + (op2 - 0x90));
            in.nops = 1;
            in.ops[0] = rm;
        } else if (op2 == 0xAF) {
            GET_MODRM();
            rm_set_size(&rm, size64);
            in.op = X64_IMUL;
            in.nops = 2;
            in.ops[0] = rm;
            in.ops[1] = x64_reg((X64Reg)regfield, size64);
        } else if (op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF) {
            int srcw = (op2 == 0xB6 || op2 == 0xBE) ? 1 : 2;
            GET_MODRM();
            rm_set_size(&rm, srcw);
            in.op = op2 == 0xB6 ? X64_MOVZXB : op2 == 0xB7 ? X64_MOVZXW
                                                    : op2 == 0xBE ? X64_MOVSXB
                                                                  : X64_MOVSXW;
            in.nops = 2;
            in.ops[0] = rm;
            in.ops[1] = x64_reg((X64Reg)regfield, size64);
        } else if (op2 == 0x05) {
            in.op = X64_SYSCALL;
            in.nops = 0;
        } else if (op2 == 0x0B) {
            in.op = X64_UD2;
            in.nops = 0;
        } else {
            return dec_fail(err, errsz, "unsupported two-byte opcode");
        }
    } else {
        return dec_fail(err, errsz, "unsupported opcode");
    }
#undef GET_MODRM
    (void)op_at;
    *out = in;
    *used = (int)i;
    return true;
}

// ---- formatting ----------------------------------------------------------

static bool is_branch(X64Mnem m) {
    return m == X64_JMP || m == X64_CALL || (m >= X64_JO && m <= X64_JG);
}

static bool is_shift(X64Mnem m) { return m == X64_SHL || m == X64_SHR || m == X64_SAR; }

static const char *base_mnemonic(X64Mnem m) {
    switch (m) {
    case X64_MOV: return "mov";
    case X64_MOVABS: return "movabs";
    case X64_MOVZXB: return "movzb";
    case X64_MOVZXW: return "movzw";
    case X64_MOVSXB: return "movsb";
    case X64_MOVSXW: return "movsw";
    case X64_MOVSXD: return "movsl";
    case X64_LEA: return "lea";
    case X64_ADD: return "add";
    case X64_SUB: return "sub";
    case X64_AND: return "and";
    case X64_OR: return "or";
    case X64_XOR: return "xor";
    case X64_CMP: return "cmp";
    case X64_TEST: return "test";
    case X64_IMUL: return "imul";
    case X64_MUL: return "mul";
    case X64_DIV: return "div";
    case X64_IDIV: return "idiv";
    case X64_NEG: return "neg";
    case X64_NOT: return "not";
    case X64_INC: return "inc";
    case X64_DEC: return "dec";
    case X64_SHL: return "shl";
    case X64_SHR: return "shr";
    case X64_SAR: return "sar";
    case X64_CDQ: return "cltd";
    case X64_CQO: return "cqto";
    case X64_SETO: return "seto";
    case X64_SETNO: return "setno";
    case X64_SETB: return "setb";
    case X64_SETAE: return "setae";
    case X64_SETE: return "sete";
    case X64_SETNE: return "setne";
    case X64_SETBE: return "setbe";
    case X64_SETA: return "seta";
    case X64_SETS: return "sets";
    case X64_SETNS: return "setns";
    case X64_SETP: return "setp";
    case X64_SETNP: return "setnp";
    case X64_SETL: return "setl";
    case X64_SETGE: return "setge";
    case X64_SETLE: return "setle";
    case X64_SETG: return "setg";
    case X64_JO: return "jo";
    case X64_JNO: return "jno";
    case X64_JB: return "jb";
    case X64_JAE: return "jae";
    case X64_JE: return "je";
    case X64_JNE: return "jne";
    case X64_JBE: return "jbe";
    case X64_JA: return "ja";
    case X64_JS: return "js";
    case X64_JNS: return "jns";
    case X64_JP: return "jp";
    case X64_JNP: return "jnp";
    case X64_JL: return "jl";
    case X64_JGE: return "jge";
    case X64_JLE: return "jle";
    case X64_JG: return "jg";
    case X64_JMP: return "jmp";
    case X64_CALL: return "call";
    case X64_RET: return "ret";
    case X64_LEAVE: return "leave";
    case X64_PUSH: return "push";
    case X64_POP: return "pop";
    case X64_NOP: return "nop";
    case X64_SYSCALL: return "syscall";
    case X64_UD2: return "ud2";
    case X64_INT3: return "int3";
    default: return "?";
    }
}

static int data_width_of(const X64Insn *in) {
    for (int i = 0; i < in->nops; i++) {
        const X64Op *o = &in->ops[i];
        if ((o->kind == X64_OP_REG || o->kind == X64_OP_MEM) && o->size > 0) {
            if (in->op >= X64_SHL && in->op <= X64_SAR && o->kind == X64_OP_REG &&
                o->reg == X64_RCX && o->size == 1)
                continue;
            return o->size;
        }
    }
    return 0;
}

static void fmt_signed_hex(int64_t v, char *buf, size_t cap) {
    if (v < 0)
        snprintf(buf, cap, "-0x%" PRIx64, (uint64_t)(-(v + 1)) + 1);
    else
        snprintf(buf, cap, "0x%" PRIx64, (uint64_t)v);
}

static void format_mem(const X64Op *o, char *buf, size_t cap) {
    char disp[48];
    disp[0] = 0;
    if (o->rip) {
        fmt_signed_hex(o->disp, disp, sizeof disp);
    } else if (o->disp_explicit || o->disp != 0 || (o->base == X64_REG_NONE &&
                                                     o->index == X64_REG_NONE)) {
        fmt_signed_hex(o->disp, disp, sizeof disp);
    }
    char inside[96];
    inside[0] = 0;
    size_t il = 0;
    if (o->rip) {
        snprintf(inside, sizeof inside, "%%rip");
    } else {
        if (o->base != X64_REG_NONE) {
            il += (size_t)snprintf(inside + il, sizeof inside - il, "%%%s",
                                   x64_reg_name(o->base, 8));
        }
        if (o->index != X64_REG_NONE) {
            il += (size_t)snprintf(inside + il, sizeof inside - il, ",%%%s,%d",
                                   x64_reg_name(o->index, 8), o->scale);
        }
    }
    if (inside[0])
        snprintf(buf, cap, "%s(%s)", disp, inside);
    else
        snprintf(buf, cap, "%s", disp);
}

static void format_operand(const X64Insn *in, int idx, int insn_len, uint64_t addr,
                           int opwidth, char *buf, size_t cap) {
    const X64Op *o = &in->ops[idx];
    switch (o->kind) {
    case X64_OP_REG:
        snprintf(buf, cap, "%%%s", x64_reg_name(o->reg, o->size));
        break;
    case X64_OP_IMM: {
        if (is_branch(in->op)) {
            uint64_t target = addr + (uint64_t)insn_len + (uint64_t)o->imm;
            snprintf(buf, cap, "0x%" PRIx64, target);
        } else {
            int w = opwidth;
            if (is_shift(in->op)) w = 1;
            if (in->op == X64_PUSH) w = 8;
            uint64_t mask;
            if (w == 1) mask = 0xffull;
            else if (w == 2) mask = 0xffffull;
            else if (w == 4) mask = 0xffffffffull;
            else if (w == 8) mask = ~0ull;
            else mask = 0xffull;
            snprintf(buf, cap, "$0x%" PRIx64, ((uint64_t)o->imm) & mask);
        }
        break;
    }
    case X64_OP_MEM:
        format_mem(o, buf, cap);
        break;
    case X64_OP_LABEL:
        snprintf(buf, cap, "%s", o->label ? o->label : "?");
        break;
    default:
        buf[0] = 0;
        break;
    }
}

// Builds the mnemonic (with its objdump suffix) and the operand list into two
// pieces so the listing can column-align the mnemonic the way objdump does.
static void format_parts(const X64Insn *in, int insn_len, uint64_t addr, char *mnem,
                         size_t mcap, char *ops, size_t ocap) {
    int opw = data_width_of(in);
    char base[32];
    snprintf(base, sizeof base, "%s", base_mnemonic(in->op));
    int suffix_w = 0;
    bool suffix = false;
    if (in->op == X64_MOVSXD) {
        int destw = 4;
        for (int i = 0; i < in->nops; i++)
            if (in->ops[i].kind == X64_OP_REG && in->ops[i].size == 4) destw = 4;
            else if (in->ops[i].kind == X64_OP_REG && in->ops[i].size == 8) destw = 8;
        if (destw == 8) {
            snprintf(base, sizeof base, "movsl");
            suffix = true;
            suffix_w = 8;
        } else {
            snprintf(base, sizeof base, "movsxd");
        }
    } else if (in->op == X64_MOVZXB || in->op == X64_MOVZXW ||
               in->op == X64_MOVSXB || in->op == X64_MOVSXW) {
        suffix = true;
        for (int i = 0; i < in->nops; i++)
            if (in->ops[i].kind == X64_OP_REG && in->ops[i].size == 8) suffix_w = 8;
        if (!suffix_w) suffix_w = 4;
    } else if (in->op >= X64_SETO && in->op <= X64_SETG) {
        suffix = false;
    } else {
        int memw = 0;
        bool has_mem = false;
        bool has_reg = false;
        int memidx = -1;
        for (int i = 0; i < in->nops; i++) {
            if (in->ops[i].kind == X64_OP_MEM) {
                has_mem = true;
                memidx = i;
                memw = in->ops[i].size;
            }
            if (in->ops[i].kind == X64_OP_REG) has_reg = true;
        }
        if (has_mem && memidx >= 0) {
            bool setcc = in->op >= X64_SETO && in->op <= X64_SETG;
            if (is_shift(in->op)) {
                suffix = true;
                suffix_w = memw;
            } else if (!has_reg && !setcc) {
                suffix = true;
                suffix_w = memw;
            }
        }
    }
    static const char suffixes[] = {0, 'b', 'w', 0, 'l', 0, 0, 0, 'q'};
    if (suffix && suffix_w > 0 && suffix_w < 9 && suffixes[suffix_w]) {
        size_t bl = strlen(base);
        if (bl + 1 < mcap) {
            base[bl] = suffixes[suffix_w];
            base[bl + 1] = 0;
        }
    }
    snprintf(mnem, mcap, "%s", base);
    ops[0] = 0;
    size_t used = 0;
    for (int i = 0; i < in->nops; i++) {
        char one[160];
        format_operand(in, i, insn_len, addr, opw, one, sizeof one);
        used += (size_t)snprintf(ops + used, used < ocap ? ocap - used : 0, "%s%s",
                                 i ? "," : "", one);
    }
}

char *x64_format_insn(const X64Insn *in, int insn_len, uint64_t addr, char *buf, size_t cap) {
    char mnem[48], ops[256];
    format_parts(in, insn_len, addr, mnem, sizeof mnem, ops, sizeof ops);
    if (ops[0])
        snprintf(buf, cap, "%s %s", mnem, ops);
    else
        snprintf(buf, cap, "%s", mnem);
    return buf;
}

static bool print_lines(const uint8_t *bytes, size_t len, uint64_t addr, FILE *out,
                        bool listing, char *err, size_t errsz) {
    size_t off = 0;
    int line = 0;
    while (off < len) {
        X64Insn in;
        int used = 0;
        char derr[160];
        if (!x64_decode(bytes + off, len - off, &in, &used, derr, sizeof derr)) {
            snprintf(err, errsz, "at +0x%zx: %s", off, derr);
            return false;
        }
        if (!listing) {
            char text[384];
            x64_format_insn(&in, used, addr + off, text, sizeof text);
            fprintf(out, "%s\n", text);
        } else {
            char mnem[48], ops[256];
            format_parts(&in, used, addr + off, mnem, sizeof mnem, ops, sizeof ops);
            // objdump follows a rip-relative operand with the address it reaches,
            // eight spaces and `# 0x...`.
            char note[48];
            note[0] = 0;
            for (int k = 0; k < in.nops; k++) {
                const X64Op *o = &in.ops[k];
                if (o->kind == X64_OP_MEM && o->rip) {
                    uint64_t target = addr + off + (uint64_t)used + (uint64_t)o->disp;
                    snprintf(note, sizeof note, "        # 0x%" PRIx64, target);
                    break;
                }
            }
            int done = 0;
            while (done < used) {
                int chunk = used - done > 7 ? 7 : used - done;
                char bstr[32];
                size_t bl = 0;
                for (int k = 0; k < chunk; k++)
                    bl += (size_t)snprintf(bstr + bl, sizeof bstr - bl, "%02x ",
                                           bytes[off + (size_t)done + (size_t)k]);
                if (done == 0) {
                    if (ops[0])
                        fprintf(out, "%4" PRIx64 ":\t%-21s\t%-7s%s%s\n",
                                addr + off, bstr, mnem, ops, note);
                    else
                        fprintf(out, "%4" PRIx64 ":\t%-21s\t%s%s\n", addr + off, bstr,
                                mnem, note);
                } else
                    fprintf(out, "%4" PRIx64 ":\t%s\n", addr + off + (uint64_t)done,
                            bstr);
                done += chunk;
            }
        }
        off += (size_t)used;
        line++;
    }
    (void)line;
    return true;
}

bool x64_list(const uint8_t *bytes, size_t len, uint64_t addr, FILE *out, char *err,
              size_t errsz) {
    return print_lines(bytes, len, addr, out, true, err, errsz);
}

bool x64_disassemble(const uint8_t *bytes, size_t len, uint64_t addr, FILE *out,
                     char *err, size_t errsz) {
    return print_lines(bytes, len, addr, out, false, err, errsz);
}

// ---- code buffer ---------------------------------------------------------

void x64_code_init(X64Code *c) {
    memset(c, 0, sizeof *c);
    c->err[0] = 0;
}

void x64_code_free(X64Code *c) {
    free(c->data);
    free(c->labels);
    free(c->fixups);
    memset(c, 0, sizeof *c);
}

static bool code_reserve(X64Code *c, size_t need) {
    if (c->len + need <= c->cap) return true;
    size_t cap = c->cap ? c->cap : 128;
    while (cap < c->len + need) cap *= 2;
    uint8_t *nd = realloc(c->data, cap);
    if (!nd) {
        snprintf(c->err, sizeof c->err, "out of memory");
        return false;
    }
    c->data = nd;
    c->cap = cap;
    return true;
}

bool x64_code_byte(X64Code *c, uint8_t b) {
    if (!code_reserve(c, 1)) return false;
    c->data[c->len++] = b;
    return true;
}

bool x64_code_bytes(X64Code *c, const uint8_t *bytes, size_t n) {
    if (!code_reserve(c, n)) return false;
    memcpy(c->data + c->len, bytes, n);
    c->len += n;
    return true;
}

static bool add_fixup(X64Code *c, size_t at, const char *label) {
    if (c->nfixups == c->cap_fixups) {
        size_t cap = c->cap_fixups ? c->cap_fixups * 2 : 16;
        void *nf = realloc(c->fixups, cap * sizeof *c->fixups);
        if (!nf) {
            snprintf(c->err, sizeof c->err, "out of memory");
            return false;
        }
        c->fixups = nf;
        c->cap_fixups = cap;
    }
    c->fixups[c->nfixups].at = at;
    snprintf(c->fixups[c->nfixups].name, sizeof c->fixups[0].name, "%s", label);
    c->nfixups++;
    return true;
}

bool x64_code_rel32(X64Code *c, const char *label) {
    size_t at = c->len;
    uint8_t zero[4] = {0, 0, 0, 0};
    if (!x64_code_bytes(c, zero, 4)) return false;
    return add_fixup(c, at, label);
}

bool x64_code_emit(X64Code *c, const X64Insn *in) {
    uint8_t out[15];
    int n = 0;
    EncFixup fx;
    memset(&fx, 0, sizeof fx);
    char err[160];
    if (!encode_core(in, out, &n, &fx, true, err, sizeof err)) {
        snprintf(c->err, sizeof c->err, "%s", err);
        return false;
    }
    size_t base = c->len;
    if (!x64_code_bytes(c, out, (size_t)n)) return false;
    for (int i = 0; i < fx.n; i++) {
        if (!add_fixup(c, base + (size_t)fx.off[i], fx.label[i])) return false;
    }
    return true;
}

bool x64_place_label(X64Code *c, const char *name, size_t addr) {
    for (size_t i = 0; i < c->nlabels; i++) {
        if (strcmp(c->labels[i].name, name) == 0) {
            c->labels[i].addr = addr;
            c->labels[i].bound = 1;
            return true;
        }
    }
    if (c->nlabels == c->cap_labels) {
        size_t cap = c->cap_labels ? c->cap_labels * 2 : 16;
        void *nl = realloc(c->labels, cap * sizeof *c->labels);
        if (!nl) {
            snprintf(c->err, sizeof c->err, "out of memory");
            return false;
        }
        c->labels = nl;
        c->cap_labels = cap;
    }
    snprintf(c->labels[c->nlabels].name, sizeof c->labels[0].name, "%s", name);
    c->labels[c->nlabels].addr = addr;
    c->labels[c->nlabels].bound = 1;
    c->nlabels++;
    return true;
}

bool x64_bind_label(X64Code *c, const char *name) {
    return x64_place_label(c, name, c->len);
}

static bool label_address(X64Code *c, const char *name, size_t *out) {
    for (size_t i = 0; i < c->nlabels; i++) {
        if (c->labels[i].bound && strcmp(c->labels[i].name, name) == 0) {
            *out = c->labels[i].addr;
            return true;
        }
    }
    if (name[0] == '@') {
        char *end = NULL;
        errno = 0;
        unsigned long long v = strtoull(name + 1, &end, 10);
        if (errno == 0 && end && *end == 0) {
            *out = (size_t)v;
            return true;
        }
    }
    return false;
}

bool x64_finish(X64Code *c) {
    for (size_t i = 0; i < c->nfixups; i++) {
        size_t target = 0;
        if (!label_address(c, c->fixups[i].name, &target)) {
            snprintf(c->err, sizeof c->err, "undefined label '%s'", c->fixups[i].name);
            return false;
        }
        int64_t rel = (int64_t)target - (int64_t)(c->fixups[i].at + 4);
        if (rel < INT32_MIN || rel > INT32_MAX) {
            snprintf(c->err, sizeof c->err, "label '%s' is out of rel32 range",
                     c->fixups[i].name);
            return false;
        }
        put_i32(c->data + c->fixups[i].at, (int32_t)rel);
    }
    return true;
}

// ---- AT&T text assembler -------------------------------------------------

typedef struct {
    const char *name;
    X64Mnem op;
} MnemAlias;

static const MnemAlias mnem_aliases[] = {
    {"mov", X64_MOV}, {"movabs", X64_MOVABS},
    {"movzbl", X64_MOVZXB}, {"movzbq", X64_MOVZXB}, {"movzb", X64_MOVZXB},
    {"movzwl", X64_MOVZXW}, {"movzwq", X64_MOVZXW}, {"movzw", X64_MOVZXW},
    {"movsbl", X64_MOVSXB}, {"movsbq", X64_MOVSXB}, {"movsb", X64_MOVSXB},
    {"movswl", X64_MOVSXW}, {"movswq", X64_MOVSXW}, {"movsw", X64_MOVSXW},
    {"movslq", X64_MOVSXD}, {"movsl", X64_MOVSXD},
    {"lea", X64_LEA}, {"add", X64_ADD}, {"sub", X64_SUB}, {"and", X64_AND},
    {"or", X64_OR}, {"xor", X64_XOR}, {"cmp", X64_CMP}, {"test", X64_TEST},
    {"imul", X64_IMUL}, {"mul", X64_MUL}, {"div", X64_DIV}, {"idiv", X64_IDIV},
    {"neg", X64_NEG}, {"not", X64_NOT}, {"inc", X64_INC}, {"dec", X64_DEC},
    {"shl", X64_SHL}, {"shr", X64_SHR}, {"sar", X64_SAR},
    {"cltd", X64_CDQ}, {"cdq", X64_CDQ}, {"cqto", X64_CQO}, {"cqo", X64_CQO},
    {"seto", X64_SETO}, {"setno", X64_SETNO}, {"setb", X64_SETB},
    {"setae", X64_SETAE}, {"sete", X64_SETE}, {"setne", X64_SETNE},
    {"setbe", X64_SETBE}, {"seta", X64_SETA}, {"sets", X64_SETS},
    {"setns", X64_SETNS}, {"setp", X64_SETP}, {"setnp", X64_SETNP},
    {"setl", X64_SETL}, {"setge", X64_SETGE}, {"setle", X64_SETLE},
    {"setg", X64_SETG},
    {"jo", X64_JO}, {"jno", X64_JNO}, {"jb", X64_JB}, {"jae", X64_JAE},
    {"je", X64_JE}, {"jne", X64_JNE}, {"jbe", X64_JBE}, {"ja", X64_JA},
    {"js", X64_JS}, {"jns", X64_JNS}, {"jp", X64_JP}, {"jnp", X64_JNP},
    {"jl", X64_JL}, {"jge", X64_JGE}, {"jle", X64_JLE}, {"jg", X64_JG},
    {"jmp", X64_JMP}, {"call", X64_CALL}, {"ret", X64_RET},
    {"leave", X64_LEAVE}, {"push", X64_PUSH}, {"pop", X64_POP},
    {"nop", X64_NOP}, {"syscall", X64_SYSCALL}, {"ud2", X64_UD2},
    {"int3", X64_INT3},
    {"movsd", X64_MOVSD}, {"addsd", X64_ADDSD}, {"subsd", X64_SUBSD},
    {"mulsd", X64_MULSD}, {"divsd", X64_DIVSD}, {"ucomisd", X64_UCOMISD},
    {"cvtsi2sdq", X64_CVTSI2SDQ},
    {"cvttsd2siq", X64_CVttSD2SIQ}, {"cvttsd2sil", X64_CVttSD2SIL},
};

static bool mnem_from_name(const char *name, X64Mnem *out, int *suffix_size) {
    *suffix_size = 0;
    size_t n = strlen(name);
    static const struct {
        const char *name;
        X64Mnem op;
    } jcc_aliases[] = {
        {"jz", X64_JE},   {"jnz", X64_JNE},  {"jc", X64_JB},    {"jnc", X64_JAE},
        {"jnae", X64_JB}, {"jnb", X64_JAE},  {"jna", X64_JBE},  {"jnbe", X64_JA},
        {"jnge", X64_JL}, {"jnl", X64_JGE},  {"jng", X64_JLE},  {"jnle", X64_JG},
        {"jpe", X64_JP},  {"jpo", X64_JNP},
    };
    for (size_t i = 0; i < sizeof jcc_aliases / sizeof jcc_aliases[0]; i++) {
        if (strcmp(name, jcc_aliases[i].name) == 0) {
            *out = jcc_aliases[i].op;
            return true;
        }
    }
    for (size_t i = 0; i < sizeof mnem_aliases / sizeof mnem_aliases[0]; i++) {
        if (strcmp(name, mnem_aliases[i].name) == 0) {
            *out = mnem_aliases[i].op;
            return true;
        }
    }
    if (n >= 2) {
        char c = name[n - 1];
        int w = c == 'b' ? 1 : c == 'w' ? 2 : c == 'l' ? 4 : c == 'q' ? 8 : 0;
        if (w) {
            char buf[48];
            if (n - 1 < sizeof buf) {
                memcpy(buf, name, n - 1);
                buf[n - 1] = 0;
                for (size_t i = 0; i < sizeof mnem_aliases / sizeof mnem_aliases[0];
                     i++) {
                    if (strcmp(buf, mnem_aliases[i].name) == 0) {
                        *out = mnem_aliases[i].op;
                        *suffix_size = w;
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

static const char *skip_ws(const char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    return s;
}

static bool parse_int(const char **ps, int64_t *out) {
    const char *s = skip_ws(*ps);
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 0);
    if (end == s || errno != 0) return false;
    *out = (int64_t)v;
    *ps = end;
    return true;
}


static bool parse_operand(const char *text, bool branch, X64Op *out, char *why,
                          size_t whysz) {
    *out = blank_op();
    const char *s = skip_ws(text);
    if (*s == '$') {
        s++;
        int64_t v;
        if (!parse_int(&s, &v)) {
            snprintf(why, whysz, "expected an integer after '$'");
            return false;
        }
        if (*skip_ws(s)) {
            snprintf(why, whysz, "trailing text after immediate");
            return false;
        }
        out->kind = X64_OP_IMM;
        out->imm = v;
        return true;
    }
    if (*s == '%') {
        s++;
        char name[16];
        size_t n = 0;
        while (*s && (isalnum((unsigned char)*s)) && n + 1 < sizeof name)
            name[n++] = *s++;
        name[n] = 0;
        if (*skip_ws(s)) {
            snprintf(why, whysz, "trailing text after register");
            return false;
        }
        X64Reg r;
        int size;
        if (!reg_from_name(name, &r, &size)) {
            snprintf(why, whysz, "unknown register '%%%s'", name);
            return false;
        }
        out->kind = X64_OP_REG;
        out->reg = r;
        out->size = size;
        return true;
    }
    const char *open = strchr(s, '(');
    if (open) {
        const char *close = strchr(open, ')');
        if (!close) {
            snprintf(why, whysz, "memory operand is missing ')'");
            return false;
        }
        if (*skip_ws(close + 1)) {
            snprintf(why, whysz, "trailing text after memory operand");
            return false;
        }
        char disp_part[64];
        size_t dl = (size_t)(open - s);
        if (dl >= sizeof disp_part) {
            snprintf(why, whysz, "memory displacement is too long");
            return false;
        }
        memcpy(disp_part, s, dl);
        disp_part[dl] = 0;
        const char *dstart = skip_ws(disp_part);
        const char *dend = dstart + strlen(dstart);
        while (dend > dstart && isspace((unsigned char)dend[-1])) dend--;
        char dclean[64];
        size_t dcl = (size_t)(dend - dstart);
        memcpy(dclean, dstart, dcl);
        dclean[dcl] = 0;

        char inside[96];
        size_t il = (size_t)(close - open - 1);
        if (il >= sizeof inside) {
            snprintf(why, whysz, "memory operand is too long");
            return false;
        }
        memcpy(inside, open + 1, il);
        inside[il] = 0;

        out->kind = X64_OP_MEM;
        out->base = X64_REG_NONE;
        out->index = X64_REG_NONE;
        out->scale = 1;

        if (strcmp(dclean, "%rip") == 0) {
            snprintf(why, whysz, "%%rip must be inside the parentheses");
            return false;
        }
        if (dclean[0]) {
            const char *dp = dclean;
            int64_t v;
            if (parse_int(&dp, &v) && !*skip_ws(dp)) {
                out->disp = v;
                
            } else if (isalpha((unsigned char)dclean[0]) || dclean[0] == '_' ||
                       dclean[0] == '.') {
                out->label = strdup(dclean);
            } else {
                snprintf(why, whysz, "bad displacement '%s'", dclean);
                return false;
            }
        }

        // base, index, scale
        char pieces[3][32];
        int np = 0;
        const char *p = inside;
        for (;;) {
            const char *comma = strchr(p, ',');
            size_t l = comma ? (size_t)(comma - p) : strlen(p);
            const char *a = p;
            while (l && isspace((unsigned char)*a)) {
                a++;
                l--;
            }
            while (l && isspace((unsigned char)a[l - 1])) l--;
            if (np >= 3) {
                snprintf(why, whysz, "memory operand needs at most base, index, scale");
                return false;
            }
            if (l >= sizeof pieces[0]) {
                snprintf(why, whysz, "memory component is too long");
                return false;
            }
            memcpy(pieces[np], a, l);
            pieces[np][l] = 0;
            np++;
            if (!comma) break;
            p = comma + 1;
        }
        for (int k = 0; k < np; k++) {
            if (!pieces[k][0]) continue;
            if (k == 2) {
                const char *sp = pieces[k];
                int64_t sc;
                if (!parse_int(&sp, &sc) || *skip_ws(sp) ||
                    (sc != 1 && sc != 2 && sc != 4 && sc != 8)) {
                    snprintf(why, whysz, "scale must be 1, 2, 4 or 8");
                    return false;
                }
                out->scale = (int)sc;
                continue;
            }
            if (pieces[k][0] != '%') {
                snprintf(why, whysz, "expected a register in '(%s)'", inside);
                return false;
            }
            if (strcmp(pieces[k], "%rip") == 0) {
                if (k != 0 || np != 1) {
                    snprintf(why, whysz, "%%rip takes no base or index");
                    return false;
                }
                out->rip = 1;
                continue;
            }
            X64Reg r;
            int sz;
            if (!reg_from_name(pieces[k] + 1, &r, &sz)) {
                snprintf(why, whysz, "unknown register '%s'", pieces[k]);
                return false;
            }
            if (sz != 8) {
                snprintf(why, whysz, "address register '%s' must be 64-bit",
                         pieces[k]);
                return false;
            }
            if (k == 0) out->base = r;
            else {
                if (r == X64_RSP) {
                    snprintf(why, whysz, "rsp cannot be an index register");
                    return false;
                }
                out->index = r;
            }
        }
        if (out->rip && out->label) {
            // symbol stays in label for a fixup; disp is 0
        }
        return true;
    }
    // bare token: branch target
    char token[128];
    size_t tl = strlen(s);
    while (tl && isspace((unsigned char)s[tl - 1])) tl--;
    if (tl >= sizeof token) {
        snprintf(why, whysz, "operand is too long");
        return false;
    }
    memcpy(token, s, tl);
    token[tl] = 0;
    if (branch) {
        const char *tp = token;
        int64_t v;
        if (parse_int(&tp, &v) && !*skip_ws(tp)) {
            // a numeric branch target is an absolute address in the listing
            out->kind = X64_OP_LABEL;
            char nm[32];
            snprintf(nm, sizeof nm, "@%lld", (long long)v);
            out->label = strdup(nm);
            return true;
        }
        out->kind = X64_OP_LABEL;
        out->label = strdup(token);
        return true;
    }
    snprintf(why, whysz, "operand '%s' is not a register, immediate or memory", token);
    return false;
}

static char *trim_in_place(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    return s;
}


// Parses one instruction line (no label, no leading directive) into `in`.
// `s` is modified while splitting operand text.
static bool parse_insn_body(char *s, int lineno, X64Insn *in, char *err, size_t errsz) {
    // mnemonic
    char mnem[48];
    size_t ml = 0;
    while (*s && !isspace((unsigned char)*s) && ml + 1 < sizeof mnem)
        mnem[ml++] = *s++;
    mnem[ml] = 0;
    s = trim_in_place(s);
    X64Mnem op;
    int suffix = 0;
    if (!mnem_from_name(mnem, &op, &suffix)) {
        snprintf(err, errsz, "line %d: unknown mnemonic '%s'", lineno, mnem);
        return false;
    }
    // split operands on commas outside parentheses
    *in = x64_insn0(op);
    char *parts[4];
    int nparts = 0;
    {
        char *start = s;
        int depth = 0;
        for (char *q = s;; q++) {
            if (*q == '(') depth++;
            else if (*q == ')') depth--;
            else if (*q == ',' && depth == 0) {
                *q = 0;
                if (nparts < 4) parts[nparts++] = start;
                start = q + 1;
                continue;
            }
            if (*q == 0) {
                if (*trim_in_place(start)) {
                    if (nparts < 4) parts[nparts++] = start;
                }
                break;
            }
        }
    }
    if (nparts > 3) {
        snprintf(err, errsz, "line %d: at most three operands", lineno);
        return false;
    }
    bool branch = is_branch(op);
    for (int k = 0; k < nparts; k++) {
        char why[256];
        if (!parse_operand(parts[k], branch, &(*in).ops[k], why, sizeof why)) {
            snprintf(err, errsz, "line %d: %s", lineno, why);
                return false;
        }
        (*in).nops++;
    }
    // assign memory data widths from the suffix, the mnemonic, or a
    // register sibling
    for (int k = 0; k < (*in).nops; k++) {
        X64Op *o = &(*in).ops[k];
        if (o->kind != X64_OP_MEM || o->size) continue;
        if (suffix) {
            o->size = suffix;
            continue;
        }
        if (op == X64_MOVZXB || op == X64_MOVSXB) {
            o->size = 1;
            continue;
        }
        if (op == X64_MOVZXW || op == X64_MOVSXW) {
            o->size = 2;
            continue;
        }
        if (op == X64_MOVSXD) {
            o->size = 4;
            continue;
        }
        if (op == X64_LEA) {
            o->size = 0;
            continue;
        }
        if (op >= X64_SETO && op <= X64_SETG) {
            o->size = 1;
            continue;
        }
        for (int j = 0; j < (*in).nops; j++) {
            if ((*in).ops[j].kind == X64_OP_REG &&
                !(is_shift(op) && (*in).ops[j].reg == X64_RCX &&
                  (*in).ops[j].size == 1)) {
                o->size = (*in).ops[j].size;
                break;
            }
        }
        if (!o->size && !(op == X64_LEA)) {
            snprintf(err, errsz,
                     "line %d: memory operand needs a size suffix",
                     lineno);
                return false;
        }
    }
    return true;
}

bool x64_parse_insn_line(const char *line, X64Insn *out, char *err, size_t errsz) {
    char copy[1024];
    size_t n = strlen(line);
    if (n >= sizeof copy) {
        snprintf(err, errsz, "instruction line is too long");
        return false;
    }
    memcpy(copy, line, n + 1);
    char *h = strchr(copy, '#');
    if (h) *h = 0;
    char *s = trim_in_place(copy);
    return parse_insn_body(s, 1, out, err, errsz);
}

bool x64_assemble(const char *text, X64Code *out, char *err, size_t errsz) {
    x64_code_init(out);
    char local_err[256];
    if (!err) {
        err = local_err;
        errsz = sizeof local_err;
    }
    const char *p = text;
    int lineno = 0;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        char line[1024];
        if (linelen >= sizeof line) {
            snprintf(err, errsz, "line %d: line is too long", lineno + 1);
            x64_code_free(out);
            return false;
        }
        memcpy(line, p, linelen);
        line[linelen] = 0;
        p = eol ? eol + 1 : p + linelen;
        lineno++;
        // strip comments
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        char *s = trim_in_place(line);
        for (;;) {
            if (!*s) break;
            // label definition (possibly followed by an instruction)
            char *colon = strchr(s, ':');
            bool is_label = false;
            if (colon) {
                bool okname = colon != s;
                for (char *q = s; q < colon && okname; q++) {
                    unsigned char ch = (unsigned char)*q;
                    if (!(isalnum(ch) || ch == '_' || ch == '.' || ch == '$'))
                        okname = false;
                }
                is_label = okname;
            }
            if (is_label) {
                char name[64];
                size_t nl = (size_t)(colon - s);
                if (nl >= sizeof name) {
                    snprintf(err, errsz, "line %d: label name is too long", lineno);
                    x64_code_free(out);
                    return false;
                }
                memcpy(name, s, nl);
                name[nl] = 0;
                if (!x64_bind_label(out, name)) {
                    snprintf(err, errsz, "line %d: %s", lineno, out->err);
                    x64_code_free(out);
                    return false;
                }
                s = trim_in_place(colon + 1);
                continue;
            }
            X64Insn in;
            if (!parse_insn_body(s, lineno, &in, err, errsz)) {
                x64_code_free(out);
                return false;
            }
            if (!x64_code_emit(out, &in)) {
                snprintf(err, errsz, "line %d: %s", lineno, out->err);
                x64_code_free(out);
                return false;
            }
            s = trim_in_place(s + 0);
            break;
        }
    }
    if (!x64_finish(out)) {
        snprintf(err, errsz, "%s", out->err);
        x64_code_free(out);
        return false;
    }
    return true;
}

// ---- command-line doors --------------------------------------------------

static char *read_file_all(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long n = ftell(f);
    if (n < 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *buf = malloc((size_t)n + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;
    if (out_len) *out_len = got;
    return buf;
}

int x64_cli_assemble(const char *path, const char *out_path) {
    char *text = read_file_all(path, NULL);
    if (!text) {
        fprintf(stderr, "tandem: cannot read %s: %s\n", path, strerror(errno));
        return 1;
    }
    X64Code code;
    char err[300];
    if (!x64_assemble(text, &code, err, sizeof err)) {
        fprintf(stderr, "tandem: %s: %s\n", path, err);
        free(text);
        return 1;
    }
    free(text);
    if (out_path) {
        FILE *f = fopen(out_path, "wb");
        if (!f) {
            fprintf(stderr, "tandem: cannot write %s: %s\n", out_path,
                    strerror(errno));
            x64_code_free(&code);
            return 1;
        }
        if (code.len && fwrite(code.data, 1, code.len, f) != code.len) {
            fprintf(stderr, "tandem: cannot write %s: %s\n", out_path,
                    strerror(errno));
            fclose(f);
            x64_code_free(&code);
            return 1;
        }
        fclose(f);
    }
    char lerr[300];
    bool ok = x64_list(code.data, code.len, 0, stdout, lerr, sizeof lerr);
    x64_code_free(&code);
    if (!ok) {
        fprintf(stderr, "tandem: listing failed: %s\n", lerr);
        return 1;
    }
    return 0;
}

int x64_cli_disassemble(const char *path) {
    size_t len = 0;
    char *bytes = read_file_all(path, &len);
    if (!bytes) {
        fprintf(stderr, "tandem: cannot read %s: %s\n", path, strerror(errno));
        return 1;
    }
    char err[300];
    bool ok = x64_disassemble((const uint8_t *)bytes, len, 0, stdout, err, sizeof err);
    free(bytes);
    if (!ok) {
        fprintf(stderr, "tandem: %s: %s\n", path, err);
        return 1;
    }
    return 0;
}
