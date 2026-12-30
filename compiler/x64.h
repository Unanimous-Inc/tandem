// x86-64 code generation from our own IR (docs/without-llvm.md §2).
//
// The frame-slot backend is the correctness oracle: every IR value gets a
// stack slot at -8(%rbp), -16(%rbp), ... and each instruction is lowered with
// rax/rcx as scratch. Assembly is emitted as GAS AT&T text into a Buf, which
// the build compiles with the platform assembler until the ELF writer lands.

#ifndef TANDEM_X64_H
#define TANDEM_X64_H

#include "tandemc.h"
#include "ast.h"
#include "ir.h"

typedef struct X64Ctx {
    Buf *out;
    const IrModule *mod;
    const IrFunc *fn;
    uint32_t frame_bytes;
    int64_t *slot;      // IrVal -> offset from %rbp (negative), one per value
    uint32_t nslots;
    int label_seq;
    uint32_t saved_mask; // callee-saved regs actually used (rbx,r12..r15 bits 0..4)
    bool have_frame;
    bool local_gc;
} X64Ctx;

// Append one line of assembly text (fmt does not need a trailing newline).
void x64_line(X64Ctx *ctx, const char *fmt, ...);
// Frame offset of an IR value (e.g. -16). Returns 0 for an unslotted value.
int64_t x64_slot(const X64Ctx *ctx, IrVal v);
// Load/store an IR value between its frame slot and an x86 register name
// (%rax, %rdi, ...). The slot is always 8 bytes wide.
void x64_load_slot(X64Ctx *ctx, IrVal v, const char *reg);
void x64_store_slot(X64Ctx *ctx, IrVal v, const char *reg);
// A fresh local label number (.Lx86_N).
int x64_new_label(X64Ctx *ctx);

// Emit a whole module as x86-64 assembly text.
bool x64_emit_module(const IrModule *m, Buf *out);
bool x64_emit_module_mode(const IrModule *m, Buf *out, bool local_gc);

// Emit one function. Returns false on an unsupported instruction.
bool x64_emit_func(X64Ctx *ctx, const IrFunc *fn);

// ---- optional lowering hooks (one per x64_*.c unit) ----------------------
// Each unit supplies a weak definition in its own translation unit. x64.c
// checks the symbol exists (via the weak pointer) and calls it before its
// integer fallback. A hook returns true when it emitted the instruction.

// compiler/x64_sse.c: f64 arithmetic, fcmp, conversions, f64 load/store.
bool x64_sse_emit(X64Ctx *ctx, const IrInst *i);

// compiler/x64_rt.c: runtime call marshalling (returns false to use the
// generic SysV sequence in x64.c).
bool x64_rt_lower_call(X64Ctx *ctx, const IrInst *i, char *err, size_t errcap);

// compiler/x64_closure.c: function values and indirect calls.
bool x64_closure_emit_call(X64Ctx *ctx, const IrInst *i);

// compiler/x64_eh.c: exception checks after calls / landing pads.
bool x64_eh_after_call(X64Ctx *ctx, const IrInst *i);

// compiler/x64_gc.c: safepoint marking before/after calls.
bool x64_gc_safepoint(X64Ctx *ctx, const IrInst *i);

// compiler/x64_coro.c: coroutine entry/switch recognition.
bool x64_coro_emit(X64Ctx *ctx, const IrInst *i);

// compiler/x64_strcol.c: string/array/collection intrinsics.
bool x64_strcol_emit(X64Ctx *ctx, const IrInst *i);

// compiler/x64_cabi.c: C-ABI entry points.
bool x64_cabi_enter(X64Ctx *ctx, const IrFunc *fn);

// compiler/x64_layout.c: field/aggregate address intrinsics.
bool x64_layout_emit(X64Ctx *ctx, const IrInst *i);

// ---- lowering from the analysed tree (temporary until S1 lowering lands) --
// Lower an analysed program to our IR. Supports the integer core and the
// minimal std surface examples/01-hello.tdm needs.
IrModule *x64_lower_program(Analyzed *a, int tier);
IrModule *x64_lower_runtime_module(Analyzed *a, DynSurface *surface, const char *tag);

#endif
