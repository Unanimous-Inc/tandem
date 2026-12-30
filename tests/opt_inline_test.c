// Unit tests for compiler/opt_inline.c: leaf-function inlining over the own IR.
// The driver is tests/ir-tests.sh.

#define _POSIX_C_SOURCE 200809L

#include "../compiler/ir.h"
#include "../compiler/ir_verify.h"
#include "../compiler/opt_inline.h"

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

static IrModule *parse(const char *text) {
    IrParseError err;
    IrModule *m = ir_parse_module(text, &err);
    if (!m) {
        fprintf(stderr, "parse failed at %d:%d: %s\n", err.line, err.col, err.msg);
        failures++;
    }
    return m;
}

static bool verifies(IrModule *m) {
    IrVerifyError e;
    if (ir_verify(m, &e)) return true;
    fprintf(stderr, "verify refused: %s: %s\n", e.diag, e.msg);
    return false;
}

static bool has_callee_call(const char *text, const char *callee) {
    char needle[96];
    snprintf(needle, sizeof needle, "call @%s(", callee);
    return text ? strstr(text, needle) != NULL : false;
}

static const char *leaf_module =
    "module {\n"
    "  func @leaf(i64) -> i64 {\n"
    "  entry:\n"
    "    %1 = alloca 8 align 8\n"
    "    store %0, %1 align 8\n"
    "    %2 = load i64 %1 align 8\n"
    "    %3 = const i64 0\n"
    "    %4 = icmp slt %2, %3\n"
    "    condbr %4, neg, pos\n"
    "  neg:\n"
    "    %5 = const i64 -1\n"
    "    ret i64 %5\n"
    "  pos:\n"
    "    %6 = const i64 1\n"
    "    ret i64 %6\n"
    "  }\n"
    "  func @caller(i64) -> i64 {\n"
    "  entry:\n"
    "    %1 = const i64 41\n"
    "    %2 = call @leaf(i64 %1) -> i64\n"
    "    %3 = add i64 %2, %0\n"
    "    ret i64 %3\n"
    "  }\n"
    "}\n";

static void test_inline_multiblock(void) {
    unsetenv("TANDEM_OPT_INLINE");
    IrModule *m = parse(leaf_module);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(verifies(m));
    int n = opt_inline_module(m);
    CHECK(n == 1);
    CHECK(verifies(m));
    char *text = ir_module_text(m);
    CHECK(text && !has_callee_call(text, "leaf"));
    CHECK(text && strstr(text, "func @leaf") != NULL);
    free(text);
    ir_module_free(m);
}

static void test_knob_off(void) {
    setenv("TANDEM_OPT_INLINE", "0", 1);
    IrModule *m = parse(leaf_module);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(opt_inline_module(m) == 0);
    char *text = ir_module_text(m);
    CHECK(text && has_callee_call(text, "leaf"));
    free(text);
    ir_module_free(m);
    unsetenv("TANDEM_OPT_INLINE");
}

static void test_threshold(void) {
    // The leaf body is nine instructions; a threshold under that refuses it.
    setenv("TANDEM_OPT_INLINE", "3", 1);
    IrModule *m = parse(leaf_module);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(opt_inline_module(m) == 0);
    char *text = ir_module_text(m);
    CHECK(text && has_callee_call(text, "leaf"));
    free(text);
    ir_module_free(m);
    setenv("TANDEM_OPT_INLINE", "24", 1);
    m = parse(leaf_module);
    CHECK(m != NULL);
    if (m) {
        CHECK(opt_inline_module(m) == 1);
        CHECK(verifies(m));
        ir_module_free(m);
    }
    unsetenv("TANDEM_OPT_INLINE");
}

static void test_nonleaf_refused(void) {
    unsetenv("TANDEM_OPT_INLINE");
    const char *text =
        "module {\n"
        "  func @inner(i64) -> i64 {\n"
        "  entry:\n"
        "    %1 = const i64 1\n"
        "    %2 = add i64 %0, %1\n"
        "    ret i64 %2\n"
        "  }\n"
        "  func @outer(i64) -> i64 {\n"
        "  entry:\n"
        "    %1 = call @inner(i64 %0) -> i64\n"
        "    ret i64 %1\n"
        "  }\n"
        "  func @caller(i64) -> i64 {\n"
        "  entry:\n"
        "    %1 = call @outer(i64 %0) -> i64\n"
        "    ret i64 %1\n"
        "  }\n"
        "}\n";
    IrModule *m = parse(text);
    CHECK(m != NULL);
    if (!m) return;
    int n = opt_inline_module(m);
    CHECK(n == 1); // @inner into @outer, never @outer into @caller
    CHECK(verifies(m));
    char *out = ir_module_text(m);
    CHECK(out && has_callee_call(out, "outer"));
    CHECK(out && !has_callee_call(out, "inner"));
    free(out);
    ir_module_free(m);
}

static void test_void_leaf(void) {
    unsetenv("TANDEM_OPT_INLINE");
    const char *text =
        "module {\n"
        "  global @g align 8 size 8\n"
        "  func @setg(i64) -> void {\n"
        "  entry:\n"
        "    %1 = global @g\n"
        "    store %0, %1 align 8\n"
        "    ret void\n"
        "  }\n"
        "  func @caller(i64) -> void {\n"
        "  entry:\n"
        "    call @setg(i64 %0) -> void\n"
        "    ret void\n"
        "  }\n"
        "}\n";
    IrModule *m = parse(text);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(opt_inline_module(m) == 1);
    CHECK(verifies(m));
    char *out = ir_module_text(m);
    CHECK(out && !has_callee_call(out, "setg"));
    free(out);
    ir_module_free(m);
}

int main(void) {
    test_inline_multiblock();
    test_knob_off();
    test_threshold();
    test_nonleaf_refused();
    test_void_leaf();
    printf("opt_inline: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
