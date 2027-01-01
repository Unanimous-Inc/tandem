// Tandem's own x86-64 instruction encoder.
//
// One table drives encoding: every instruction form the compiler emits is a
// row naming its operand shapes, its opcode recipe and its immediate rule.
// Operands are a checked model -- register width, immediate range, memory
// form -- so an instruction a row cannot encode is refused with a sentence
// instead of emitting wrong bytes.
//
// The same module decodes the bytes back into an instruction and formats it in
// AT&T syntax the way GNU objdump prints them; `tandem asm --assemble` and
// `tandem asm --disassemble` are the command-line doors to it, and the tests
// hold both directions against objdump on the same bytes.
//
// Operand order is AT&T throughout: source first, destination last. Three
// operand imul is `imul $imm, src, dst`.

#ifndef X64ASM_H
#define X64ASM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef enum {
    X64_RAX = 0,
    X64_RCX = 1,
    X64_RDX = 2,
    X64_RBX = 3,
    X64_RSP = 4,
    X64_RBP = 5,
    X64_RSI = 6,
    X64_RDI = 7,
    X64_R8 = 8,
    X64_R9 = 9,
    X64_R10 = 10,
    X64_R11 = 11,
    X64_R12 = 12,
    X64_R13 = 13,
    X64_R14 = 14,
    X64_R15 = 15,
    X64_XMM0 = 16,
    X64_XMM15 = 31,
    X64_REG_NONE = -1
} X64Reg;

enum { X64_SZ_B = 1, X64_SZ_W = 2, X64_SZ_D = 4, X64_SZ_Q = 8 };

typedef enum {
    X64_OP_NONE = 0,
    X64_OP_REG,
    X64_OP_IMM,
    X64_OP_MEM,
    X64_OP_LABEL,
} X64OpKind;

typedef struct {
    X64OpKind kind;
    int size;             // data width of REG/MEM (X64_SZ_*)
    X64Reg reg;           // REG
    X64Reg base, index;   // MEM; X64_REG_NONE when absent
    int scale;            // MEM index scale: 1, 2, 4, 8
    int rip;              // MEM: rip-relative
    int64_t disp;         // MEM displacement
    int disp_explicit;    // decoder: the encoding carries a displacement
    int64_t imm;          // IMM (or decoded relative displacement of a branch)
    const char *label;    // LABEL target, or MEM symbol for rip-relative
} X64Op;

typedef enum {
    X64_MOV,
    X64_MOVABS,
    X64_MOVZXB, // movz{b,l,q}
    X64_MOVZXW, // movz{w,l,q}
    X64_MOVSXB, // movs{b,l,q}
    X64_MOVSXW, // movs{w,l,q}
    X64_MOVSXD, // movslq
    X64_LEA,
    X64_ADD,
    X64_SUB,
    X64_AND,
    X64_OR,
    X64_XOR,
    X64_CMP,
    X64_TEST,
    X64_IMUL,
    X64_MUL,
    X64_DIV,
    X64_IDIV,
    X64_NEG,
    X64_NOT,
    X64_INC,
    X64_DEC,
    X64_SHL,
    X64_SHR,
    X64_SAR,
    X64_CDQ, // cltd
    X64_CQO, // cqto
    X64_SETO,
    X64_SETNO,
    X64_SETB,
    X64_SETAE,
    X64_SETE,
    X64_SETNE,
    X64_SETBE,
    X64_SETA,
    X64_SETS,
    X64_SETNS,
    X64_SETP,
    X64_SETNP,
    X64_SETL,
    X64_SETGE,
    X64_SETLE,
    X64_SETG,
    X64_JO,
    X64_JNO,
    X64_JB,
    X64_JAE,
    X64_JE,
    X64_JNE,
    X64_JBE,
    X64_JA,
    X64_JS,
    X64_JNS,
    X64_JP,
    X64_JNP,
    X64_JL,
    X64_JGE,
    X64_JLE,
    X64_JG,
    X64_JMP,
    X64_CALL,
    X64_RET,
    X64_LEAVE,
    X64_PUSH,
    X64_POP,
    X64_NOP,
    X64_SYSCALL,
    X64_UD2,
    X64_INT3,
    X64_MOVSD,   // movsd (SSE2 scalar double load/store)
    X64_ADDSD,
    X64_SUBSD,
    X64_MULSD,
    X64_DIVSD,
    X64_UCOMISD,
    X64_CVTSI2SDQ,
    X64_CVttSD2SIQ,
    X64_CVttSD2SIL,
    X64_MNEM_COUNT
} X64Mnem;

typedef struct {
    X64Mnem op;
    X64Op ops[3];
    int nops;
} X64Insn;

// ---- operand constructors ------------------------------------------------

X64Op x64_reg(X64Reg reg, int size);
X64Op x64_imm(int64_t value);
X64Op x64_mem(X64Reg base, int64_t disp, int size);
X64Op x64_mem_sib(X64Reg base, X64Reg index, int scale, int64_t disp, int size);
X64Op x64_rip(int64_t disp, int size);
X64Op x64_rip_label(const char *label, int size);
X64Op x64_label(const char *label);

// The AT&T spelling of a register at width 1, 4 or 8 ("al", "eax", "rax").
const char *x64_reg_name(X64Reg reg, int size);

X64Insn x64_insn0(X64Mnem op);
X64Insn x64_insn1(X64Mnem op, X64Op a);
X64Insn x64_insn2(X64Mnem op, X64Op a, X64Op b);
X64Insn x64_insn3(X64Mnem op, X64Op a, X64Op b, X64Op c);

// ---- one instruction to bytes --------------------------------------------

// Encodes `in` into `out` (at most 15 bytes). Refuses label operands: those
// need `X64Code` to resolve them. Returns false with a sentence in `err`.
bool x64_encode(const X64Insn *in, uint8_t out[15], int *out_len, char *err, size_t errsz);

// Decodes one instruction from `bytes`. `used` is its length. Branch operands
// decode as X64_OP_IMM holding the relative displacement.
bool x64_decode(const uint8_t *bytes, size_t len, X64Insn *out, int *used, char *err,
                size_t errsz);

// Formats one instruction as AT&T text with the mnemonics and suffixes objdump
// prints. `insn_len` is its encoded length (branches resolve against
// `addr + insn_len`). Returns `buf`.
char *x64_format_insn(const X64Insn *in, int insn_len, uint64_t addr, char *buf, size_t cap);

// Writes the objdump-style listing of `bytes` at base address `addr`:
// address, hex bytes, mnemonic and operands. Refuses bytes it cannot decode.
bool x64_list(const uint8_t *bytes, size_t len, uint64_t addr, FILE *out, char *err,
              size_t errsz);

// Writes AT&T assembly text (one instruction per line, numeric branch targets)
// that `x64_assemble` can read back to the same bytes.
bool x64_disassemble(const uint8_t *bytes, size_t len, uint64_t addr, FILE *out, char *err,
                     size_t errsz);

// ---- flat byte buffer with labels and fixups -----------------------------

typedef struct {
    uint8_t *data;
    size_t len, cap;
    struct {
        char name[64];
        size_t addr;
        int bound;
    } *labels;
    size_t nlabels, cap_labels;
    struct {
        size_t at;
        char name[64];
    } *fixups;
    size_t nfixups, cap_fixups;
    char err[256];
} X64Code;

void x64_code_init(X64Code *c);
void x64_code_free(X64Code *c);

// Appends one instruction. A label operand (or a rip-relative memory with a
// label) records a rel32 fixup resolved by `x64_finish`.
bool x64_code_emit(X64Code *c, const X64Insn *in);

// Raw bytes and a raw rel32 fixup, for encodings outside the table.
bool x64_code_bytes(X64Code *c, const uint8_t *bytes, size_t n);
bool x64_code_rel32(X64Code *c, const char *label);
bool x64_code_byte(X64Code *c, uint8_t b);

// Binds a label at the current end of the buffer (or at an explicit address).
bool x64_bind_label(X64Code *c, const char *name);
bool x64_place_label(X64Code *c, const char *name, size_t addr);

// Resolves every pending fixup; fails naming a label that was never bound.
bool x64_finish(X64Code *c);

// Parses one instruction line (mnemonic and operands, no label, no directive)
// into `out`. Does not encode it; x64_code_emit does.
bool x64_parse_insn_line(const char *line, X64Insn *out, char *err, size_t errsz);

// Assembles AT&T text into `out` (the caller frees nothing extra; `out` holds
// its own buffer). Returns false with a line-numbered sentence in `err`.
bool x64_assemble(const char *text, X64Code *out, char *err, size_t errsz);

// Command-line doors used by `tandem asm --assemble` and `--disassemble`.
int x64_cli_assemble(const char *path, const char *out_path);
int x64_cli_disassemble(const char *path);

#endif
