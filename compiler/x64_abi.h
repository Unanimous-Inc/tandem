// The x86-64 System V calling convention and stack frame layout for the own
// backend (docs/without-llvm.md §2).
//
// An argument is classified into at most two eightbytes. Scalar integers and
// pointers are one INTEGER eightbyte, f64 is one SSE eightbyte, and a 16-byte
// aggregate (for the C ABI: tdm_str/tdm_slice are {ptr,len}) is two classes
// supplied by its caller. Anything larger, or any eightbyte the caller marks
// MEMORY, is passed on the stack whole. Every argument that has enough free
// registers for all its INTEGER/SSE eightbytes goes in registers
// (`rdi, rsi, rdx, rcx, r8, r9` and `xmm0`-`xmm7`); otherwise the whole
// argument goes on the stack and consumes no registers. A MEMORY return takes a
// hidden destination pointer in `rdi` and answers it in `rax`.
//
// A frame is `rbp`-based and 16-byte aligned:
//
//   rbp + 16 ...   incoming stack arguments (callee)
//   rbp + 8        return address
//   rbp + 0        saved rbp
//   rbp - 8 ...    saved callee-saved registers (rbx, r12-r15), when used
//   below them     the 8-byte local slots
//   below them     the 176-byte variadic register-save area (16-byte aligned)
//   rsp + 0 ...    outgoing stack arguments for a call
//
// `push %rbp; mov %rsp, %rbp; sub $frame_size, %rsp` with `frame_size` a
// multiple of 16 leaves `rsp` 16-byte aligned at every call, so the callee
// enters with `rsp % 16 == 8` as the ABI requires. The red zone is not used.
//
// A variadic callee saves `rdi`-`r9` at offsets 0..40 and `xmm0`-`xmm7` at
// 48, 64, ..., 160 of the register-save area; a variadic caller puts the number
// of vector registers used in `%al`.

#ifndef TANDEM_X64_ABI_H
#define TANDEM_X64_ABI_H

#include "tandemc.h"

#define X64_GP_ARG_COUNT 6
#define X64_XMM_ARG_COUNT 8

#define X64_VARARGS_GP_BYTES 48
#define X64_VARARGS_XMM_BYTES 128
#define X64_VARARGS_SAVE_BYTES 176

#define X64_REG_NONE 0xff

// Bits for X64FrameSpec.saved_gp.
enum {
    X64_SAVE_RBX = 1u << 0,
    X64_SAVE_R12 = 1u << 1,
    X64_SAVE_R13 = 1u << 2,
    X64_SAVE_R14 = 1u << 3,
    X64_SAVE_R15 = 1u << 4,
    X64_SAVE_ALL = 0x1f
};

extern const char *const x64_gp_arg_regs[X64_GP_ARG_COUNT];
extern const char *const x64_xmm_arg_regs[X64_XMM_ARG_COUNT];
extern const char *const x64_gp_ret_regs[2];
extern const char *const x64_xmm_ret_regs[2];
extern const char *const x64_callee_saved_regs[5];

typedef enum {
    X64_CLASS_NONE = 0,
    X64_CLASS_INTEGER,
    X64_CLASS_SSE,
    X64_CLASS_MEMORY
} X64Class;

typedef struct {
    int n_eightbytes;    // 0 (void), 1 or 2; more than 2 is refused at layout
    X64Class cls[2];
    int size;            // bytes; stack arguments round this up to a multiple of 8
} X64ArgType;

X64ArgType x64_arg_void(void);
X64ArgType x64_arg_int(int bytes);
X64ArgType x64_arg_sse(void);
X64ArgType x64_arg_struct2(X64Class lo, X64Class hi, int bytes);
X64ArgType x64_arg_memory(int bytes);

// Where one outgoing argument goes. `gp`/`xmm` are register indices into the
// argument-register tables, or X64_REG_NONE. `stack_off` is the byte offset
// from `rsp` at the call instruction (the first stack argument is at 0).
typedef struct {
    bool on_stack;
    uint8_t gp[2];
    uint8_t xmm[2];
    int32_t stack_off;
    int32_t stack_size;
} X64ArgLoc;

typedef struct {
    X64ArgLoc *args;
    int nargs;
    int gp_used;
    int xmm_used;
    int stack_bytes;
    bool uses_sse;    // the call sets %al = xmm_used when it is variadic
    bool sret;        // MEMORY return: the caller passed the destination in %rdi
} X64CallLayout;

// Lays out one call's arguments into `locs` (nargs entries). `ret` is the
// callee's return type; a MEMORY return reserves `rdi` for the hidden pointer.
// Returns the total outgoing stack bytes.
int x64_abi_layout_call(X64ArgType ret, const X64ArgType *args, int nargs,
                        X64ArgLoc *locs, X64CallLayout *out);

// The same for a function's incoming parameters. `stack_off` is the byte offset
// from `rbp` (+16 for the first stack argument, then consecutive 8-byte slots);
// `gp`/`xmm` are the registers that carry them at entry.
typedef struct {
    bool on_stack;
    uint8_t gp[2];
    uint8_t xmm[2];
    int32_t stack_off;
    int32_t stack_size;
} X64ParamLoc;

typedef struct {
    X64ParamLoc *params;
    int nparams;
    int gp_used;
    int xmm_used;
    int stack_bytes;
    bool sret;        // the hidden return pointer arrives in %rdi
} X64ParamLayout;

int x64_abi_layout_params(X64ArgType ret, const X64ArgType *params, int nparams,
                          X64ParamLoc *locs, X64ParamLayout *out);

typedef struct {
    bool memory;      // hidden pointer; the callee writes through it
    int n;            // 0, 1 or 2 eightbytes
    X64Class cls[2];  // INTEGER uses rax then rdx; SSE uses xmm0 then xmm1
} X64RetLoc;

X64RetLoc x64_abi_layout_ret(X64ArgType ret);

typedef struct {
    int slots;         // number of 8-byte local frame slots
    int call_stack;    // largest outgoing stack-argument area of any call
    unsigned saved_gp; // X64_SAVE_* bits for the callee-saved registers touched
    bool variadic;     // prologue saves the argument registers for va_list
} X64FrameSpec;

typedef struct {
    int saved_count;
    uint8_t saved[5];  // indices into x64_callee_saved_regs
    int slots;
    int slot_base;     // slot i is at -(slot_base + 8 * i)
    int regsave_off;   // rbp-relative offset of the 176-byte area, 0 when absent
    int frame_size;    // bytes subtracted from rsp; a multiple of 16
    bool variadic;
} X64Frame;

void x64_abi_frame_layout(const X64FrameSpec *spec, X64Frame *out);
int x64_abi_slot_offset(const X64Frame *f, int slot); // negative rbp offset
int x64_abi_save_offset(const X64Frame *f, int k);    // negative rbp offset

// Emit the function symbol, `push %rbp`, the frame, the callee-saved stores and
// the variadic register saves.
void x64_abi_emit_prologue(Buf *out, const char *label, const X64Frame *f);
// Restore the callee-saved registers, tear the frame down and return.
void x64_abi_emit_epilogue(Buf *out, const X64Frame *f);

// Convenience wrappers for an emitter that already computed its own frame size:
// `frame_bytes` is the total `sub` amount (a multiple of 16), `saved_gp_mask`
// uses the X64_SAVE_* bits, and the first saved register lives at -8(%rbp).
// A variadic function gets its 176-byte register-save area at the bottom of the
// frame ([rsp, rsp + 176)), so `frame_bytes` must include it and the function
// must not keep outgoing stack arguments there; use x64_abi_frame_layout when
// both are needed in one function. The function label is emitted by the caller.
void x64_abi_prologue(Buf *out, const char *fn, uint32_t frame_bytes,
                      uint32_t saved_gp_mask, bool variadic);
void x64_abi_epilogue(Buf *out, uint32_t frame_bytes, uint32_t saved_gp_mask);

// Emit `%al` = xmm_used (for a variadic call) and the call itself. `callee` is
// a symbol name; `@PLT` is appended unless the name already carries an '@'.
void x64_abi_emit_call(Buf *out, const char *callee, const X64CallLayout *layout,
                       bool variadic);

// Layout of the va_list structure the variadic prologue's save area feeds.
typedef struct {
    unsigned gp_offset;        // 8 * named integer registers consumed
    unsigned fp_offset;        // 48 + 16 * named SSE registers consumed
    void *overflow_arg_area;   // first stack-passed argument (rbp + 16)
    void *reg_save_area;       // the 176-byte register-save area
} X64VaList;

#endif
