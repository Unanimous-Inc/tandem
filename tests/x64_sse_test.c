// Standalone test for compiler/x64_sse.c: builds IR f64 instructions, emits
// their GAS assembly with the frame-slot helpers the core backend supplies,
// assembles it with cc into a shared object, loads it with dlopen and executes
// every operation, comparing each result bit-for-bit with C's own IEEE-754
// answer (and the NaN predicate table for fcmp).
//
//   cc -std=c11 -O2 -I compiler -o /tmp/x64_sse_test tests/x64_sse_test.c \
//      compiler/x64_sse.c -ldl
//   /tmp/x64_sse_test
//
// Exit 0 when every check passes.

#include "x64_sse.h"

#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// ---- the helpers x64.c supplies in the real backend ----------------------

void buf_init(Buf *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_add(Buf *b, const char *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->len + n + 1) cap *= 2;
        b->data = realloc(b->data, cap);
        b->cap = cap;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

void buf_str(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }
void buf_char(Buf *b, char c) { buf_add(b, &c, 1); }

void buf_printf(Buf *b, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    buf_add(b, tmp, (size_t)n < sizeof tmp ? (size_t)n : sizeof tmp - 1);
}

void x64_line(X64Ctx *ctx, const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    buf_str(ctx->out, line);
    buf_char(ctx->out, '\n');
}

int64_t x64_slot(const X64Ctx *ctx, IrVal v) { return ctx->slot[v]; }

void x64_load_slot(X64Ctx *ctx, IrVal v, const char *reg) {
    x64_line(ctx, "\tmovq %lld(%%rbp), %s", (long long)x64_slot(ctx, v), reg);
}

void x64_store_slot(X64Ctx *ctx, IrVal v, const char *reg) {
    x64_line(ctx, "\tmovq %s, %lld(%%rbp)", reg, (long long)x64_slot(ctx, v));
}

int x64_new_label(X64Ctx *ctx) { return ctx->label_seq++; }

IrType ir_val_type(const IrFunc *f, IrVal v) { return f->values[v].type; }

// ---- a tiny fixture around the emitter -----------------------------------

static Buf asm_out;
static int next_label;

typedef struct Fx {
    IrFunc fn;
    IrValInfo vi[8];
    int64_t slots[8];
    X64Ctx ctx;
    Buf body;
} Fx;

static void fx_begin(Fx *fx, int nvals, const IrType *types) {
    memset(fx, 0, sizeof *fx);
    fx->fn.values = fx->vi;
    fx->fn.nvalues = (uint32_t)nvals;
    for (int i = 0; i < nvals; i++) {
        fx->vi[i].type = types[i];
        fx->slots[i] = -8 * (i + 1);
    }
    buf_init(&fx->body);
    fx->ctx.out = &fx->body;
    fx->ctx.fn = &fx->fn;
    fx->ctx.slot = fx->slots;
    fx->ctx.nslots = (uint32_t)nvals;
    fx->ctx.label_seq = next_label;
}

static void fx_seal_labels(Fx *fx) { next_label = fx->ctx.label_seq; }

static IrInst inst_zero(IrOp op, IrType type, IrVal id) {
    IrInst i;
    memset(&i, 0, sizeof i);
    i.op = op;
    i.type = type;
    i.id = id;
    i.u.bin.a = 0;
    i.u.bin.b = 0;
    i.u.bin.a = IR_NOVAL;
    return i;
}

static void head(const char *name) {
    buf_printf(&asm_out, "\t.globl %s\n\t.type %s, @function\n%s:\n"
                         "\tpushq %%rbp\n\tmovq %%rsp, %%rbp\n\tsubq $64, %%rsp\n",
               name, name, name);
}

static void tail_empty(void) { buf_str(&asm_out, "\tleave\n\tret\n"); }

// Wrap one emitted body as a function taking (double, double) -> double.
static void emit_bin_f64(const char *name, IrOp op, IrVal a, IrVal b) {
    IrType ts[3] = {IR_T_F64, IR_T_F64, IR_T_F64};
    Fx fx;
    fx_begin(&fx, 3, ts);
    IrInst inst = inst_zero(op, IR_T_F64, 2);
    inst.u.bin.a = a;
    inst.u.bin.b = b;
    head(name);
    buf_str(&asm_out, "\tmovsd %xmm0, -8(%rbp)\n\tmovsd %xmm1, -16(%rbp)\n");
    if (!x64_sse_emit(&fx.ctx, &inst)) {
        fprintf(stderr, "x64_sse_emit refused %s\n", name);
        exit(2);
    }
    buf_add(&asm_out, fx.body.data, fx.body.len);
    buf_str(&asm_out, "\tmovsd -24(%rbp), %xmm0\n");
    tail_empty();
    fx_seal_labels(&fx);
}

// Wrap one emitted body as a function taking (double) -> i64 (an fcmp).
static void emit_fcmp_fn(const char *name, IrPred pred, IrVal a, IrVal b) {
    IrType ts[3] = {IR_T_F64, IR_T_F64, IR_T_I1};
    Fx fx;
    fx_begin(&fx, 3, ts);
    IrInst inst = inst_zero(IR_FCMP, IR_T_I1, 2);
    inst.u.cmp.pred = pred;
    inst.u.cmp.a = a;
    inst.u.cmp.b = b;
    head(name);
    buf_str(&asm_out, "\tmovsd %xmm0, -8(%rbp)\n\tmovsd %xmm1, -16(%rbp)\n");
    if (!x64_sse_emit(&fx.ctx, &inst)) {
        fprintf(stderr, "x64_sse_emit refused %s\n", name);
        exit(2);
    }
    buf_add(&asm_out, fx.body.data, fx.body.len);
    buf_str(&asm_out, "\tmovq -24(%rbp), %rax\n");
    tail_empty();
    fx_seal_labels(&fx);
}

// (double) -> double: fneg.
static void emit_unary_f64(const char *name, IrOp op, IrVal a) {
    IrType ts[2] = {IR_T_F64, IR_T_F64};
    Fx fx;
    fx_begin(&fx, 2, ts);
    IrInst inst = inst_zero(op, IR_T_F64, 1);
    inst.u.bin.a = a;
    head(name);
    buf_str(&asm_out, "\tmovsd %xmm0, -8(%rbp)\n");
    if (!x64_sse_emit(&fx.ctx, &inst)) {
        fprintf(stderr, "x64_sse_emit refused %s\n", name);
        exit(2);
    }
    buf_add(&asm_out, fx.body.data, fx.body.len);
    buf_str(&asm_out, "\tmovsd -16(%rbp), %xmm0\n");
    tail_empty();
    fx_seal_labels(&fx);
}

// (i64) -> double: sitofp / uitofp.
static void emit_int_to_f64(const char *name, IrOp op, IrType from) {
    IrType ts[2] = {from, IR_T_F64};
    Fx fx;
    fx_begin(&fx, 2, ts);
    IrInst inst = inst_zero(op, IR_T_F64, 1);
    inst.u.conv.v = 0;
    head(name);
    buf_str(&asm_out, "\tmovq %rdi, -8(%rbp)\n");
    if (!x64_sse_emit(&fx.ctx, &inst)) {
        fprintf(stderr, "x64_sse_emit refused %s\n", name);
        exit(2);
    }
    buf_add(&asm_out, fx.body.data, fx.body.len);
    buf_str(&asm_out, "\tmovsd -16(%rbp), %xmm0\n");
    tail_empty();
    fx_seal_labels(&fx);
}

// (double) -> integer: fptosi / fptoui.
static void emit_f64_to_int(const char *name, IrOp op, IrType to) {
    IrType ts[2] = {IR_T_F64, to};
    Fx fx;
    fx_begin(&fx, 2, ts);
    IrInst inst = inst_zero(op, to, 1);
    inst.u.conv.v = 0;
    head(name);
    buf_str(&asm_out, "\tmovsd %xmm0, -8(%rbp)\n");
    if (!x64_sse_emit(&fx.ctx, &inst)) {
        fprintf(stderr, "x64_sse_emit refused %s\n", name);
        exit(2);
    }
    buf_add(&asm_out, fx.body.data, fx.body.len);
    buf_str(&asm_out, "\tmovq -16(%rbp), %rax\n");
    tail_empty();
    fx_seal_labels(&fx);
}

// () -> double: an f64 constant.
static void emit_const_fn(const char *name, double v) {
    IrType ts[1] = {IR_T_F64};
    Fx fx;
    fx_begin(&fx, 1, ts);
    IrInst inst = inst_zero(IR_CONST, IR_T_F64, 0);
    inst.u.c.f = v;
    head(name);
    if (!x64_sse_emit(&fx.ctx, &inst)) {
        fprintf(stderr, "x64_sse_emit refused %s\n", name);
        exit(2);
    }
    buf_add(&asm_out, fx.body.data, fx.body.len);
    buf_str(&asm_out, "\tmovsd -8(%rbp), %xmm0\n");
    tail_empty();
    fx_seal_labels(&fx);
}

// (double*) -> double: an f64 load.
static void emit_load_fn(const char *name) {
    IrType ts[2] = {IR_T_PTR, IR_T_F64};
    Fx fx;
    fx_begin(&fx, 2, ts);
    IrInst inst = inst_zero(IR_LOAD, IR_T_F64, 1);
    inst.u.load.ptr = 0;
    inst.u.load.align = 8;
    head(name);
    buf_str(&asm_out, "\tmovq %rdi, -8(%rbp)\n");
    if (!x64_sse_emit(&fx.ctx, &inst)) {
        fprintf(stderr, "x64_sse_emit refused %s\n", name);
        exit(2);
    }
    buf_add(&asm_out, fx.body.data, fx.body.len);
    buf_str(&asm_out, "\tmovsd -16(%rbp), %xmm0\n");
    tail_empty();
    fx_seal_labels(&fx);
}

// (double*, double) -> void: an f64 store.
static void emit_store_fn(const char *name) {
    IrType ts[2] = {IR_T_PTR, IR_T_F64};
    Fx fx;
    fx_begin(&fx, 2, ts);
    IrInst inst = inst_zero(IR_STORE, IR_T_VOID, IR_NOVAL);
    inst.u.store.ptr = 0;
    inst.u.store.val = 1;
    inst.u.store.align = 8;
    head(name);
    buf_str(&asm_out, "\tmovq %rdi, -8(%rbp)\n\tmovsd %xmm0, -16(%rbp)\n");
    if (!x64_sse_emit(&fx.ctx, &inst)) {
        fprintf(stderr, "x64_sse_emit refused %s\n", name);
        exit(2);
    }
    buf_add(&asm_out, fx.body.data, fx.body.len);
    tail_empty();
    fx_seal_labels(&fx);
}

// (double) -> double: proves the argument/result helpers move through xmm0.
static void emit_arg_result_fn(const char *name) {
    IrType ts[2] = {IR_T_F64, IR_T_F64};
    Fx fx;
    fx_begin(&fx, 2, ts);
    head(name);
    buf_str(&asm_out, "\tmovsd %xmm0, -8(%rbp)\n");
    x64_sse_load_arg(&fx.ctx, 0, 0);
    x64_sse_store_result(&fx.ctx, 1);
    buf_add(&asm_out, fx.body.data, fx.body.len);
    buf_str(&asm_out, "\tmovsd -16(%rbp), %xmm0\n");
    tail_empty();
    fx_seal_labels(&fx);
}

// Bitcast between the raw double and its 64-bit word (NaN-boxing uses it).
static void emit_bitcast_fn(const char *name, IrType from, IrType to) {
    IrType ts[2] = {from, to};
    Fx fx;
    fx_begin(&fx, 2, ts);
    IrInst inst = inst_zero(IR_BITCAST, to, 1);
    inst.u.conv.v = 0;
    head(name);
    if (from == IR_T_F64)
        buf_str(&asm_out, "\tmovsd %xmm0, -8(%rbp)\n");
    else
        buf_str(&asm_out, "\tmovq %rdi, -8(%rbp)\n");
    if (!x64_sse_emit(&fx.ctx, &inst)) {
        fprintf(stderr, "x64_sse_emit refused %s\n", name);
        exit(2);
    }
    buf_add(&asm_out, fx.body.data, fx.body.len);
    if (to == IR_T_F64)
        buf_str(&asm_out, "\tmovsd -16(%rbp), %xmm0\n");
    else
        buf_str(&asm_out, "\tmovq -16(%rbp), %rax\n");
    tail_empty();
    fx_seal_labels(&fx);
}

// ---- value comparison ----------------------------------------------------

static uint64_t dbits(double d) {
    uint64_t u;
    memcpy(&u, &d, 8);
    return u;
}

static int failures, checks;

static void check_double(const char *what, double got, double want) {
    checks++;
    if (isnan(want) ? isnan(got) : dbits(got) == dbits(want)) return;
    failures++;
    printf("FAIL %s: got %a (0x%016llx) want %a (0x%016llx)\n", what, got,
           (unsigned long long)dbits(got), want, (unsigned long long)dbits(want));
}

static void check_bits(const char *what, double got, uint64_t want) {
    checks++;
    if (dbits(got) == want) return;
    failures++;
    printf("FAIL %s: got 0x%016llx want 0x%016llx\n", what,
           (unsigned long long)dbits(got), (unsigned long long)want);
}

static void check_i64(const char *what, int64_t got, int64_t want) {
    checks++;
    if (got == want) return;
    failures++;
    printf("FAIL %s: got %lld want %lld\n", what, (long long)got,
           (long long)want);
}

static void check_u64(const char *what, uint64_t got, uint64_t want) {
    checks++;
    if (got == want) return;
    failures++;
    printf("FAIL %s: got 0x%llx want 0x%llx\n", what,
           (unsigned long long)got, (unsigned long long)want);
}

// The C reference for each LLVM fcmp predicate, evaluated on the host's IEEE
// doubles (the language's reference semantics: NaN compares false in every
// ordered predicate and true in every unordered one).
static int fcmp_ref(IrPred p, double a, double b) {
    switch (p) {
        case IR_FCMP_OEQ: return a == b;
        case IR_FCMP_ONE: return !isnan(a) && !isnan(b) && a != b;
        case IR_FCMP_OLT: return a < b;
        case IR_FCMP_OLE: return a <= b;
        case IR_FCMP_OGT: return a > b;
        case IR_FCMP_OGE: return a >= b;
        case IR_FCMP_UEQ: return isnan(a) || isnan(b) || a == b;
        case IR_FCMP_UNE: return isnan(a) || isnan(b) || a != b;
        case IR_FCMP_ULT: return isnan(a) || isnan(b) || a < b;
        case IR_FCMP_ULE: return isnan(a) || isnan(b) || a <= b;
        case IR_FCMP_UGT: return isnan(a) || isnan(b) || a > b;
        case IR_FCMP_UGE: return isnan(a) || isnan(b) || a >= b;
        case IR_FCMP_ORD: return !isnan(a) && !isnan(b);
        case IR_FCMP_UNO: return isnan(a) || isnan(b);
        default: return -1;
    }
}

int main(void) {
    buf_init(&asm_out);
    buf_str(&asm_out, "\t.text\n");

    // Arithmetic, negation, remainder.
    emit_bin_f64("sse_add", IR_FADD, 0, 1);
    emit_bin_f64("sse_sub", IR_FSUB, 0, 1);
    emit_bin_f64("sse_mul", IR_FMUL, 0, 1);
    emit_bin_f64("sse_div", IR_FDIV, 0, 1);
    emit_bin_f64("sse_rem", IR_FREM, 0, 1);
    emit_unary_f64("sse_neg", IR_FNEG, 0);
    emit_const_fn("sse_pi", 3.141592653589793);
    emit_const_fn("sse_negzero", -0.0);
    emit_load_fn("sse_load");
    emit_store_fn("sse_store");
    emit_arg_result_fn("sse_argres");
    emit_bitcast_fn("sse_f2i", IR_T_F64, IR_T_I64);
    emit_bitcast_fn("sse_i2f", IR_T_I64, IR_T_F64);

    emit_int_to_f64("sse_sitofp_i64", IR_SITOFP, IR_T_I64);
    emit_int_to_f64("sse_sitofp_i32", IR_SITOFP, IR_T_I32);
    emit_int_to_f64("sse_uitofp_i64", IR_UITOFP, IR_T_I64);
    emit_int_to_f64("sse_uitofp_i32", IR_UITOFP, IR_T_I32);
    emit_f64_to_int("sse_fptosi_i64", IR_FPTOSI, IR_T_I64);
    emit_f64_to_int("sse_fptosi_i32", IR_FPTOSI, IR_T_I32);
    emit_f64_to_int("sse_fptoui_i64", IR_FPTOUI, IR_T_I64);
    emit_f64_to_int("sse_fptoui_i32", IR_FPTOUI, IR_T_I32);

    static const IrPred preds[] = {
        IR_FCMP_OEQ, IR_FCMP_ONE, IR_FCMP_OLT, IR_FCMP_OLE, IR_FCMP_OGT,
        IR_FCMP_OGE, IR_FCMP_UEQ, IR_FCMP_UNE, IR_FCMP_ULT, IR_FCMP_ULE,
        IR_FCMP_UGT, IR_FCMP_UGE, IR_FCMP_ORD, IR_FCMP_UNO,
    };
    static const char *pred_names[] = {
        "oeq", "one", "olt", "ole", "ogt", "oge", "ueq", "une",
        "ult", "ule", "ugt", "uge", "ord", "uno",
    };
    int npreds = (int)(sizeof preds / sizeof preds[0]);
    char name[32];
    for (int p = 0; p < npreds; p++) {
        snprintf(name, sizeof name, "sse_fcmp_%s", pred_names[p]);
        emit_fcmp_fn(name, preds[p], 0, 1);
    }

    char path[256], so[256], cmd[768];
    snprintf(path, sizeof path, "/tmp/x64_sse_test_%d.s", (int)getpid());
    snprintf(so, sizeof so, "/tmp/x64_sse_test_%d.so", (int)getpid());
    FILE *f = fopen(path, "w");
    if (!f) {
        perror(path);
        return 2;
    }
    fwrite(asm_out.data, 1, asm_out.len, f);
    fclose(f);
    snprintf(cmd, sizeof cmd, "cc -shared -fPIC -o %s %s -lm", so, path);
    if (system(cmd) != 0) {
        fprintf(stderr, "cc failed: %s\n", cmd);
        return 2;
    }
    void *lib = dlopen(so, RTLD_NOW);
    if (!lib) {
        fprintf(stderr, "dlopen: %s\n", dlerror());
        return 2;
    }
    unlink(path);

    double (*add)(double, double) = dlsym(lib, "sse_add");
    double (*sub)(double, double) = dlsym(lib, "sse_sub");
    double (*mul)(double, double) = dlsym(lib, "sse_mul");
    double (*div)(double, double) = dlsym(lib, "sse_div");
    double (*rem)(double, double) = dlsym(lib, "sse_rem");
    double (*neg)(double) = dlsym(lib, "sse_neg");
    double (*pi)(void) = dlsym(lib, "sse_pi");
    double (*negzero)(void) = dlsym(lib, "sse_negzero");
    double (*ld)(double *) = dlsym(lib, "sse_load");
    void (*st)(double *, double) = dlsym(lib, "sse_store");
    double (*argres)(double) = dlsym(lib, "sse_argres");
    uint64_t (*f2bits)(double) = dlsym(lib, "sse_f2i");
    double (*i2f64)(uint64_t) = dlsym(lib, "sse_i2f");
    double (*sitofp64)(int64_t) = dlsym(lib, "sse_sitofp_i64");
    double (*sitofp32)(int64_t) = dlsym(lib, "sse_sitofp_i32");
    double (*uitofp64)(uint64_t) = dlsym(lib, "sse_uitofp_i64");
    double (*uitofp32)(uint64_t) = dlsym(lib, "sse_uitofp_i32");
    int64_t (*fptosi64)(double) = dlsym(lib, "sse_fptosi_i64");
    int64_t (*fptosi32)(double) = dlsym(lib, "sse_fptosi_i32");
    uint64_t (*fptoui64)(double) = dlsym(lib, "sse_fptoui_i64");
    uint64_t (*fptoui32)(double) = dlsym(lib, "sse_fptoui_i32");
    if (!add || !sub || !mul || !div || !rem || !neg || !pi || !negzero ||
        !ld || !st || !argres || !f2bits || !i2f64 || !sitofp64 || !sitofp32 || !uitofp64 ||
        !uitofp32 || !fptosi64 || !fptosi32 || !fptoui64 || !fptoui32) {
        fprintf(stderr, "missing symbol: %s\n", dlerror());
        return 2;
    }

    double inf = 1.0 / 0.0;
    double nan = 0.0 / 0.0;
    struct { double a, b; } pairs[] = {
        {1.5, 2.25}, {-3.0, 0.5}, {0.0, -0.0}, {1.0, 3.0}, {1.0, 1.0},
        {inf, 1.0}, {inf, inf}, {nan, 1.0}, {1.0, nan}, {1e308, 10.0},
        {1e-320, 1e-320}, {0.0, 0.0}, {-0.0, -0.0},
    };
    int npairs = (int)(sizeof pairs / sizeof pairs[0]);
    for (int k = 0; k < npairs; k++) {
        double a = pairs[k].a, b = pairs[k].b;
        char label[64];
        snprintf(label, sizeof label, "add(%g,%g)", a, b);
        check_double(label, add(a, b), a + b);
        snprintf(label, sizeof label, "sub(%g,%g)", a, b);
        check_double(label, sub(a, b), a - b);
        snprintf(label, sizeof label, "mul(%g,%g)", a, b);
        check_double(label, mul(a, b), a * b);
        snprintf(label, sizeof label, "div(%g,%g)", a, b);
        check_double(label, div(a, b), a / b);
        snprintf(label, sizeof label, "rem(%g,%g)", a, b);
        check_double(label, rem(a, b), fmod(a, b));
    }

    // Negation flips the sign bit even for NaN and zero.
    double negs[] = {0.0, -0.0, 1.5, -2.5, inf, -inf, nan};
    for (size_t k = 0; k < sizeof negs / sizeof negs[0]; k++) {
        char label[48];
        snprintf(label, sizeof label, "neg(%g)", negs[k]);
        check_bits(label, neg(negs[k]), dbits(negs[k]) ^ (1ULL << 63));
    }

    check_bits("const pi", pi(), dbits(3.141592653589793));
    check_bits("const -0.0", negzero(), 1ULL << 63);
    check_bits("argres(7.25)", argres(7.25), dbits(7.25));

    // Boxing a double is its exact bit pattern, including a payload NaN and
    // -0.0; unboxing gives the same double back and never hits the tag range.
    uint64_t boxwords[] = {dbits(0.0), dbits(-0.0), dbits(3.25), dbits(inf),
                           dbits(nan), 0x7FF8000000001234ULL,
                           0xFFF8000000000001ULL};
    for (size_t k = 0; k < sizeof boxwords / sizeof boxwords[0]; k++) {
        double d;
        memcpy(&d, &boxwords[k], 8);
        char label[48];
        snprintf(label, sizeof label, "f2i(0x%llx)",
                 (unsigned long long)boxwords[k]);
        check_u64(label, f2bits(d), boxwords[k]);
        snprintf(label, sizeof label, "i2f(0x%llx)",
                 (unsigned long long)boxwords[k]);
        check_bits(label, i2f64(boxwords[k]), boxwords[k]);
    }

    double cell = 2.5;
    check_bits("load", ld(&cell), dbits(2.5));
    st(&cell, -9.75);
    check_bits("store", cell, dbits(-9.75));

    // Comparisons over every predicate.
    struct { double a, b; } cmp_pairs[] = {
        {1.0, 2.0}, {2.0, 1.0}, {1.0, 1.0}, {0.0, -0.0}, {inf, inf},
        {inf, 1.0}, {nan, 1.0}, {1.0, nan}, {-1.0, -2.0},
    };
    for (int p = 0; p < npreds; p++) {
        snprintf(name, sizeof name, "sse_fcmp_%s", pred_names[p]);
        int64_t (*fn)(double, double) = dlsym(lib, name);
        if (!fn) {
            fprintf(stderr, "missing %s\n", name);
            return 2;
        }
        for (size_t k = 0; k < sizeof cmp_pairs / sizeof cmp_pairs[0]; k++) {
            double a = cmp_pairs[k].a, b = cmp_pairs[k].b;
            int want = fcmp_ref(preds[p], a, b);
            char label[64];
            snprintf(label, sizeof label, "fcmp_%s(%g,%g)", pred_names[p], a, b);
            check_i64(label, fn(a, b), want);
        }
    }

    // Conversions.
    int64_t s64[] = {0, 1, -1, 42, -42, (1LL << 53), -(1LL << 53),
                     INT64_MAX, INT64_MIN, (1LL << 62) + 3};
    for (size_t k = 0; k < sizeof s64 / sizeof s64[0]; k++) {
        char label[48];
        snprintf(label, sizeof label, "sitofp64(%lld)", (long long)s64[k]);
        check_double(label, sitofp64(s64[k]), (double)s64[k]);
    }
    check_double("sitofp32(-5)", sitofp32((int32_t)-5), -5.0);
    check_double("sitofp32(max)", sitofp32((int32_t)INT32_MAX), (double)INT32_MAX);

    uint64_t u64[] = {0, 1, 42, (1ULL << 53), (1ULL << 63) - 1, (1ULL << 63),
                      (1ULL << 63) + 1024, UINT64_MAX};
    for (size_t k = 0; k < sizeof u64 / sizeof u64[0]; k++) {
        char label[48];
        snprintf(label, sizeof label, "uitofp64(%llu)",
                 (unsigned long long)u64[k]);
        check_double(label, uitofp64(u64[k]), (double)u64[k]);
    }
    check_double("uitofp32(max)", uitofp32(UINT32_MAX), (double)UINT32_MAX);

    double f2i[] = {0.0, -0.0, 1.9, -1.9, 42.0, -42.0, 1e15, -1e15, 16777216.0};
    for (size_t k = 0; k < sizeof f2i / sizeof f2i[0]; k++) {
        char label[48];
        snprintf(label, sizeof label, "fptosi64(%g)", f2i[k]);
        check_i64(label, fptosi64(f2i[k]), (int64_t)f2i[k]);
        snprintf(label, sizeof label, "fptosi32(%g)", f2i[k]);
        if (f2i[k] <= INT32_MAX && f2i[k] >= INT32_MIN)
            check_i64(label, fptosi32(f2i[k]), (int64_t)(int32_t)f2i[k]);
    }
    check_i64("fptosi64(999999999999)", fptosi64(999999999999.0),
              999999999999LL);
    // The hardware's out-of-range and NaN answer is the indefinite value.
    check_i64("fptosi64(NaN)", fptosi64(nan), INT64_MIN);
    check_i64("fptosi64(1e30)", fptosi64(1e30), INT64_MIN);

    double u2i[] = {0.0, 1.9, 42.0, 1e15, 4503599627370496.0,
                    9223372036854774784.0, 9223372036854775808.0,
                    18446744073709549568.0};
    for (size_t k = 0; k < sizeof u2i / sizeof u2i[0]; k++) {
        char label[48];
        snprintf(label, sizeof label, "fptoui64(%g)", u2i[k]);
        check_u64(label, fptoui64(u2i[k]), (uint64_t)u2i[k]);
    }
    check_u64("fptoui32(4294967040)", fptoui32(4294967040.0), 4294967040ULL);

    dlclose(lib);
    unlink(so);

    if (failures) {
        printf("%d/%d checks failed\n", failures, checks);
        return 1;
    }
    printf("x64 sse: %d checks passed\n", checks);
    return 0;
}
