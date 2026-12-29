// Unit test for compiler/x64_rt.c: the runtime function list, System V
// argument marshalling, result handling and the safepoint predicate.
//
// Built and run by tests/tooling.sh (group x64-rt) with only x64_rt.c linked
// beside this file: the x64 helpers below are the frame-slot backend's
// contract, captured as text, so the test also pins the assembly this unit
// emits for every runtime entry point in the table.

#include "runtime/tandem.h"
#include "x64_rt.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "x64_rt_signatures.h"

// ---- minimal x64 backend contract, captured as text ----------------------

static char emit_buf[1 << 16];
static size_t emit_len;

static void emit_reset(void) {
    emit_buf[0] = '\0';
    emit_len = 0;
}

void x64_line(X64Ctx *ctx, const char *fmt, ...) {
    (void)ctx;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(emit_buf + emit_len, sizeof emit_buf - emit_len, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    emit_len += (size_t)n;
    if (emit_len + 1 < sizeof emit_buf) {
        emit_buf[emit_len++] = '\n';
        emit_buf[emit_len] = '\0';
    }
}

int64_t x64_slot(const X64Ctx *ctx, IrVal v) {
    if (v == IR_NOVAL || v >= ctx->nslots) return 0;
    return ctx->slot[v];
}

void x64_load_slot(X64Ctx *ctx, IrVal v, const char *reg) {
    x64_line(ctx, "\tmovq %lld(%%rbp), %s", (long long)x64_slot(ctx, v), reg);
}

void x64_store_slot(X64Ctx *ctx, IrVal v, const char *reg) {
    x64_line(ctx, "\tmovq %s, %lld(%%rbp)", reg, (long long)x64_slot(ctx, v));
}

int x64_new_label(X64Ctx *ctx) { return ctx->label_seq++; }

// ir.h accessors x64_rt.c references: only the variadic path needs value types,
// and the return-type name is used in diagnostics.
IrType ir_val_type(const IrFunc *f, IrVal v) {
    return f && v < f->nvalues ? f->values[v].type : IR_T_I64;
}

const char *ir_type_name(IrType t) {
    switch (t) {
        case IR_T_VOID: return "void";
        case IR_T_I1: return "i1";
        case IR_T_I8: return "i8";
        case IR_T_I16: return "i16";
        case IR_T_I32: return "i32";
        case IR_T_I64: return "i64";
        case IR_T_F64: return "f64";
        case IR_T_PTR: return "ptr";
        default: return "?";
    }
}

// ---- test helpers ---------------------------------------------------------

static int failures;
static int checks;

static void fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("FAIL  ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    failures++;
}

#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        checks++;                                                             \
        if (!(cond)) fail(__VA_ARGS__);                                       \
    } while (0)

static bool contains(const char *needle) {
    return strstr(emit_buf, needle) != NULL;
}

typedef struct {
    IrFunc fn;
    IrInst call;
    IrInst args_holder;
    IrSig sig;
    IrVal args[9];
    IrType param_types[9];
    X64Ctx ctx;
    int64_t slots[10];
} CallFixture;

static void fixture_init(CallFixture *fx, const X64RtSig *e) {
    memset(fx, 0, sizeof *fx);
    fx->slots[0] = -8;
    for (uint32_t k = 0; k < e->nparams; k++) {
        fx->args[k] = k;
        fx->param_types[k] = e->params[k];
        fx->slots[k] = -(int64_t)(k + 1) * 8;
    }
    fx->sig.ret = e->ret;
    fx->sig.params = fx->param_types;
    fx->sig.nparams = e->nparams;
    fx->sig.variadic = e->variadic;

    fx->call.op = IR_CALL;
    fx->call.type = e->ret;
    fx->call.id = e->ret == IR_T_VOID ? IR_NOVAL : 9;
    fx->call.u.call.callee = e->name;
    fx->call.u.call.callee_val = IR_NOVAL;
    fx->call.u.call.sig = &fx->sig;
    fx->call.u.call.args = fx->args;
    fx->call.u.call.nargs = e->nparams;
    fx->call.u.call.flags = 0;

    fx->ctx.fn = &fx->fn;
    fx->ctx.slot = fx->slots;
    fx->ctx.nslots = 10;
}

// Expected marshalling, computed independently of x64_rt.c: System V assigns
// each argument class its own register file, and anything past the budget goes
// to the stack in argument order.
static void expected_placement(const X64RtSig *e, int *class_out, int *reg_out,
                               int *stack_off_out, int *area_out) {
    int gp = 0, fp = 0, words = 0;
    for (uint32_t k = 0; k < e->nparams; k++) {
        bool sse = e->params[k] == IR_T_F64;
        class_out[k] = 0;
        reg_out[k] = -1;
        stack_off_out[k] = -1;
        if (sse) {
            if (fp < 8) {
                class_out[k] = 2;
                reg_out[k] = fp++;
            } else {
                class_out[k] = 1;
                stack_off_out[k] = words++ * 8;
            }
        } else {
            if (gp < 6) {
                class_out[k] = 0;
                reg_out[k] = gp++;
            } else {
                class_out[k] = 1;
                stack_off_out[k] = words++ * 8;
            }
        }
    }
    *area_out = ((words * 8) + 15) & ~15;
}

static const char *const gp_regs[6] = {"%rdi", "%rsi", "%rdx",
                                       "%rcx", "%r8",  "%r9"};
static const char *const fp_regs[8] = {"%xmm0", "%xmm1", "%xmm2", "%xmm3",
                                       "%xmm4", "%xmm5", "%xmm6", "%xmm7"};

static void check_entry_marshalling(const X64RtSig *e) {
    CallFixture fx;
    fixture_init(&fx, e);
    emit_reset();
    char err[160] = {0};
    bool ok = x64_rt_lower_call(&fx.ctx, &fx.call, err, sizeof err);
    CHECK(ok, "%s: lowering refused: %s", e->name, err);
    if (!ok) return;

    char line[128];
    snprintf(line, sizeof line, "\tcall %s", e->name);
    CHECK(contains(line), "%s: no call line", e->name);

    int cls[9], reg[9], soff[9], area;
    expected_placement(e, cls, reg, soff, &area);
    for (uint32_t k = 0; k < e->nparams; k++) {
        char want[128];
        if (cls[k] == 0) {
            snprintf(want, sizeof want, "\tmovq %lld(%%rbp), %s",
                     (long long)fx.slots[k], gp_regs[reg[k]]);
            CHECK(contains(want), "%s arg %u: missing '%s' in:\n%s", e->name,
                  (unsigned)k, want, emit_buf);
        } else if (cls[k] == 2) {
            snprintf(want, sizeof want, "\tmovq %%rax, %s", fp_regs[reg[k]]);
            CHECK(contains(want), "%s arg %u: missing '%s' in:\n%s", e->name,
                  (unsigned)k, want, emit_buf);
        } else {
            snprintf(want, sizeof want, "\tmovq %%rax, %d(%%rsp)", soff[k]);
            CHECK(contains(want), "%s arg %u: missing stack store '%s' in:\n%s",
                  e->name, (unsigned)k, want, emit_buf);
        }
    }
    if (area > 0) {
        char sub[64];
        snprintf(sub, sizeof sub, "\tsubq $%d, %%rsp", area);
        CHECK(contains(sub), "%s: missing '%s' in:\n%s", e->name, sub, emit_buf);
        char add[64];
        snprintf(add, sizeof add, "\taddq $%d, %%rsp", area);
        CHECK(contains(add), "%s: missing '%s' in:\n%s", e->name, add, emit_buf);
    } else {
        CHECK(!contains("\tsubq $"), "%s: unexpected stack adjustment", e->name);
    }

    // Result widening / f64 spilling.
    if (e->ret == IR_T_I1)
        CHECK(contains("\tmovzbq %al, %rax"), "%s: i1 result not zero-extended",
              e->name);
    if (e->ret == IR_T_I32)
        CHECK(contains("\tmovslq %eax, %rax"), "%s: i32 result not sign-extended",
              e->name);
    if (e->ret == IR_T_F64) {
        CHECK(contains("\tmovq %xmm0, %rax"), "%s: f64 result not read from xmm0",
              e->name);
        char spill[64];
        snprintf(spill, sizeof spill, "\tmovq %%rax, %lld(%%rbp)",
                 (long long)fx.slots[9]);
        CHECK(contains(spill), "%s: f64 result not stored to its slot (%s)",
              e->name, spill);
    }
}

static void test_table(void) {
    uint32_t n = x64_rt_count();
    CHECK(n >= 150, "runtime table has only %u entries", (unsigned)n);
    const X64RtSig *prev = NULL;
    for (uint32_t i = 0; i < n; i++) {
        const X64RtSig *e = x64_rt_at(i);
        CHECK(e != NULL, "entry %u is NULL", (unsigned)i);
        if (!e) continue;
        CHECK(strncmp(e->name, "tandem_", 7) == 0, "entry %u is not a tandem_ symbol: %s",
              (unsigned)i, e->name);
        CHECK(e->nparams <= 9, "%s has %u params", e->name, e->nparams);
        CHECK(x64_rt_find(e->name) == e, "%s is not found by binary search", e->name);
        CHECK(x64_rt_is_runtime(e->name), "%s is not reported as runtime", e->name);
        if (prev)
            CHECK(strcmp(prev->name, e->name) < 0,
                  "table not sorted: %s before %s", prev->name, e->name);
        prev = e;
    }
    CHECK(x64_rt_at(n) == NULL, "x64_rt_at past the end is not NULL");
    CHECK(x64_rt_find("tandem_not_a_real_symbol") == NULL, "unknown symbol found");
    CHECK(x64_rt_find(NULL) == NULL, "NULL name found");
    CHECK(!x64_rt_is_runtime("main"), "main reported as runtime");
}

static void test_every_entry(void) {
    for (uint32_t i = 0; i < x64_rt_count(); i++) {
        const X64RtSig *e = x64_rt_at(i);
        if (e) check_entry_marshalling(e);
    }
}

static void test_stack_spill(void) {
    // Nine integer arguments: six in registers, three on the 24-byte (32-byte
    // aligned) outgoing area, in argument order starting at 0(%rsp).
    // Exercise the classifier through a real table entry with 9 arguments.
    const X64RtSig *e = x64_rt_find("tandem_str_method");
    CHECK(e != NULL, "tandem_str_method missing");
    if (!e) return;
    CallFixture fx;
    fixture_init(&fx, e);
    emit_reset();
    char err[160] = {0};
    bool ok = x64_rt_lower_call(&fx.ctx, &fx.call, err, sizeof err);
    CHECK(ok, "tandem_str_method refused: %s", err);
    CHECK(contains("\tsubq $32, %rsp"), "9-arg call: stack area not 32-byte aligned");
    CHECK(contains("\tmovq %rax, 0(%rsp)"), "9-arg call: arg 7 not at 0(%rsp)");
    CHECK(contains("\tmovq %rax, 8(%rsp)"), "9-arg call: arg 8 not at 8(%rsp)");
    CHECK(contains("\tmovq %rax, 16(%rsp)"), "9-arg call: arg 9 not at 16(%rsp)");
    CHECK(contains("\taddq $32, %rsp"), "9-arg call: stack area not released");
}

static void test_validation(void) {
    const X64RtSig *truthy = x64_rt_find("tandem_truthy");
    CHECK(truthy != NULL, "tandem_truthy missing");
    if (!truthy) return;

    // Wrong argument count: refused, with the runtime's own arity in the error.
    CallFixture fx;
    fixture_init(&fx, truthy);
    fx.call.u.call.nargs = 2;
    fx.args[1] = 1;
    emit_reset();
    char err[160] = {0};
    bool ok = x64_rt_lower_call(&fx.ctx, &fx.call, err, sizeof err);
    CHECK(!ok, "wrong arity was accepted");
    CHECK(strstr(err, "tandem_truthy expects 1 argument") != NULL,
          "wrong arity error was '%s'", err);
    CHECK(emit_len == 0, "refused call still emitted text");

    // Wrong return class: a bool-returning runtime call declared f64.
    fixture_init(&fx, truthy);
    fx.sig.ret = IR_T_F64;
    fx.call.type = IR_T_F64;
    err[0] = '\0';
    ok = x64_rt_lower_call(&fx.ctx, &fx.call, err, sizeof err);
    CHECK(!ok, "wrong return class was accepted");
    CHECK(strstr(err, "returns i1 in the runtime") != NULL,
          "wrong return error was '%s'", err);

    // Wrong argument class: an i64 argument declared f64.
    const X64RtSig *str_equals = x64_rt_find("tandem_str_eq");
    CHECK(str_equals != NULL, "tandem_str_eq missing");
    if (str_equals) {
        fixture_init(&fx, str_equals);
        fx.sig.params[0] = IR_T_F64;
        err[0] = '\0';
        ok = x64_rt_lower_call(&fx.ctx, &fx.call, err, sizeof err);
        CHECK(!ok, "f64/integer class mismatch was accepted");
        CHECK(strstr(err, "argument 1") != NULL, "class error was '%s'", err);
    }

    // Unknown runtime symbol: not lowered, and named in the error.
    fixture_init(&fx, truthy);
    fx.call.u.call.callee = "tandem_not_a_real_function";
    err[0] = '\0';
    ok = x64_rt_lower_call(&fx.ctx, &fx.call, err, sizeof err);
    CHECK(!ok, "unknown runtime symbol was lowered");
    CHECK(strstr(err, "unknown runtime function 'tandem_not_a_real_function'") !=
              NULL,
          "unknown symbol error was '%s'", err);

    // Non-runtime callee: passed through silently to x64.c's generic lowering.
    fixture_init(&fx, truthy);
    fx.call.u.call.callee = "my_helper";
    err[0] = '\0';
    ok = x64_rt_lower_call(&fx.ctx, &fx.call, err, sizeof err);
    CHECK(!ok, "non-runtime callee was handled");
    CHECK(err[0] == '\0', "non-runtime callee set an error: '%s'", err);

    // Indirect call: not this unit's.
    fixture_init(&fx, truthy);
    fx.call.op = IR_CALLI;
    fx.call.u.call.callee = NULL;
    fx.call.u.call.callee_val = 0;
    err[0] = '\0';
    emit_reset();
    ok = x64_rt_lower_call(&fx.ctx, &fx.call, err, sizeof err);
    CHECK(!ok, "indirect call was handled by x64_rt");
    CHECK(emit_len == 0, "indirect call emitted text");
}

static void test_safepoints(void) {
    const X64RtSig *alloc = x64_rt_find("tandem_str_new");
    const X64RtSig *leaf = x64_rt_find("tandem_truthy");
    CHECK(alloc && alloc->safepoint, "tandem_str_new must be a safepoint");
    CHECK(leaf && !leaf->safepoint, "tandem_truthy must not be a safepoint");
    if (!alloc || !leaf) return;

    CallFixture fx;
    fixture_init(&fx, alloc);
    CHECK(x64_rt_call_is_safepoint(&fx.call), "allocator call not a safepoint");

    fixture_init(&fx, leaf);
    CHECK(!x64_rt_call_is_safepoint(&fx.call), "leaf call reported as safepoint");
    fx.call.u.call.flags = IR_CALL_SAFEPOINT;
    CHECK(x64_rt_call_is_safepoint(&fx.call), "IR_CALL_SAFEPOINT flag ignored");

    fixture_init(&fx, leaf);
    fx.call.u.call.callee = "my_helper";
    CHECK(x64_rt_call_is_safepoint(&fx.call),
          "unknown Tandem callee treated as non-safepoint");
    fx.call.op = IR_CALLI;
    CHECK(x64_rt_call_is_safepoint(&fx.call),
          "indirect call treated as non-safepoint");
    fx.call.op = IR_ADD;
    CHECK(!x64_rt_call_is_safepoint(&fx.call), "non-call reported as safepoint");
}

int main(void) {
    test_table();
    test_every_entry();
    test_stack_spill();
    test_validation();
    test_safepoints();
    if (failures) {
        printf("%d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("%d checks passed (%u runtime entries)\n", checks,
           (unsigned)x64_rt_count());
    return 0;
}
