// Unit tests for compiler/opt_promote.c: local promotion of non-escaping
// entry-block allocas into SSA values. The driver is tests/opt-promote.sh.

#include "../compiler/ir.h"
#include "../compiler/ir_verify.h"
#include "../compiler/opt_promote.h"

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
    if (!m) fprintf(stderr, "parse failed: %s\n", err.msg);
    return m;
}

static bool verifies(IrModule *m) {
    IrVerifyError err;
    if (ir_verify(m, &err)) return true;
    ir_verify_report(stderr, &err);
    return false;
}

static bool contains(const char *hay, const char *needle) {
    return strstr(hay, needle) != NULL;
}

static void test_straight_line(void) {
    const char *src =
        "module {\n"
        "  func @f(i64) -> i64 {\n"
        "  entry:\n"
        "    %1 = alloca 8 align 8\n"
        "    store %0, %1 align 8\n"
        "    %2 = load i64 %1 align 8\n"
        "    %3 = const i64 1\n"
        "    %4 = add i64 %2, %3\n"
        "    store %4, %1 align 8\n"
        "    %5 = load i64 %1 align 8\n"
        "    ret i64 %5\n"
        "  }\n"
        "}\n";
    IrModule *m = parse(src);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(verifies(m));
    int n = ir_promote_allocas_no_gc(m);
    CHECK(n == 1);
    CHECK(verifies(m));
    char *t = ir_module_text(m);
    CHECK(t && !contains(t, "alloca") && !contains(t, "load") && !contains(t, "store"));
    CHECK(t && contains(t, "add i64 %0, %3"));
    CHECK(t && contains(t, "ret i64 %4"));
    free(t);
    CHECK(ir_promote_allocas(m) == 0);
    ir_module_free(m);
}

static void test_diamond_phi(void) {
    const char *src =
        "module {\n"
        "  func @f(i64) -> i64 {\n"
        "  entry:\n"
        "    %1 = alloca 8 align 8\n"
        "    %2 = const i1 1\n"
        "    condbr %2, a, b\n"
        "  a:\n"
        "    %3 = const i64 10\n"
        "    store %3, %1 align 8\n"
        "    br join\n"
        "  b:\n"
        "    %4 = const i64 20\n"
        "    store %4, %1 align 8\n"
        "    br join\n"
        "  join:\n"
        "    %5 = load i64 %1 align 8\n"
        "    ret i64 %5\n"
        "  }\n"
        "}\n";
    IrModule *m = parse(src);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(verifies(m));
    CHECK(ir_promote_allocas_no_gc(m) == 1);
    CHECK(verifies(m));
    char *t = ir_module_text(m);
    CHECK(t && contains(t, "phi i64"));
    CHECK(t && !contains(t, "alloca") && !contains(t, "load") && !contains(t, "store"));
    free(t);
    ir_module_free(m);
}

static void test_loop_carried(void) {
    const char *src =
        "module {\n"
        "  func @f() -> i64 {\n"
        "  entry:\n"
        "    %0 = alloca 8 align 8\n"
        "    %1 = const i64 0\n"
        "    store %1, %0 align 8\n"
        "    br loop\n"
        "  loop:\n"
        "    %2 = load i64 %0 align 8\n"
        "    %3 = const i64 1\n"
        "    %4 = add i64 %2, %3\n"
        "    store %4, %0 align 8\n"
        "    %5 = const i64 10\n"
        "    %6 = icmp slt %4, %5\n"
        "    condbr %6, loop, done\n"
        "  done:\n"
        "    %7 = load i64 %0 align 8\n"
        "    ret i64 %7\n"
        "  }\n"
        "}\n";
    IrModule *m = parse(src);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(verifies(m));
    CHECK(ir_promote_allocas_no_gc(m) == 1);
    CHECK(verifies(m));
    char *t = ir_module_text(m);
    CHECK(t && contains(t, "phi i64"));
    CHECK(t && !contains(t, "alloca") && !contains(t, "load") && !contains(t, "store"));
    free(t);
    ir_module_free(m);
}

static void test_escape_stays(void) {
    const char *src =
        "module {\n"
        "  global @g align 8 size 8\n"
        "  func @f(i64) -> i64 {\n"
        "  entry:\n"
        "    %1 = alloca 8 align 8\n"
        "    store %0, %1 align 8\n"
        "    %2 = global @g\n"
        "    store %1, %2 align 8\n"
        "    %3 = load i64 %1 align 8\n"
        "    ret i64 %3\n"
        "  }\n"
        "}\n";
    IrModule *m = parse(src);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(verifies(m));
    CHECK(ir_promote_allocas_no_gc(m) == 0);
    CHECK(verifies(m));
    char *t = ir_module_text(m);
    CHECK(t && contains(t, "alloca 8"));
    free(t);
    ir_module_free(m);
}

static void test_gep_escape_stays(void) {
    const char *src =
        "module {\n"
        "  func @f(i64) -> i64 {\n"
        "  entry:\n"
        "    %1 = alloca 8 align 8\n"
        "    store %0, %1 align 8\n"
        "    %2 = const i64 0\n"
        "    %3 = gep %1, %2\n"
        "    %4 = load i64 %3 align 8\n"
        "    ret i64 %4\n"
        "  }\n"
        "}\n";
    IrModule *m = parse(src);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(verifies(m));
    CHECK(ir_promote_allocas_no_gc(m) == 0);
    CHECK(verifies(m));
    char *t = ir_module_text(m);
    CHECK(t && contains(t, "alloca 8"));
    free(t);
    ir_module_free(m);
}

static void test_mixed_types_stay(void) {
    const char *src =
        "module {\n"
        "  func @f(i64) -> i64 {\n"
        "  entry:\n"
        "    %1 = alloca 8 align 8\n"
        "    store %0, %1 align 8\n"
        "    %2 = load i32 %1 align 4\n"
        "    %3 = zext %2 to i64\n"
        "    ret i64 %3\n"
        "  }\n"
        "}\n";
    IrModule *m = parse(src);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(verifies(m));
    CHECK(ir_promote_allocas_no_gc(m) == 0);
    CHECK(verifies(m));
    char *t = ir_module_text(m);
    CHECK(t && contains(t, "alloca 8"));
    free(t);
    ir_module_free(m);
}

static void test_uninitialised_path_stays(void) {
    const char *src =
        "module {\n"
        "  func @f(i64) -> i64 {\n"
        "  entry:\n"
        "    %1 = alloca 8 align 8\n"
        "    %2 = const i1 1\n"
        "    condbr %2, a, b\n"
        "  a:\n"
        "    %3 = const i64 1\n"
        "    store %3, %1 align 8\n"
        "    br join\n"
        "  b:\n"
        "    br join\n"
        "  join:\n"
        "    %4 = load i64 %1 align 8\n"
        "    ret i64 %4\n"
        "  }\n"
        "}\n";
    IrModule *m = parse(src);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(verifies(m));
    CHECK(ir_promote_allocas_no_gc(m) == 0);
    CHECK(verifies(m));
    char *t = ir_module_text(m);
    CHECK(t && contains(t, "alloca 8"));
    free(t);
    ir_module_free(m);
}

static void test_dead_slot_removed(void) {
    const char *src =
        "module {\n"
        "  func @f() -> i64 {\n"
        "  entry:\n"
        "    %0 = alloca 8 align 8\n"
        "    %1 = const i64 0\n"
        "    ret i64 %1\n"
        "  }\n"
        "}\n";
    IrModule *m = parse(src);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(verifies(m));
    CHECK(ir_promote_allocas(m) == 1);
    CHECK(verifies(m));
    char *t = ir_module_text(m);
    CHECK(t && !contains(t, "alloca"));
    free(t);
    ir_module_free(m);
}

static void test_f64_slot(void) {
    const char *src =
        "module {\n"
        "  func @f(f64) -> f64 {\n"
        "  entry:\n"
        "    %1 = alloca 8 align 8\n"
        "    store %0, %1 align 8\n"
        "    %2 = load f64 %1 align 8\n"
        "    %3 = fadd f64 %2, %0\n"
        "    ret f64 %3\n"
        "  }\n"
        "}\n";
    IrModule *m = parse(src);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(verifies(m));
    CHECK(ir_promote_allocas(m) == 1);
    CHECK(verifies(m));
    char *t = ir_module_text(m);
    CHECK(t && !contains(t, "alloca") && contains(t, "fadd f64 %0, %0"));
    free(t);
    ir_module_free(m);
}

static void test_mixed_slots_one_escapes(void) {
    const char *src =
        "module {\n"
        "  global @g align 8 size 8\n"
        "  func @f(i64) -> i64 {\n"
        "  entry:\n"
        "    %1 = alloca 8 align 8\n"
        "    %2 = alloca 8 align 8\n"
        "    store %0, %1 align 8\n"
        "    store %0, %2 align 8\n"
        "    %3 = global @g\n"
        "    store %1, %3 align 8\n"
        "    %4 = load i64 %2 align 8\n"
        "    ret i64 %4\n"
        "  }\n"
        "}\n";
    IrModule *m = parse(src);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(verifies(m));
    CHECK(ir_promote_allocas_no_gc(m) == 1);
    CHECK(verifies(m));
    char *t = ir_module_text(m);
    CHECK(t && contains(t, "alloca 8"));
    CHECK(t && contains(t, "ret i64 %0"));
    free(t);
    ir_module_free(m);
}


static void test_gc_root_slot_stays(void) {
    const char *src =
        "module {\n"
        "  func @f(i64) -> i64 {\n"
        "  entry:\n"
        "    %1 = alloca 8 align 8\n"
        "    store %0, %1 align 8\n"
        "    %2 = load i64 %1 align 8\n"
        "    ret i64 %2\n"
        "  }\n"
        "}\n";
    IrModule *m = parse(src);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(ir_promote_allocas(m) == 0);
    CHECK(verifies(m));
    char *t = ir_module_text(m);
    CHECK(t && contains(t, "alloca 8"));
    free(t);
    ir_module_free(m);
}

static void test_self_phi_arm_refused(void) {
    const char *src =
        "module {\n"
        "  func @f(i64) -> void {\n"
        "  entry:\n"
        "    %1 = alloca 8 align 8\n"
        "    store %0, %1 align 8\n"
        "    br loop\n"
        "  loop:\n"
        "    %2 = load i64 %1 align 8\n"
        "    %3 = const i1 1\n"
        "    condbr %3, then, loop\n"
        "  then:\n"
        "    %4 = const i64 5\n"
        "    store %4, %1 align 8\n"
        "    br loop\n"
        "  }\n"
        "}\n";
    IrModule *m = parse(src);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(verifies(m));
    CHECK(ir_promote_allocas_no_gc(m) == 0);
    CHECK(verifies(m));
    char *t = ir_module_text(m);
    CHECK(t && contains(t, "alloca 8"));
    CHECK(t && !contains(t, "phi"));
    free(t);
    ir_module_free(m);
}

int main(void) {
    test_straight_line();
    test_diamond_phi();
    test_loop_carried();
    test_escape_stays();
    test_gep_escape_stays();
    test_mixed_types_stay();
    test_uninitialised_path_stays();
    test_dead_slot_removed();
    test_f64_slot();
    test_mixed_slots_one_escapes();
    test_gc_root_slot_stays();
    test_self_phi_arm_refused();
    if (failures) {
        fprintf(stderr, "opt_promote_tests: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("opt_promote_tests: %d checks passed\n", checks);
    return 0;
}
