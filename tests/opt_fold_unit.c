// Unit test for compiler/opt_fold.c: constant folding and algebraic
// simplification on the own IR. Every folded module must still verify.

#include "../compiler/ir.h"
#include "../compiler/ir_verify.h"
#include "../compiler/opt_fold.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            fails++;                                                         \
        }                                                                    \
    } while (0)

static char *fold(const char *src, bool *changed_out) {
    IrParseError pe;
    memset(&pe, 0, sizeof pe);
    IrModule *m = ir_parse_module(src, &pe);
    if (!m) {
        fprintf(stderr, "parse failed at %d:%d: %s\n", pe.line, pe.col, pe.msg);
        fails++;
        return NULL;
    }
    IrVerifyError ve;
    if (!ir_verify(m, &ve)) {
        fprintf(stderr, "pre-verify failed: %s: %s\n", ve.diag, ve.msg);
        ir_module_free(m);
        fails++;
        return NULL;
    }
    bool changed = opt_fold_module(m);
    if (changed_out) *changed_out = changed;
    if (!ir_verify(m, &ve)) {
        fprintf(stderr, "post-verify failed: %s: %s\n", ve.diag, ve.msg);
        ir_module_free(m);
        fails++;
        return NULL;
    }
    char *text = ir_module_text(m);
    ir_module_free(m);
    return text;
}

static bool has(const char *text, const char *needle) {
    return text && strstr(text, needle) != NULL;
}

static void test_int_constants(void) {
    const char *src =
        "module {\n"
        "  func @f() -> i64 {\n"
        "  entry:\n"
        "    %0 = const i64 2\n"
        "    %1 = const i64 3\n"
        "    %2 = add i64 %0, %1\n"
        "    %3 = mul i64 %2, %1\n"
        "    %4 = const i64 7\n"
        "    %5 = sdiv i64 %4, %0\n"
        "    %6 = sub i64 %5, %1\n"
        "    ret i64 %6\n"
        "  }\n"
        "}\n";
    bool changed = false;
    char *t = fold(src, &changed);
    CHECK(changed);
    CHECK(has(t, "const i64 5"));
    CHECK(has(t, "const i64 15"));
    CHECK(has(t, "const i64 3"));
    CHECK(has(t, "const i64 0"));
    CHECK(!has(t, "add i64"));
    CHECK(!has(t, "mul i64"));
    CHECK(!has(t, "sdiv i64"));
    CHECK(!has(t, "sub i64"));
    free(t);

    // Width wrapping: i8 200 + 100 = 300 -> 44.
    const char *wrap =
        "module {\n"
        "  func @f() -> i8 {\n"
        "  entry:\n"
        "    %0 = const i8 200\n"
        "    %1 = const i8 100\n"
        "    %2 = add i8 %0, %1\n"
        "    ret i8 %2\n"
        "  }\n"
        "}\n";
    t = fold(wrap, &changed);
    CHECK(has(t, "const i8 44"));
    free(t);

    // Unsigned division and remainder; signed remainder sign.
    const char *div =
        "module {\n"
        "  func @f() -> i64 {\n"
        "  entry:\n"
        "    %0 = const i64 -7\n"
        "    %1 = const i64 2\n"
        "    %2 = srem i64 %0, %1\n"
        "    %3 = const i64 17\n"
        "    %4 = const i64 5\n"
        "    %5 = urem i64 %3, %4\n"
        "    %6 = add i64 %2, %5\n"
        "    ret i64 %6\n"
        "  }\n"
        "}\n";
    t = fold(div, &changed);
    CHECK(has(t, "const i64 -1"));
    CHECK(has(t, "const i64 2"));
    free(t);

    // Division by zero is left alone.
    const char *zero =
        "module {\n"
        "  func @f(i64) -> i64 {\n"
        "  entry:\n"
        "    %1 = const i64 0\n"
        "    %2 = sdiv i64 %0, %1\n"
        "    ret i64 %2\n"
        "  }\n"
        "}\n";
    t = fold(zero, &changed);
    CHECK(has(t, "sdiv i64"));
    free(t);

    // Bitwise and shifts.
    const char *shifts =
        "module {\n"
        "  func @f() -> i64 {\n"
        "  entry:\n"
        "    %0 = const i64 1\n"
        "    %1 = const i64 4\n"
        "    %2 = shl i64 %0, %1\n"
        "    %3 = const i64 3\n"
        "    %4 = ashr i64 %2, %3\n"
        "    ret i64 %4\n"
        "  }\n"
        "}\n";
    t = fold(shifts, &changed);
    CHECK(has(t, "const i64 16"));
    CHECK(has(t, "const i64 2"));
    free(t);
}

static void test_identities(void) {
    const char *src =
        "module {\n"
        "  func @f(i64, i64) -> i64 {\n"
        "  entry:\n"
        "    %2 = const i64 0\n"
        "    %3 = const i64 1\n"
        "    %4 = add i64 %0, %2\n"
        "    %5 = mul i64 %4, %3\n"
        "    %6 = mul i64 %5, %2\n"
        "    %7 = sub i64 %1, %1\n"
        "    %8 = add i64 %6, %7\n"
        "    ret i64 %8\n"
        "  }\n"
        "}\n";
    bool changed = false;
    char *t = fold(src, &changed);
    CHECK(changed);
    CHECK(!has(t, "add i64 %0"));
    CHECK(!has(t, "mul i64"));
    CHECK(!has(t, "sub i64"));
    free(t);
}

static void test_f64(void) {
    const char *src =
        "module {\n"
        "  func @f() -> f64 {\n"
        "  entry:\n"
        "    %0 = const f64 1.5\n"
        "    %1 = const f64 2.0\n"
        "    %2 = fmul f64 %0, %1\n"
        "    %3 = fdiv f64 %2, %1\n"
        "    %4 = fadd f64 %3, %1\n"
        "    ret f64 %4\n"
        "  }\n"
        "}\n";
    bool changed = false;
    char *t = fold(src, &changed);
    CHECK(changed);
    CHECK(!has(t, "fmul f64"));
    CHECK(!has(t, "fdiv f64"));
    CHECK(!has(t, "fadd f64"));
    free(t);

    // f64 constants and comparisons, including NaN and signed zero.
    const char *cmp =
        "module {\n"
        "  func @f() -> i1 {\n"
        "  entry:\n"
        "    %0 = const f64 0.0\n"
        "    %1 = const f64 -0.0\n"
        "    %2 = fcmp oeq %0, %1\n"
        "    %3 = const f64 nan\n"
        "    %4 = fcmp uno %0, %3\n"
        "    %5 = fcmp ord %0, %3\n"
        "    %6 = fcmp olt %0, %1\n"
        "    %7 = icmp eq %2, %4\n"
        "    %8 = icmp eq %7, %5\n"
        "    %9 = icmp eq %8, %6\n"
        "    ret i1 %9\n"
        "  }\n"
        "}\n";
    t = fold(cmp, &changed);
    CHECK(has(t, "const i1 1"));
    CHECK(has(t, "const i1 0"));
    CHECK(!has(t, "fcmp"));
    CHECK(!has(t, "icmp"));
    free(t);

    // x * 1.0 collapses; x * 0.0 must not.
    const char *ident =
        "module {\n"
        "  func @f(f64) -> f64 {\n"
        "  entry:\n"
        "    %1 = const f64 1.0\n"
        "    %2 = fmul f64 %0, %1\n"
        "    %3 = const f64 0.0\n"
        "    %4 = fmul f64 %2, %3\n"
        "    ret f64 %4\n"
        "  }\n"
        "}\n";
    t = fold(ident, &changed);
    CHECK(!has(t, "fmul f64 %0, %1"));
    CHECK(has(t, "fmul f64"));
    free(t);
}

static void test_icmp(void) {
    const char *src =
        "module {\n"
        "  func @f() -> i1 {\n"
        "  entry:\n"
        "    %0 = const i64 -1\n"
        "    %1 = const i64 1\n"
        "    %2 = icmp slt %0, %1\n"
        "    %3 = icmp ult %0, %1\n"
        "    %4 = icmp eq %2, %3\n"
        "    ret i1 %4\n"
        "  }\n"
        "}\n";
    bool changed = false;
    char *t = fold(src, &changed);
    CHECK(has(t, "const i1 1"));
    CHECK(has(t, "const i1 0"));
    CHECK(!has(t, "icmp"));
    free(t);
}

static void test_branch(void) {
    const char *src =
        "module {\n"
        "  func @f() -> i64 {\n"
        "  entry:\n"
        "    %0 = const i1 1\n"
        "    condbr %0, yes, no\n"
        "  yes:\n"
        "    %1 = const i64 10\n"
        "    br done\n"
        "  no:\n"
        "    %2 = const i64 20\n"
        "    br done\n"
        "  done:\n"
        "    %3 = phi i64 [%1, yes], [%2, no]\n"
        "    ret i64 %3\n"
        "  }\n"
        "}\n";
    bool changed = false;
    char *t = fold(src, &changed);
    CHECK(changed);
    CHECK(!has(t, "condbr"));
    CHECK(has(t, "br yes"));
    free(t);

    // The folded edge's phi arm goes with it.
    const char *src_prune =
        "module {\n"
        "  func @f() -> i64 {\n"
        "  entry:\n"
        "    %0 = const i1 1\n"
        "    %1 = const i64 0\n"
        "    condbr %0, yes, done\n"
        "  yes:\n"
        "    %2 = const i64 10\n"
        "    br done\n"
        "  done:\n"
        "    %3 = phi i64 [%2, yes], [%1, entry]\n"
        "    ret i64 %3\n"
        "  }\n"
        "}\n";
    t = fold(src_prune, &changed);
    CHECK(changed);
    CHECK(!has(t, "condbr"));
    CHECK(has(t, "br yes"));
    CHECK(!has(t, "entry]"));
    free(t);

    // A dropped block whose only predecessor was folded away still verifies.
    const char *src2 =
        "module {\n"
        "  func @f() -> i64 {\n"
        "  entry:\n"
        "    %0 = const i1 0\n"
        "    condbr %0, dead, live\n"
        "  dead:\n"
        "    br join\n"
        "  live:\n"
        "    br join\n"
        "  join:\n"
        "    %1 = const i64 5\n"
        "    ret i64 %1\n"
        "  }\n"
        "}\n";
    t = fold(src2, &changed);
    CHECK(changed);
    CHECK(!has(t, "condbr"));
    CHECK(has(t, "br live"));
    free(t);

    // A block made unreachable by the fold is removed, so its uses of entry
    // values no longer fail the dominance check.
    const char *src3 =
        "module {\n"
        "  func @f() -> i64 {\n"
        "  entry:\n"
        "    %0 = const i64 1\n"
        "    %1 = const i1 1\n"
        "    condbr %1, keep, gone\n"
        "  keep:\n"
        "    ret i64 %0\n"
        "  gone:\n"
        "    %2 = add i64 %0, %0\n"
        "    ret i64 %2\n"
        "  }\n"
        "}\n";
    t = fold(src3, &changed);
    CHECK(changed);
    CHECK(!has(t, "gone"));
    CHECK(has(t, "ret i64 %0"));
    free(t);
}

int main(void) {
    test_int_constants();
    test_identities();
    test_f64();
    test_icmp();
    test_branch();
    if (fails) {
        fprintf(stderr, "%d failure(s)\n", fails);
        return 1;
    }
    printf("opt_fold unit: ok\n");
    return 0;
}
