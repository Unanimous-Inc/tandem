// Unit tests for compiler/opt_narrow.c: integer induction-variable narrowing.
// The driver is tests/ir-tests.sh (compiled beside ir.c and the verifier).

#include "../compiler/opt_narrow.h"
#include "../compiler/ir_verify.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
static int checks = 0;

static void check(bool ok, const char *what, int line) {
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "FAIL  line %d: %s\n", line, what);
    }
}

#define CHECK(cond) check((cond), #cond, __LINE__)

static char *run_pass(const char *text, unsigned *count_out) {
    IrParseError perr;
    memset(&perr, 0, sizeof perr);
    IrModule *m = ir_parse_module(text, &perr);
    if (!m) {
        fprintf(stderr, "FAIL  parse at %d:%d: %s\n", perr.line, perr.col,
                perr.msg);
        failures++;
        checks++;
        return NULL;
    }
    unsigned n = opt_narrow_module(m);
    if (count_out) *count_out = n;
    IrVerifyError verr;
    if (!ir_verify(m, &verr)) {
        fprintf(stderr, "FAIL  verifier after pass: %s: %s: %s\n", verr.diag,
                verr.block, verr.msg);
        failures++;
        checks++;
        ir_module_free(m);
        return NULL;
    }
    char *out = ir_module_text(m);
    ir_module_free(m);
    return out;
}

// An SSA induction variable on a phi, with a trunc/zext pair the narrowing
// makes redundant.
static void test_phi_counter_narrows(void) {
    const char *src =
        "module {\n"
        "  func @f() -> i64 {\n"
        "  entry:\n"
        "    %0 = const i64 0\n"
        "    br loop\n"
        "  loop:\n"
        "    %1 = phi i64 [%0, entry], [%5, latch]\n"
        "    %2 = const i64 1000\n"
        "    %3 = icmp slt %1, %2\n"
        "    condbr %3, body, exit\n"
        "  latch:\n"
        "    %4 = const i64 1\n"
        "    %5 = add i64 %1, %4\n"
        "    br loop\n"
        "  body:\n"
        "    %6 = trunc %1 to i32\n"
        "    %7 = zext %6 to i64\n"
        "    %9 = const i64 7\n"
        "    %10 = icmp slt %7, %9\n"
        "    condbr %10, latch, exit\n"
        "  exit:\n"
        "    ret i64 %1\n"
        "  }\n"
        "}\n";
    unsigned n = 0;
    char *out = run_pass(src, &n);
    CHECK(out != NULL);
    if (!out) return;
    CHECK(n == 1);
    CHECK(strstr(out, "phi i32") != NULL);
    CHECK(strstr(out, "add i32") != NULL);
    CHECK(strstr(out, "const i32 1000") != NULL);
    CHECK(strstr(out, "trunc") == NULL);
    free(out);
}

// The frame-slot form the core lowering emits before local promotion.
static void test_slot_counter_narrows(void) {
    const char *src =
        "module {\n"
        "  func @f() -> i64 {\n"
        "  entry:\n"
        "    %0 = alloca 8 align 8\n"
        "    %1 = const i64 0\n"
        "    store %1, %0 align 8\n"
        "    br cond\n"
        "  cond:\n"
        "    %2 = load i64 %0 align 8\n"
        "    %3 = const i64 100\n"
        "    %4 = icmp slt %2, %3\n"
        "    condbr %4, body, exit\n"
        "  body:\n"
        "    br latch\n"
        "  latch:\n"
        "    %5 = load i64 %0 align 8\n"
        "    %6 = const i64 1\n"
        "    %7 = add i64 %5, %6\n"
        "    store %7, %0 align 8\n"
        "    br cond\n"
        "  exit:\n"
        "    %8 = load i64 %0 align 8\n"
        "    ret i64 %8\n"
        "  }\n"
        "}\n";
    unsigned n = 0;
    char *out = run_pass(src, &n);
    CHECK(out != NULL);
    if (!out) return;
    CHECK(n == 1);
    CHECK(strstr(out, "load i32") != NULL);
    CHECK(strstr(out, "add i32") != NULL);
    CHECK(strstr(out, "const i32 100") != NULL);
    CHECK(strstr(out, "sext") != NULL); // the exit load is widened in place
    free(out);
}

// A bound past the signed 32-bit range keeps the counter at i64.
static void test_out_of_range_stays_i64(void) {
    const char *src =
        "module {\n"
        "  func @f() -> i64 {\n"
        "  entry:\n"
        "    %0 = alloca 8 align 8\n"
        "    %1 = const i64 0\n"
        "    store %1, %0 align 8\n"
        "    br cond\n"
        "  cond:\n"
        "    %2 = load i64 %0 align 8\n"
        "    %3 = const i64 3000000000\n"
        "    %4 = icmp slt %2, %3\n"
        "    condbr %4, body, exit\n"
        "  body:\n"
        "    br latch\n"
        "  latch:\n"
        "    %5 = load i64 %0 align 8\n"
        "    %6 = const i64 1\n"
        "    %7 = add i64 %5, %6\n"
        "    store %7, %0 align 8\n"
        "    br cond\n"
        "  exit:\n"
        "    %8 = load i64 %0 align 8\n"
        "    ret i64 %8\n"
        "  }\n"
        "}\n";
    unsigned n = 99;
    char *out = run_pass(src, &n);
    CHECK(out != NULL);
    if (!out) return;
    CHECK(n == 0);
    CHECK(strstr(out, "add i64") != NULL);
    CHECK(strstr(out, "load i32") == NULL);
    free(out);
}

// The redundant extension cleanup: trunc(zext x) collapses and a signed
// compare through a sex/zext against a 32-bit constant compares i32 directly.
static void test_redundant_extensions(void) {
    const char *src =
        "module {\n"
        "  func @f(i32) -> i1 {\n"
        "  entry:\n"
        "    %1 = zext %0 to i64\n"
        "    %2 = trunc %1 to i32\n"
        "    %3 = const i32 5\n"
        "    %4 = icmp eq %2, %3\n"
        "    %5 = const i64 3\n"
        "    %6 = icmp ne %1, %5\n"
        "    %7 = sext %0 to i64\n"
        "    %8 = const i64 9\n"
        "    %9 = icmp slt %7, %8\n"
        "    %10 = and i1 %4, %6\n"
        "    %11 = and i1 %10, %9\n"
        "    ret i1 %11\n"
        "  }\n"
        "}\n";
    unsigned n = 99;
    char *out = run_pass(src, &n);
    CHECK(out != NULL);
    if (!out) return;
    CHECK(n == 0);
    CHECK(strstr(out, "zext") == NULL);
    CHECK(strstr(out, "trunc") == NULL);
    CHECK(strstr(out, "sext") == NULL);
    CHECK(strstr(out, "const i32 9") != NULL);
    free(out);
}

int main(void) {
    test_phi_counter_narrows();
    test_slot_counter_narrows();
    test_out_of_range_stays_i64();
    test_redundant_extensions();
    printf("opt_narrow_tests: %d checks passed\n", checks);
    return failures ? 1 : 0;
}
