// Unit and conformance test for compiler/x64_cabi.c: the C-ABI classification
// the own backend's x86-64 emitter uses (placed by x64_abi.c's call layout).
//
// Two layers:
//   1. the plan itself is asserted for the shapes the C-ABI suite exercises
//      (scalars across the register files, tdm_str/tdm_slice by value, mixed
//      aggregates, a large by-value aggregate, sret and the variadic SSE count);
//   2. the plan drives a generated assembly caller that calls C functions the
//      system compiler built, and a generated assembly callee that a C caller
//      calls. Both are executed, so a wrong register or stack slot produces a
//      wrong number rather than a compared string.
//
// Usage: x64_cabi_test <work-dir>   (the script creates the directory)

#define _POSIX_C_SOURCE 200809L

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "x64_cabi.h"

static int failures = 0;

static void check(bool ok, const char *what) {
    if (!ok) {
        fprintf(stderr, "FAIL  %s\n", what);
        failures++;
    }
}

static X64CabiType scalar_ty(IrType t) {
    X64CabiType x;
    memset(&x, 0, sizeof x);
    x.type = t;
    switch (t) {
        case IR_T_I8: x.size = 1; break;
        case IR_T_I16: x.size = 2; break;
        case IR_T_I32: x.size = 4; break;
        case IR_T_I64: case IR_T_F64: case IR_T_PTR: x.size = 8; break;
        default: break;
    }
    return x;
}

static X64CabiType agg_ty(uint32_t size, uint32_t nfields, const uint32_t *offsets,
                          const IrType *types) {
    X64CabiType x;
    memset(&x, 0, sizeof x);
    x.size = size;
    x.nfields = nfields;
    for (uint32_t i = 0; i < nfields; i++) {
        x.fields[i].offset = offsets[i];
        x.fields[i].type = types[i];
    }
    return x;
}

static X64CabiType ty_str(void) {
    const uint32_t off[] = {0, 8};
    const IrType tys[] = {IR_T_PTR, IR_T_I64};
    return agg_ty(16, 2, off, tys);
}

static X64CabiType ty_mixin(void) {
    const uint32_t off[] = {0, 8};
    const IrType tys[] = {IR_T_F64, IR_T_I64};
    return agg_ty(16, 2, off, tys);
}

static X64CabiType ty_mixout(void) {
    const uint32_t off[] = {0, 8};
    const IrType tys[] = {IR_T_I64, IR_T_F64};
    return agg_ty(16, 2, off, tys);
}

static X64CabiType ty_big(void) {
    const uint32_t off[] = {0, 8, 16};
    const IrType tys[] = {IR_T_I64, IR_T_I64, IR_T_I64};
    return agg_ty(24, 3, off, tys);
}

static uint32_t type_words(const X64CabiType *t) {
    if (t->nfields == 0) return 1;
    return (t->size + 7) / 8;
}

// ---- emitted call descriptions -------------------------------------------

typedef struct {
    X64CabiType type;
    uint64_t word[4];   // eightbyte payloads
    const char *sym[4]; // when set, the eightbyte is the address of this C symbol
} ArgSpec;

static ArgSpec arg_scalar(IrType t, uint64_t bits) {
    ArgSpec a;
    memset(&a, 0, sizeof a);
    a.type = scalar_ty(t);
    a.word[0] = bits;
    return a;
}

static ArgSpec arg_sse(double d) {
    ArgSpec a;
    memset(&a, 0, sizeof a);
    a.type = scalar_ty(IR_T_F64);
    uint64_t bits;
    memcpy(&bits, &d, 8);
    a.word[0] = bits;
    return a;
}

static ArgSpec arg_agg(X64CabiType t, uint64_t w0, uint64_t w1, const char *s0, const char *s1) {
    ArgSpec a;
    memset(&a, 0, sizeof a);
    a.type = t;
    a.word[0] = w0;
    a.word[1] = w1;
    a.sym[0] = s0;
    a.sym[1] = s1;
    return a;
}

static const char *const gpr64[6] = {"rdi", "rsi", "rdx", "rcx", "r8", "r9"};
static const char *const xmmreg[8] = {"xmm0", "xmm1", "xmm2", "xmm3",
                                      "xmm4", "xmm5", "xmm6", "xmm7"};

static void emit_word_to_reg(FILE *f, const char *reg, uint64_t word, const char *sym) {
    if (sym)
        fprintf(f, "    leaq %s(%%rip), %%rax\n    movq %%rax, %%%s\n", sym, reg);
    else
        fprintf(f, "    movabsq $0x%llx, %%%s\n", (unsigned long long)word, reg);
}

static void emit_word_to_stack(FILE *f, int off, uint64_t word, const char *sym) {
    if (sym)
        fprintf(f, "    leaq %s(%%rip), %%rax\n    movq %%rax, %d(%%rsp)\n", sym, off);
    else
        fprintf(f, "    movabsq $0x%llx, %%rax\n    movq %%rax, %d(%%rsp)\n",
                 (unsigned long long)word, off);
}

static void emit_sse_bits(FILE *f, int reg, uint64_t bits) {
    fprintf(f, "    movabsq $0x%llx, %%rax\n    movq %%rax, %%%s\n",
            (unsigned long long)bits, xmmreg[reg]);
}

// Emits a function that arranges `args` as the plan says and calls `callee`.
// The result is left where the C ABI returns it, so the probe passes the
// callee's answer straight back to its C caller.
static void emit_probe(FILE *f, const char *name, const char *callee, const X64CabiType *ret,
                       const ArgSpec *args, uint32_t nargs, bool variadic) {
    X64CabiPlan plan;
    X64CabiType types[X64_CABI_MAX_ARGS];
    for (uint32_t i = 0; i < nargs; i++) types[i] = args[i].type;
    if (!x64_cabi_plan_call(ret, nargs ? types : NULL, nargs, &plan)) {
        check(false, "emit_probe: the planner refused a valid call");
        return;
    }
    // The outgoing frame keeps rsp 16-byte aligned at the call.
    uint32_t frame = (uint32_t)((plan.call.stack_bytes + 15) / 16 * 16);
    fprintf(f, "\n.globl %s\n.p2align 4\n%s:\n", name, name);
    fprintf(f, "    pushq %%rbp\n    movq %%rsp, %%rbp\n");
    if (frame) fprintf(f, "    subq $%u, %%rsp\n", frame);

    for (uint32_t i = 0; i < nargs; i++) {
        const X64ArgLoc *a = &plan.args[i];
        if (a->on_stack) {
            for (uint32_t e = 0; e < type_words(&args[i].type); e++)
                emit_word_to_stack(f, a->stack_off + (int)e * 8, args[i].word[e], args[i].sym[e]);
            continue;
        }
        for (uint32_t e = 0; e < type_words(&args[i].type); e++) {
            if (a->gp[e] != X64_REG_NONE)
                emit_word_to_reg(f, gpr64[a->gp[e]], args[i].word[e], args[i].sym[e]);
            else if (a->xmm[e] != X64_REG_NONE)
                emit_sse_bits(f, a->xmm[e], args[i].word[e]);
        }
    }
    if (variadic) fprintf(f, "    movb $%u, %%al\n", (unsigned)plan.call.xmm_used);
    fprintf(f, "    call %s\n    leave\n    ret\n", callee);
}

// Emits a callee-side function that stores each argument into the seen[] slot
// the plan says a C caller uses. The C caller then checks that the system
// compiler put the values where the plan expects them.
static void emit_seen_callee(FILE *f, const char *name, const ArgSpec *args, uint32_t nargs) {
    X64CabiType types[X64_CABI_MAX_ARGS];
    for (uint32_t i = 0; i < nargs; i++) types[i] = args[i].type;
    X64CabiPlan plan;
    if (!x64_cabi_plan_call(NULL, types, nargs, &plan)) {
        check(false, "emit_seen_callee: the planner refused a valid signature");
        return;
    }
    fprintf(f, "\n.globl %s\n.p2align 4\n%s:\n", name, name);
    uint32_t slot = 0;
    for (uint32_t i = 0; i < nargs; i++) {
        const X64ArgLoc *a = &plan.args[i];
        for (uint32_t e = 0; e < type_words(&args[i].type); e++) {
            if (a->gp[e] != X64_REG_NONE)
                fprintf(f, "    movq %%%s, seen+%u(%%rip)\n", gpr64[a->gp[e]], slot * 8);
            else if (a->xmm[e] != X64_REG_NONE)
                fprintf(f, "    movq %%%s, %%rax\n    movq %%rax, seen+%u(%%rip)\n",
                        xmmreg[a->xmm[e]], slot * 8);
            slot++;
        }
    }
    fprintf(f, "    ret\n");
}

// ---- the plans asserted directly -----------------------------------------

static void assert_plans(void) {
    X64CabiType i64 = scalar_ty(IR_T_I64);
    X64CabiType f64 = scalar_ty(IR_T_F64);
    X64CabiType i32 = scalar_ty(IR_T_I32);
    X64CabiType ptr = scalar_ty(IR_T_PTR);
    X64CabiPlan p;

    // Six integer registers, then the stack.
    {
        X64CabiType args[] = {i64, i32, ptr, i64, i64, i64, i64};
        check(x64_cabi_plan_call(&i64, args, 7, &p), "int mix plans");
        check(p.args[0].gp[0] == 0 && p.args[1].gp[0] == 1 && p.args[2].gp[0] == 2,
              "int mix: rdi, rsi, rdx");
        check(p.args[3].gp[0] == 3 && p.args[4].gp[0] == 4 && p.args[5].gp[0] == 5,
              "int mix: rcx, r8, r9");
        check(p.args[6].on_stack && p.args[6].stack_off == 0, "int mix: 7th arg on the stack");
        check(p.call.stack_bytes == 8, "int mix: one stack slot");
        check(p.ret.n == 1 && p.ret.cls[0] == X64_CLASS_INTEGER, "int mix: return in rax");
    }

    // Eight SSE registers, then the stack; the return is in xmm0.
    {
        X64CabiType args[9];
        for (int i = 0; i < 9; i++) args[i] = f64;
        check(x64_cabi_plan_call(&f64, args, 9, &p), "double mix plans");
        for (int i = 0; i < 8; i++) check(p.args[i].xmm[0] == i, "double mix: xmm0..xmm7");
        check(p.args[8].on_stack && p.args[8].stack_off == 0, "double mix: 9th double on stack");
        check(p.ret.n == 1 && p.ret.cls[0] == X64_CLASS_SSE, "double mix: return in xmm0");
        check(p.call.xmm_used == 8, "double mix: eight vector registers used");
    }

    // tdm_str by value: two INTEGER eightbytes in rdi:rsi, returned in rax:rdx.
    {
        X64CabiType str = ty_str();
        X64CabiType args[] = {str, str, str};
        check(x64_cabi_plan_call(&str, args, 3, &p), "join plans");
        check(p.args[0].gp[0] == 0 && p.args[0].gp[1] == 1, "tdm_str a: rdi, rsi");
        check(p.args[1].gp[0] == 2 && p.args[1].gp[1] == 3, "tdm_str b: rdx, rcx");
        check(p.args[2].gp[0] == 4 && p.args[2].gp[1] == 5, "tdm_str c: r8, r9");
        check(p.ret.n == 2 && p.ret.cls[0] == X64_CLASS_INTEGER &&
                  p.ret.cls[1] == X64_CLASS_INTEGER,
              "tdm_str return: rax, rdx");
        check(p.call.stack_bytes == 0, "join: nothing on the stack");
    }

    // A slice and mixed scalar files: tdm_slice, double, tdm_slice, i32.
    {
        X64CabiType str = ty_str();
        X64CabiType args[] = {str, f64, str, i32};
        check(x64_cabi_plan_call(&i32, args, 4, &p), "mixed plans");
        check(p.args[0].gp[0] == 0 && p.args[0].gp[1] == 1, "mixed: tdm_str in rdi:rsi");
        check(p.args[1].xmm[0] == 0, "mixed: double in xmm0");
        check(p.args[2].gp[0] == 2 && p.args[2].gp[1] == 3, "mixed: tdm_slice in rdx:rcx");
        check(p.args[3].gp[0] == 4, "mixed: i32 in r8");
        check(p.ret.n == 1 && p.ret.cls[0] == X64_CLASS_INTEGER, "mixed: return in rax");
    }

    // Mixed aggregate: {double, i64} is SSE + INTEGER; {i64, double} returns
    // in rax and xmm0.
    {
        X64CabiType mixin = ty_mixin();
        X64CabiType mixout = ty_mixout();
        check(x64_cabi_plan_call(&mixout, &mixin, 1, &p), "mixin plans");
        check(p.args[0].xmm[0] == 0, "mixin e0: xmm0");
        check(p.args[0].gp[1] == 0, "mixin e1: rdi");
        check(p.ret.n == 2 && p.ret.cls[0] == X64_CLASS_INTEGER && p.ret.cls[1] == X64_CLASS_SSE,
              "mixout return: rax and xmm0");
    }

    // More than 16 bytes: passed on the stack, returned through a hidden
    // pointer in rdi (which consumes the first integer register).
    {
        X64CabiType big = ty_big();
        check(x64_cabi_plan_call(&big, &big, 1, &p), "big plans");
        check(p.ret.memory, "big return: sret");
        check(p.args[0].on_stack && p.args[0].stack_off == 0 && p.args[0].stack_size == 24,
              "big argument on the stack");
        check(p.call.stack_bytes == 24, "big outgoing frame holds the struct");
        check(p.call.gp_used == 1, "big: sret consumes rdi");
    }

    // A struct whose eightbytes do not all fit falls wholly to the stack and
    // consumes no register.
    {
        X64CabiType str = ty_str();
        X64CabiType args[] = {i64, i64, i64, i64, i64, str};
        check(x64_cabi_plan_call(NULL, args, 6, &p), "spill plan");
        check(p.args[4].gp[0] == 4, "spill: 5th integer in r8");
        check(p.args[5].on_stack && p.args[5].stack_off == 0, "spill: tdm_str wholly on stack");
        check(p.call.gp_used == 5, "spill: a spilled argument consumes no register");
    }

    // Variadic: the layout reports the XMM count the caller puts in %al.
    {
        X64CabiType args[] = {i64, f64, f64, f64};
        check(x64_cabi_plan_call(&f64, args, 4, &p), "variadic plans");
        check(p.call.xmm_used == 3, "variadic: three SSE registers used");
        check(p.args[0].gp[0] == 0, "variadic: fixed integer in rdi");
        check(p.args[1].xmm[0] == 0 && p.args[3].xmm[0] == 2, "variadic: doubles in xmm0..xmm2");
    }

    // Refusals: void argument, a field past the struct, too many arguments.
    {
        X64CabiType v = scalar_ty(IR_T_VOID);
        check(!x64_cabi_plan_call(NULL, &v, 1, &p), "void argument refused");
        X64CabiType bad = ty_str();
        bad.fields[1].offset = 12;
        check(!x64_cabi_plan_call(NULL, &bad, 1, &p), "field past the aggregate refused");
        X64CabiType many[X64_CABI_MAX_ARGS + 1];
        for (int i = 0; i <= X64_CABI_MAX_ARGS; i++) many[i] = i64;
        check(!x64_cabi_plan_call(NULL, many, X64_CABI_MAX_ARGS + 1, &p),
              "too many arguments refused");
    }
}

// ---- the generated program -----------------------------------------------

static void write_generated(FILE *as, FILE *cs) {
    X64CabiType i64 = scalar_ty(IR_T_I64);
    X64CabiType f64 = scalar_ty(IR_T_F64);
    X64CabiType str = ty_str();
    X64CabiType mixin = ty_mixin();
    X64CabiType mixout = ty_mixout();
    X64CabiType big = ty_big();

    fprintf(as,
            ".text\n"
            ".globl seen\n"
            ".data\n.p2align 3\nseen:\n    .zero 64\n"
            ".text\n");

    // 1. int mix: seven arguments across both register files and the stack.
    {
        ArgSpec a[7];
        a[0] = arg_scalar(IR_T_I64, 1);
        a[1] = arg_scalar(IR_T_I32, 2);
        a[2] = arg_scalar(IR_T_PTR, 3);
        a[3] = arg_scalar(IR_T_I64, 4);
        a[4] = arg_scalar(IR_T_I64, 5);
        a[5] = arg_scalar(IR_T_I64, 6);
        a[6] = arg_scalar(IR_T_I64, 7);
        emit_probe(as, "probe_int", "c_int_mix", &i64, a, 7, false);
    }
    // 2. nine doubles: eight in XMM, one on the stack.
    {
        ArgSpec a[9];
        for (int i = 0; i < 9; i++) a[i] = arg_sse((double)(i + 1));
        emit_probe(as, "probe_double", "c_doubles", &f64, a, 9, false);
    }
    // 3. variadic doubles after a fixed integer: %al is the SSE count.
    {
        ArgSpec a[4];
        a[0] = arg_scalar(IR_T_I64, 3);
        a[1] = arg_sse(1.5);
        a[2] = arg_sse(2.5);
        a[3] = arg_sse(3.5);
        emit_probe(as, "probe_va", "c_va", &f64, a, 4, true);
    }
    // 4. three tdm_str by value and a tdm_str returned by value.
    {
        ArgSpec a[3];
        a[0] = arg_agg(str, 0, 2, "s_ab", NULL);
        a[1] = arg_agg(str, 0, 2, "s_cd", NULL);
        a[2] = arg_agg(str, 0, 2, "s_ef", NULL);
        emit_probe(as, "probe_join", "c_join", &str, a, 3, false);
    }
    // 5. tdm_str, double, tdm_slice and i32 in one call.
    {
        ArgSpec a[4];
        a[0] = arg_agg(str, 0, 2, "s_hi", NULL);
        a[1] = arg_sse(1.5);
        a[2] = arg_agg(str, 0, 2, "g_ints", NULL);
        a[3] = arg_scalar(IR_T_I32, 7);
        emit_probe(as, "probe_mixed", "c_mixed", &f64, a, 4, false);
    }
    // 6. mixed aggregate both ways.
    {
        uint64_t bits;
        double d = 2.5;
        memcpy(&bits, &d, 8);
        ArgSpec a = arg_agg(mixin, bits, 21, NULL, NULL);
        emit_probe(as, "probe_mixin", "c_mixin", &mixout, &a, 1, false);
    }
    // 7. a 24-byte struct by value and returned through the hidden pointer.
    {
        X64CabiPlan plan;
        check(x64_cabi_plan_call(&big, &big, 1, &plan), "big probe plans");
        check(plan.args[0].on_stack && plan.args[0].stack_off >= 0, "big probe stack slot");
        uint32_t frame = (uint32_t)((plan.call.stack_bytes + 15) / 16 * 16);
        fprintf(as,
                "\n.globl probe_big\n.p2align 4\nprobe_big:\n"
                "    pushq %%rbp\n    movq %%rsp, %%rbp\n"
                "    subq $%u, %%rsp\n",
                frame);
        fprintf(as,
                "    movq $10, %d(%%rsp)\n    movq $20, %d(%%rsp)\n    movq $30, %d(%%rsp)\n"
                "    call c_big\n    leave\n    ret\n",
                plan.args[0].stack_off, plan.args[0].stack_off + 8,
                plan.args[0].stack_off + 16);
    }
    // 8. callee side: a C caller calls these, the assembly reads the registers
    //    the plan assigned.
    {
        ArgSpec a[6];
        a[0] = arg_scalar(IR_T_I64, 0);
        a[1] = arg_scalar(IR_T_I64, 0);
        a[2] = arg_scalar(IR_T_I64, 0);
        a[3] = arg_scalar(IR_T_I64, 0);
        a[4] = arg_sse(0.0);
        a[5] = arg_scalar(IR_T_I64, 0);
        emit_seen_callee(as, "cabi_callee_args", a, 6);
    }
    {
        ArgSpec a[2];
        a[0] = arg_agg(str, 0, 0, NULL, NULL);
        a[1] = arg_scalar(IR_T_I64, 0);
        emit_seen_callee(as, "cabi_callee_str", a, 2);
    }

    fprintf(cs,
            "#include <math.h>\n#include <stdint.h>\n#include <stdio.h>\n"
            "#include <string.h>\n\n"
            "typedef struct { const char *ptr; size_t len; } tdm_str;\n"
            "typedef struct { const void *ptr; size_t len; } tdm_slice;\n"
            "typedef struct { double d; int64_t i; } mix_in;\n"
            "typedef struct { int64_t i; double d; } mix_out;\n"
            "typedef struct { int64_t a, b, c; } big;\n\n"
            "const char s_ab[] = \"ab\", s_cd[] = \"cd\", s_ef[] = \"ef\", s_hi[] = \"hi\";\n"
            "const int32_t g_ints[2] = {10, 20};\n"
            "extern uint64_t seen[8];\n\n"
            "static int bad = 0;\n"
            "static void want(int ok, const char *what) { if (!ok) { printf(\"WRONG %%s\\n\", what); bad = 1; } }\n\n"
            "int64_t c_int_mix(int64_t a, int32_t b, void *c, int64_t d, int64_t e, int64_t f, int64_t g) {\n"
            "    return a * 1000000 + (int64_t)b * 100000 + (int64_t)(intptr_t)c * 10000\n"
            "         + d * 1000 + e * 100 + f * 10 + g;\n"
            "}\n"
            "double c_doubles(double a, double b, double c, double d, double e, double f,\n"
            "                 double g, double h, double i) {\n"
            "    return a * 1 + b * 2 + c * 3 + d * 4 + e * 5 + f * 6 + g * 7 + h * 8 + i * 9;\n"
            "}\n"
            "#include <stdarg.h>\n"
            "double c_va(int64_t n, ...) {\n"
            "    va_list ap; va_start(ap, n);\n"
            "    double t = 0; for (int64_t k = 0; k < n; k++) t += va_arg(ap, double);\n"
            "    va_end(ap); return t;\n"
            "}\n"
            "tdm_str c_join(tdm_str a, tdm_str b, tdm_str c) {\n"
            "    static char out[16];\n"
            "    size_t n = 0;\n"
            "    for (size_t k = 0; k < a.len; k++) out[n++] = a.ptr[k];\n"
            "    for (size_t k = 0; k < b.len; k++) out[n++] = b.ptr[k];\n"
            "    for (size_t k = 0; k < c.len; k++) out[n++] = c.ptr[k];\n"
            "    out[n] = 0;\n"
            "    tdm_str r = { out, n };\n"
            "    return r;\n"
            "}\n"
            "double c_mixed(tdm_str a, double x, tdm_slice s, int32_t k) {\n"
            "    if (a.len != 2 || memcmp(a.ptr, \"hi\", 2) != 0) return -1.0;\n"
            "    if (s.len != 2) return -2.0;\n"
            "    const int32_t *p = (const int32_t *)s.ptr;\n"
            "    if (p[0] != 10 || p[1] != 20) return -3.0;\n"
            "    if (k != 7) return -4.0;\n"
            "    return x * 100.0 + p[0] + p[1] + k;\n"
            "}\n"
            "mix_out c_mixin(mix_in m) { mix_out o = { m.i * 2, m.d + 1.0 }; return o; }\n"
            "big c_big(big in) { big o = { in.a + 1, in.b + 2, in.c + 3 }; return o; }\n\n"
            "extern int64_t probe_int(void);\n"
            "extern double probe_double(void);\n"
            "extern double probe_va(void);\n"
            "extern tdm_str probe_join(void);\n"
            "extern double probe_mixed(void);\n"
            "extern mix_out probe_mixin(void);\n"
            "extern big probe_big(void);\n"
            "extern void cabi_callee_args(int64_t a, int64_t b, int64_t c, int64_t d, double e, int64_t f);\n"
            "extern void cabi_callee_str(tdm_str a, int64_t b);\n\n"
            "int main(void) {\n"
            "    want(probe_int() == 1234567, \"int mix\");\n"
            "    want(fabs(probe_double() - 285.0) < 1e-9, \"nine doubles\");\n"
            "    want(fabs(probe_va() - 7.5) < 1e-9, \"variadic doubles\");\n"
            "    tdm_str j = probe_join();\n"
            "    want(j.len == 6 && memcmp(j.ptr, \"abcdef\", 6) == 0, \"three tdm_str\");\n"
            "    want(fabs(probe_mixed() - 187.0) < 1e-9, \"tdm_str + double + slice + i32\");\n"
            "    mix_out mo = probe_mixin();\n"
            "    want(mo.i == 42 && fabs(mo.d - 3.5) < 1e-9, \"mixed aggregate both ways\");\n"
            "    big b = probe_big();\n"
            "    want(b.a == 11 && b.b == 22 && b.c == 33, \"24-byte struct by value and sret\");\n"
            "    memset(seen, 0, sizeof seen);\n"
            "    cabi_callee_args(11, 22, 33, 44, 5.5, 66);\n"
            "    double bits = 5.5; uint64_t wantbits; memcpy(&wantbits, &bits, 8);\n"
            "    want(seen[0] == 11 && seen[1] == 22 && seen[2] == 33 && seen[3] == 44 &&\n"
            "         seen[4] == wantbits && seen[5] == 66, \"callee reads C's registers\");\n"
            "    memset(seen, 0, sizeof seen);\n"
            "    tdm_str in = { s_ab, 2 };\n"
            "    cabi_callee_str(in, 9);\n"
            "    want(seen[0] == (uint64_t)(uintptr_t)s_ab && seen[1] == 2 && seen[2] == 9,\n"
            "         \"callee reads a struct by value from C\");\n"
            "    if (bad) { printf(\"FAILED\\n\"); return 1; }\n"
            "    printf(\"ok\\n\");\n"
            "    return 0;\n"
            "}\n");
}

static void run_generated(const char *workdir) {
    char spath[1024], cpath[1024], cmd[4096];
    snprintf(spath, sizeof spath, "%s/x64_cabi_gen.s", workdir);
    snprintf(cpath, sizeof cpath, "%s/x64_cabi_gen.c", workdir);
    FILE *as = fopen(spath, "w");
    FILE *cs = fopen(cpath, "w");
    if (!as || !cs) {
        fprintf(stderr, "FAIL  cannot write the generated sources under %s\n", workdir);
        failures++;
        if (as) fclose(as);
        if (cs) fclose(cs);
        return;
    }
    write_generated(as, cs);
    fclose(as);
    fclose(cs);
    const char *cc = getenv("CC");
    if (!cc || !*cc) cc = "cc";
    snprintf(cmd, sizeof cmd, "%s -std=c11 -O2 %s %s -o %s/x64_cabi_gen 2>&1", cc, spath, cpath,
             workdir);
    FILE *p = popen(cmd, "r");
    if (!p) {
        check(false, "cannot start the C compiler");
        return;
    }
    char line[512];
    while (fgets(line, sizeof line, p)) fputs(line, stderr);
    if (pclose(p) != 0) {
        check(false, "the generated conformance program did not compile");
        return;
    }
    snprintf(cmd, sizeof cmd, "%s/x64_cabi_gen", workdir);
    p = popen(cmd, "r");
    if (!p) {
        check(false, "cannot run the conformance program");
        return;
    }
    char out[64] = {0};
    if (fgets(out, sizeof out, p)) (void)out;
    int rc = pclose(p);
    if (rc != 0 || strncmp(out, "ok", 2) != 0) {
        fprintf(stderr, "FAIL  the executed conformance program answered: %s",
                out[0] ? out : "(nothing)\n");
        failures++;
    }
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: x64_cabi_test <work-dir>\n");
        return 2;
    }
    assert_plans();
    run_generated(argv[1]);
    if (failures) {
        fprintf(stderr, "x64_cabi_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("x64_cabi_test: all checks passed\n");
    return 0;
}
