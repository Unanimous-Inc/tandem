// The SysV x86-64 ABI module's own unit checks, and the generator that emits
// the assembly the C probe (tests/x64_abi_probe.c) exercises.
//
//   x64_abi_test                 run the layout assertions
//   x64_abi_test OUT.s           assertions, then write the assembly to OUT.s
//
// The emitted assembly is built only through compiler/x64_abi.h, so a wrong
// layout, frame offset, register save or varargs area makes the C probe fail.

#include "x64_abi.h"

#include <stdlib.h>
#include <string.h>

static int failures;

static void check(bool cond, const char *what) {
    if (!cond) {
        fprintf(stderr, "FAIL  %s\n", what);
        failures++;
    }
}

static void check_int(long got, long want, const char *what) {
    if (got != want) {
        fprintf(stderr, "FAIL  %s (got %ld, want %ld)\n", what, got, want);
        failures++;
    }
}

static void unit_tests(void) {
    X64ArgType ints[10];
    X64ArgLoc locs[10];
    X64CallLayout cl;

    for (int i = 0; i < 10; i++) ints[i] = x64_arg_int(8);

    // Six integer arguments go in rdi..r9; the seventh starts the stack at 0.
    int sp = x64_abi_layout_call(x64_arg_void(), ints, 7, locs, &cl);
    check_int(sp, 8, "7 ints use one 8-byte stack slot");
    check_int(cl.gp_used, 6, "6 integer registers used");
    for (int i = 0; i < 6; i++) {
        char msg[64];
        snprintf(msg, sizeof msg, "int %d in gp register %d", i, i);
        check(!locs[i].on_stack && locs[i].gp[0] == i, msg);
    }
    check(locs[6].on_stack && locs[6].stack_off == 0 && locs[6].stack_size == 8,
          "7th int is the first stack argument");
    sp = x64_abi_layout_call(x64_arg_void(), ints, 8, locs, &cl);
    check_int(sp, 16, "8 ints use two 8-byte stack slots");
    check(locs[7].on_stack && locs[7].stack_off == 8, "8th int is at stack offset 8");

    // SSE and integer registers are allocated independently.
    X64ArgType mix[2] = {x64_arg_int(8), x64_arg_sse()};
    x64_abi_layout_call(x64_arg_void(), mix, 2, locs, &cl);
    check(locs[0].gp[0] == 0 && locs[1].xmm[0] == 0 && cl.gp_used == 1 &&
              cl.xmm_used == 1,
          "integer and SSE argument registers are independent");

    // A 16-byte aggregate needing two registers that do not both exist goes
    // wholly to the stack and leaves the free register for the next argument.
    X64ArgType agg_after[7];
    for (int i = 0; i < 5; i++) agg_after[i] = x64_arg_int(8);
    agg_after[5] = x64_arg_struct2(X64_CLASS_INTEGER, X64_CLASS_INTEGER, 16);
    agg_after[6] = x64_arg_int(8);
    sp = x64_abi_layout_call(x64_arg_void(), agg_after, 7, locs, &cl);
    check(locs[5].on_stack && locs[5].stack_off == 0 && locs[5].stack_size == 16,
          "16-byte aggregate with one GP register left goes whole to the stack");
    check(!locs[6].on_stack && locs[6].gp[0] == 5,
          "the free GP register still serves the next argument");
    check_int(sp, 16, "only the aggregate occupies the stack");
    check_int(cl.gp_used, 6, "register count does not reserve a split aggregate");

    // Nine doubles: eight in xmm0-xmm7, the ninth on the stack.
    X64ArgType dbls[9];
    for (int i = 0; i < 9; i++) dbls[i] = x64_arg_sse();
    sp = x64_abi_layout_call(x64_arg_void(), dbls, 9, locs, &cl);
    check_int(cl.xmm_used, 8, "8 SSE argument registers used");
    check(locs[8].on_stack && locs[8].stack_off == 0 && sp == 8,
          "9th double is the first stack argument");

    // Return classification.
    X64RetLoc rl = x64_abi_layout_ret(x64_arg_int(8));
    check(!rl.memory && rl.n == 1 && rl.cls[0] == X64_CLASS_INTEGER,
          "integer return is rax");
    rl = x64_abi_layout_ret(x64_arg_struct2(X64_CLASS_INTEGER, X64_CLASS_INTEGER, 16));
    check(!rl.memory && rl.n == 2 && rl.cls[1] == X64_CLASS_INTEGER,
          "16-byte integer struct returns in rax:rdx");
    rl = x64_abi_layout_ret(x64_arg_struct2(X64_CLASS_INTEGER, X64_CLASS_SSE, 16));
    check(!rl.memory && rl.n == 2 && rl.cls[0] == X64_CLASS_INTEGER &&
              rl.cls[1] == X64_CLASS_SSE,
          "mixed struct returns its first eightbyte in rax and second in xmm0");
    rl = x64_abi_layout_ret(x64_arg_memory(24));
    check(rl.memory, "24-byte return is a hidden pointer");
    rl = x64_abi_layout_ret(x64_arg_struct2(X64_CLASS_INTEGER, X64_CLASS_INTEGER, 24));
    check(rl.memory, "a 24-byte struct is returned in memory even with classes set");
    rl = x64_abi_layout_ret(x64_arg_void());
    check(!rl.memory && rl.n == 0, "void return has no location");

    // A MEMORY return reserves rdi for the hidden pointer.
    X64ArgType one = x64_arg_int(8);
    sp = x64_abi_layout_call(x64_arg_memory(24), &one, 1, locs, &cl);
    check(cl.sret && locs[0].gp[0] == 1 && cl.gp_used == 2 && sp == 0,
          "hidden sret pointer takes rdi and arguments follow");

    // Parameter layout: the same assignment with rbp-relative stack offsets.
    X64ParamLoc pl[8];
    X64ParamLayout pll;
    x64_abi_layout_params(x64_arg_void(), ints, 8, pl, &pll);
    check(!pl[0].on_stack && pl[0].gp[0] == 0, "parameter 0 is in rdi");
    check(pl[6].on_stack && pl[6].stack_off == 16 && pl[7].stack_off == 24,
          "stack parameters start at 16(%rbp), 8 bytes apart");
    check_int(pll.stack_bytes, 16, "two stack parameters take 16 bytes");

    // Frame layout: aligned, non-overlapping pieces, outgoing area at rsp.
    X64FrameSpec spec = {.slots = 4,
                         .call_stack = 16,
                         .saved_gp = X64_SAVE_RBX | X64_SAVE_R12,
                         .variadic = true};
    X64Frame f;
    x64_abi_frame_layout(&spec, &f);
    check_int(f.saved_count, 2, "two callee-saved registers recorded");
    check(f.frame_size % 16 == 0, "frame size is a multiple of 16");
    check(f.regsave_off != 0 && f.regsave_off % 16 == 0,
          "variadic register-save area is 16-byte aligned");
    int slot_last = x64_abi_slot_offset(&f, 3);
    check(slot_last == -(16 + 32), "slot 3 sits below the saved registers");
    check(f.regsave_off + X64_VARARGS_SAVE_BYTES <= slot_last,
          "register-save area does not overlap the slots");
    check(f.frame_size >= -f.regsave_off + 16,
          "frame leaves room for the outgoing stack arguments");
    spec.variadic = false;
    x64_abi_frame_layout(&spec, &f);
    check_int(f.regsave_off, 0, "no register-save area without variadic");
    spec = (X64FrameSpec){0};
    x64_abi_frame_layout(&spec, &f);
    check_int(f.frame_size, 0, "an empty frame subtracts nothing");
}

// ---- assembly generation -------------------------------------------------

typedef struct {
    bool sse;
    long i;
    double d;
} Val;

static void emit_imm64(Buf *out, const char *reg, uint64_t v) {
    if (v <= 0x7fffffffu)
        buf_printf(out, "    movq $%llu, %s\n", (unsigned long long)v, reg);
    else
        buf_printf(out, "    movabsq $0x%llx, %s\n", (unsigned long long)v, reg);
}

static void emit_double_bits(Buf *out, double d, const char *xmm) {
    uint64_t bits;
    memcpy(&bits, &d, 8);
    buf_printf(out, "    movabsq $0x%llx, %%r10\n", (unsigned long long)bits);
    buf_printf(out, "    movq %%r10, %s\n", xmm);
}

static void begin_fn(Buf *out, const char *name, const X64Frame *f) {
    buf_printf(out, "\n.globl %s\n.type %s, @function\n", name, name);
    x64_abi_emit_prologue(out, name, f);
}

static void end_fn(Buf *out, const char *name, const X64Frame *f) {
    x64_abi_emit_epilogue(out, f);
    buf_printf(out, ".size %s, .-%s\n", name, name);
}

// Spills one incoming eightbyte into a frame slot.
static void spill_eightbyte(Buf *out, const X64ParamLoc *p, int k, int off) {
    if (p->on_stack) {
        buf_printf(out, "    movq %d(%%rbp), %%rax\n", p->stack_off + 8 * k);
        buf_printf(out, "    movq %%rax, %d(%%rbp)\n", off);
    } else if (p->gp[k] != X64_REG_NONE) {
        buf_printf(out, "    movq %s, %d(%%rbp)\n", x64_gp_arg_regs[p->gp[k]], off);
    } else if (p->xmm[k] != X64_REG_NONE) {
        buf_printf(out, "    movsd %s, %d(%%rbp)\n", x64_xmm_arg_regs[p->xmm[k]], off);
    }
}

static void add_slot_weighted(Buf *out, const X64Frame *f, int slot, long weight) {
    int off = x64_abi_slot_offset(f, slot);
    if (weight == 1) {
        buf_printf(out, "    addq %d(%%rbp), %%rax\n", off);
    } else {
        buf_printf(out, "    movq %d(%%rbp), %%rcx\n", off);
        buf_printf(out, "    imulq $%ld, %%rcx, %%rcx\n", weight);
        buf_str(out, "    addq %rcx, %rax\n");
    }
}

// Sets up and calls `callee` from the current frame. All values are scalars.
static void emit_call_values(Buf *out, const char *callee, X64ArgType ret,
                             bool variadic, const Val *vals, int n) {
    X64ArgType *types = calloc((size_t)n, sizeof *types);
    X64ArgLoc *locs = calloc((size_t)n, sizeof *locs);
    for (int i = 0; i < n; i++)
        types[i] = vals[i].sse ? x64_arg_sse() : x64_arg_int(8);
    X64CallLayout cl;
    x64_abi_layout_call(ret, types, n, locs, &cl);
    for (int i = 0; i < n; i++) {
        int a = i;
        X64ArgLoc *l = &locs[a];
        uint64_t bits = 0;
        if (vals[i].sse) memcpy(&bits, &vals[i].d, 8);
        else bits = (uint64_t)vals[i].i;
        if (l->on_stack) {
            if (l->stack_off == 0) {
                // emit below once all are known; each stack scalar is 8 bytes
            }
            buf_printf(out, "    movabsq $0x%llx, %%r10\n",
                       (unsigned long long)bits);
            buf_printf(out, "    movq %%r10, %d(%%rsp)\n", l->stack_off);
        } else if (l->gp[0] != X64_REG_NONE) {
            char reg[16];
            snprintf(reg, sizeof reg, "%s", x64_gp_arg_regs[l->gp[0]]);
            emit_imm64(out, reg, bits);
        } else if (l->xmm[0] != X64_REG_NONE) {
            emit_double_bits(out, vals[i].d, x64_xmm_arg_regs[l->xmm[0]]);
        }
    }
    x64_abi_emit_call(out, callee, &cl, variadic);
    free(types);
    free(locs);
}

static void gen_sum_args(Buf *out) {
    X64ArgType ret = x64_arg_int(8);
    X64ArgType args[8];
    for (int i = 0; i < 8; i++) args[i] = x64_arg_int(8);
    X64ParamLoc pl[8];
    X64ParamLayout lay;
    x64_abi_layout_params(ret, args, 8, pl, &lay);
    X64FrameSpec spec = {.slots = 8};
    X64Frame f;
    x64_abi_frame_layout(&spec, &f);
    begin_fn(out, "abi_sum_args", &f);
    for (int i = 0; i < 8; i++) spill_eightbyte(out, &pl[i], 0, x64_abi_slot_offset(&f, i));
    buf_printf(out, "    movq %d(%%rbp), %%rax\n", x64_abi_slot_offset(&f, 0));
    for (int i = 1; i < 8; i++) add_slot_weighted(out, &f, i, 1);
    end_fn(out, "abi_sum_args", &f);
}

static void gen_mix(Buf *out) {
    X64ArgType ret = x64_arg_sse();
    X64ArgType args[5] = {x64_arg_int(8), x64_arg_sse(), x64_arg_int(8),
                          x64_arg_sse(), x64_arg_int(8)};
    X64ParamLoc pl[5];
    X64ParamLayout lay;
    x64_abi_layout_params(ret, args, 5, pl, &lay);
    X64FrameSpec spec = {.slots = 5};
    X64Frame f;
    x64_abi_frame_layout(&spec, &f);
    begin_fn(out, "abi_mix", &f);
    for (int i = 0; i < 5; i++) spill_eightbyte(out, &pl[i], 0, x64_abi_slot_offset(&f, i));
    buf_printf(out, "    movq %d(%%rbp), %%rax\n", x64_abi_slot_offset(&f, 0));
    buf_printf(out, "    addq %d(%%rbp), %%rax\n", x64_abi_slot_offset(&f, 2));
    buf_printf(out, "    addq %d(%%rbp), %%rax\n", x64_abi_slot_offset(&f, 4));
    buf_str(out, "    cvtsi2sdq %rax, %xmm0\n");
    for (int s = 1; s <= 3; s += 2) {
        buf_printf(out, "    movsd %d(%%rbp), %%xmm1\n", x64_abi_slot_offset(&f, s));
        buf_str(out, "    addsd %xmm1, %xmm0\n");
    }
    end_fn(out, "abi_mix", &f);
}

static void gen_struct(Buf *out) {
    X64ArgType ret = x64_arg_struct2(X64_CLASS_INTEGER, X64_CLASS_INTEGER, 16);
    X64ArgType pair = x64_arg_struct2(X64_CLASS_INTEGER, X64_CLASS_INTEGER, 16);
    X64ArgType args[3] = {pair, x64_arg_int(8), pair};
    X64ParamLoc pl[3];
    X64ParamLayout lay;
    x64_abi_layout_params(ret, args, 3, pl, &lay);
    X64FrameSpec spec = {.slots = 5};
    X64Frame f;
    x64_abi_frame_layout(&spec, &f);
    begin_fn(out, "abi_struct", &f);
    spill_eightbyte(out, &pl[0], 0, x64_abi_slot_offset(&f, 0));
    spill_eightbyte(out, &pl[0], 1, x64_abi_slot_offset(&f, 1));
    spill_eightbyte(out, &pl[1], 0, x64_abi_slot_offset(&f, 2));
    spill_eightbyte(out, &pl[2], 0, x64_abi_slot_offset(&f, 3));
    spill_eightbyte(out, &pl[2], 1, x64_abi_slot_offset(&f, 4));
    buf_printf(out, "    movq %d(%%rbp), %%rax\n", x64_abi_slot_offset(&f, 0));
    buf_printf(out, "    addq %d(%%rbp), %%rax\n", x64_abi_slot_offset(&f, 1));
    buf_printf(out, "    addq %d(%%rbp), %%rax\n", x64_abi_slot_offset(&f, 2));
    buf_printf(out, "    movq %d(%%rbp), %%rdx\n", x64_abi_slot_offset(&f, 3));
    buf_str(out, "    addq %rdx, %rdx\n");
    buf_printf(out, "    addq %d(%%rbp), %%rdx\n", x64_abi_slot_offset(&f, 4));
    end_fn(out, "abi_struct", &f);
}

static void gen_mixed16(Buf *out) {
    X64ArgType mixed = x64_arg_struct2(X64_CLASS_INTEGER, X64_CLASS_SSE, 16);
    X64ParamLoc pl[1];
    X64ParamLayout lay;
    x64_abi_layout_params(mixed, &mixed, 1, pl, &lay);
    X64FrameSpec spec = {.slots = 2};
    X64Frame f;
    x64_abi_frame_layout(&spec, &f);
    begin_fn(out, "abi_mixed16", &f);
    spill_eightbyte(out, &pl[0], 0, x64_abi_slot_offset(&f, 0));
    spill_eightbyte(out, &pl[0], 1, x64_abi_slot_offset(&f, 1));
    buf_printf(out, "    movq %d(%%rbp), %%rax\n", x64_abi_slot_offset(&f, 0));
    buf_str(out, "    addq %rax, %rax\n");
    buf_str(out, "    addq $1, %rax\n");
    buf_printf(out, "    movsd %d(%%rbp), %%xmm0\n", x64_abi_slot_offset(&f, 1));
    buf_str(out, "    movq $3, %rcx\n");
    buf_str(out, "    cvtsi2sdq %rcx, %xmm1\n");
    buf_str(out, "    mulsd %xmm1, %xmm0\n");
    end_fn(out, "abi_mixed16", &f);
}

static void gen_overflow(Buf *out) {
    X64ArgType pair = x64_arg_struct2(X64_CLASS_INTEGER, X64_CLASS_INTEGER, 16);
    X64ArgType args[6] = {x64_arg_int(8), pair, x64_arg_int(8), pair,
                          x64_arg_int(8), pair};
    X64ParamLoc pl[6];
    X64ParamLayout lay;
    x64_abi_layout_params(x64_arg_int(8), args, 6, pl, &lay);
    X64FrameSpec spec = {.slots = 10};
    X64Frame f;
    x64_abi_frame_layout(&spec, &f);
    begin_fn(out, "abi_overflow", &f);
    int slot = 0;
    for (int i = 0; i < 6; i++) {
        int n = (i == 1 || i == 3 || i == 5) ? 2 : 1;
        for (int k = 0; k < n; k++)
            spill_eightbyte(out, &pl[i], k, x64_abi_slot_offset(&f, slot++));
    }
    buf_printf(out, "    movq %d(%%rbp), %%rax\n", x64_abi_slot_offset(&f, 0));
    for (int s = 1; s < 10; s++) add_slot_weighted(out, &f, s, s + 1);
    end_fn(out, "abi_overflow", &f);
}

static void gen_call_sum8(Buf *out) {
    X64FrameSpec spec = {.slots = 4, .call_stack = 16, .saved_gp = X64_SAVE_RBX};
    X64Frame f;
    x64_abi_frame_layout(&spec, &f);
    begin_fn(out, "abi_call_sum8", &f);
    // Sentinels in the slots: the outgoing stack area sits below them.
    for (int s = 0; s < 4; s++)
        buf_printf(out, "    movq $%d, %d(%%rbp)\n", 11 * (s + 1),
                   x64_abi_slot_offset(&f, s));
    Val vals[8];
    for (int i = 0; i < 8; i++) vals[i] = (Val){.i = i + 1};
    emit_call_values(out, "c_sum8", x64_arg_int(8), false, vals, 8);
    for (int s = 0; s < 4; s++)
        buf_printf(out, "    addq %d(%%rbp), %%rax\n", x64_abi_slot_offset(&f, s));
    end_fn(out, "abi_call_sum8", &f);
}

static void gen_call_varargs_ints(Buf *out) {
    X64FrameSpec spec = {.call_stack = 24};
    X64Frame f;
    x64_abi_frame_layout(&spec, &f);
    begin_fn(out, "abi_call_varargs_ints", &f);
    Val vals[9];
    vals[0] = (Val){.i = 8};
    for (int i = 0; i < 8; i++) vals[i + 1] = (Val){.i = i + 1};
    emit_call_values(out, "c_varargs_ints", x64_arg_int(8), true, vals, 9);
    end_fn(out, "abi_call_varargs_ints", &f);
}

static void gen_call_varargs_mix(Buf *out) {
    X64FrameSpec spec = {0};
    X64Frame f;
    x64_abi_frame_layout(&spec, &f);
    begin_fn(out, "abi_call_varargs_mix", &f);
    Val vals[6] = {{.i = 5}, {.i = 10}, {.i = 20}, {.i = 30},
                   {.sse = true, .d = 1.5}, {.sse = true, .d = 2.5}};
    emit_call_values(out, "c_varargs_mix", x64_arg_sse(), true, vals, 6);
    end_fn(out, "abi_call_varargs_mix", &f);
}

static void gen_va_sum(Buf *out) {
    X64FrameSpec spec = {.slots = 4, .variadic = true};
    X64Frame f;
    x64_abi_frame_layout(&spec, &f);
    begin_fn(out, "abi_va_sum", &f);
    int n_off = x64_abi_slot_offset(&f, 0);
    int va = x64_abi_slot_offset(&f, 3);
    buf_printf(out, "    movq %%rdi, %d(%%rbp)\n", n_off);
    buf_printf(out, "    movl $8, %d(%%rbp)\n", va);
    buf_printf(out, "    movl $48, %d(%%rbp)\n", va + 4);
    buf_str(out, "    leaq 16(%rbp), %rax\n");
    buf_printf(out, "    movq %%rax, %d(%%rbp)\n", va + 8);
    buf_printf(out, "    leaq %d(%%rbp), %%rax\n", f.regsave_off);
    buf_printf(out, "    movq %%rax, %d(%%rbp)\n", va + 16);
    buf_printf(out, "    movq %d(%%rbp), %%rdi\n", n_off);
    buf_printf(out, "    leaq %d(%%rbp), %%rsi\n", va);
    buf_str(out, "    call c_va_sum_longs@PLT\n");
    end_fn(out, "abi_va_sum", &f);
}

static void gen_va_mixed(Buf *out) {
    X64FrameSpec spec = {.slots = 5, .variadic = true};
    X64Frame f;
    x64_abi_frame_layout(&spec, &f);
    begin_fn(out, "abi_va_mixed", &f);
    int n_off = x64_abi_slot_offset(&f, 0);
    int seed_off = x64_abi_slot_offset(&f, 1);
    int va = x64_abi_slot_offset(&f, 4);
    buf_printf(out, "    movq %%rdi, %d(%%rbp)\n", n_off);
    buf_printf(out, "    movsd %%xmm0, %d(%%rbp)\n", seed_off);
    buf_printf(out, "    movl $8, %d(%%rbp)\n", va);
    buf_printf(out, "    movl $64, %d(%%rbp)\n", va + 4);
    buf_str(out, "    leaq 16(%rbp), %rax\n");
    buf_printf(out, "    movq %%rax, %d(%%rbp)\n", va + 8);
    buf_printf(out, "    leaq %d(%%rbp), %%rax\n", f.regsave_off);
    buf_printf(out, "    movq %%rax, %d(%%rbp)\n", va + 16);
    buf_printf(out, "    movq %d(%%rbp), %%rdi\n", n_off);
    buf_printf(out, "    movsd %d(%%rbp), %%xmm0\n", seed_off);
    buf_printf(out, "    leaq %d(%%rbp), %%rsi\n", va);
    buf_str(out, "    call c_va_mixed2@PLT\n");
    end_fn(out, "abi_va_mixed", &f);
}

static void gen_alignment(Buf *out) {
    X64FrameSpec spec = {.slots = 2, .call_stack = 16};
    X64Frame f;
    x64_abi_frame_layout(&spec, &f);
    begin_fn(out, "abi_alignment_calls", &f);
    Val vals[8];
    for (int i = 0; i < 8; i++) vals[i] = (Val){.i = i + 1};
    emit_call_values(out, "c_aligned_sum8", x64_arg_int(8), false, vals, 8);
    end_fn(out, "abi_alignment_calls", &f);
}

static void gen_saved(Buf *out) {
    X64FrameSpec spec = {.saved_gp = X64_SAVE_ALL};
    X64Frame f;
    x64_abi_frame_layout(&spec, &f);
    begin_fn(out, "abi_saved_caller", &f);
    buf_str(out, "    movq $1, %rbx\n");
    buf_str(out, "    movq $2, %r12\n");
    buf_str(out, "    movq $3, %r13\n");
    buf_str(out, "    movq $4, %r14\n");
    buf_str(out, "    movq $5, %r15\n");
    buf_str(out, "    call c_noop@PLT\n");
    buf_str(out, "    movq %rbx, %rax\n");
    buf_str(out, "    addq %r12, %rax\n");
    buf_str(out, "    addq %r13, %rax\n");
    buf_str(out, "    addq %r14, %rax\n");
    buf_str(out, "    addq %r15, %rax\n");
    end_fn(out, "abi_saved_caller", &f);

    // A hand-written guard that checks the callee preserved rbx/r12-r15.
    buf_str(out, "\n.globl abi_saved_wrap\n.type abi_saved_wrap, @function\n"
                 "abi_saved_wrap:\n"
                 "    pushq %rbx\n"
                 "    pushq %r12\n"
                 "    pushq %r13\n"
                 "    pushq %r14\n"
                 "    pushq %r15\n"
                 "    movabsq $0x1111111111111111, %rbx\n"
                 "    movabsq $0x2222222222222222, %r12\n"
                 "    movabsq $0x3333333333333333, %r13\n"
                 "    movabsq $0x4444444444444444, %r14\n"
                 "    movabsq $0x5555555555555555, %r15\n"
                 "    call abi_saved_caller@PLT\n"
                 "    movabsq $0x1111111111111111, %r10\n"
                 "    cmpq %r10, %rbx\n"
                 "    jne .Lbad_regs\n"
                 "    movabsq $0x2222222222222222, %r10\n"
                 "    cmpq %r10, %r12\n"
                 "    jne .Lbad_regs\n"
                 "    movabsq $0x3333333333333333, %r10\n"
                 "    cmpq %r10, %r13\n"
                 "    jne .Lbad_regs\n"
                 "    movabsq $0x4444444444444444, %r10\n"
                 "    cmpq %r10, %r14\n"
                 "    jne .Lbad_regs\n"
                 "    movabsq $0x5555555555555555, %r10\n"
                 "    cmpq %r10, %r15\n"
                 "    je .Ldone_regs\n"
                 ".Lbad_regs:\n"
                 "    movq $-1, %rax\n"
                 ".Ldone_regs:\n"
                 "    popq %r15\n"
                 "    popq %r14\n"
                 "    popq %r13\n"
                 "    popq %r12\n"
                 "    popq %rbx\n"
                 "    ret\n"
                 ".size abi_saved_wrap, .-abi_saved_wrap\n");
}

static void gen_kitchen(Buf *out) {
    X64FrameSpec spec = {.slots = 4,
                         .call_stack = 16,
                         .saved_gp = X64_SAVE_RBX,
                         .variadic = true};
    X64Frame f;
    x64_abi_frame_layout(&spec, &f);
    begin_fn(out, "abi_frame_kitchen", &f);
    for (int s = 0; s < 4; s++)
        buf_printf(out, "    movq $%d, %d(%%rbp)\n", 11 * (s + 1),
                   x64_abi_slot_offset(&f, s));
    Val vals[8];
    for (int i = 0; i < 8; i++) vals[i] = (Val){.i = i + 1};
    emit_call_values(out, "c_sum8", x64_arg_int(8), false, vals, 8);
    for (int s = 0; s < 4; s++)
        buf_printf(out, "    addq %d(%%rbp), %%rax\n", x64_abi_slot_offset(&f, s));
    end_fn(out, "abi_frame_kitchen", &f);
}

int main(int argc, char **argv) {
    unit_tests();
    if (failures) {
        fprintf(stderr, "x64_abi_test: %d assertion(s) failed\n", failures);
        return 1;
    }
    if (argc < 2) {
        printf("ok    x64-abi layout assertions\n");
        return 0;
    }
    Buf out;
    buf_init(&out);
    buf_str(&out, ".text\n");
    gen_sum_args(&out);
    gen_mix(&out);
    gen_struct(&out);
    gen_mixed16(&out);
    gen_overflow(&out);
    gen_call_sum8(&out);
    gen_call_varargs_ints(&out);
    gen_call_varargs_mix(&out);
    gen_va_sum(&out);
    gen_va_mixed(&out);
    gen_alignment(&out);
    gen_saved(&out);
    gen_kitchen(&out);
    buf_str(&out, "\n.section .note.GNU-stack,\"\",@progbits\n");
    FILE *fp = fopen(argv[1], "wb");
    if (!fp) {
        perror(argv[1]);
        return 1;
    }
    fwrite(out.data, 1, out.len, fp);
    fclose(fp);
    free(out.data);
    printf("ok    x64-abi layout assertions and assembly generation\n");
    return 0;
}
