// Unit tests for compiler/opt_bounds.c: bounds-check elision over the own IR.
// The driver is tests/opt-bounds-tests.sh.

#include "../compiler/opt_bounds.h"
#include "../compiler/ir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
static int checks = 0;

static void check(int ok, const char *what) {
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "FAIL  %s\n", what);
    }
}

static void expect_text(const char *name, const char *ir, int want_removed,
                        const char *want_in, const char *want_out) {
    IrParseError err;
    IrModule *m = ir_parse_module(ir, &err);
    if (!m) {
        failures++;
        fprintf(stderr, "FAIL  %s: parse: %s\n", name, err.msg);
        return;
    }
    int removed = opt_bounds_run(m);
    char *text = ir_module_text(m);
    char label[160];
    snprintf(label, sizeof label, "%s: removed %d (want %d)", name, removed, want_removed);
    check(removed == want_removed, label);
    if (want_in) {
        snprintf(label, sizeof label, "%s: output contains %s", name, want_in);
        check(strstr(text, want_in) != NULL, label);
    }
    if (want_out) {
        snprintf(label, sizeof label, "%s: output omits %s", name, want_out);
        check(strstr(text, want_out) == NULL, label);
    }
    free(text);
    ir_module_free(m);
}

// A std-tier loop body shape: globals for the string and the counter, a
// length-guarded `while` and a charCodeAt access inside.
static const char *loop_charcode =
    "module {\n"
    "  const global @.Lc0 align 1 size 7 data 108 101 110 103 116 104 0\n"
    "  const global @.Lstr align 8 size 40 data 1 0 0 0 40 0 0 0 6 0 0 0 0 0 0 64 0 0 0 0 0 0 0 0 6 0 0 0 0 0 0 0 97 98 99 100 101 102 0 0\n"
    "  global @g_s align 8 size 8\n"
    "  global @g_i align 8 size 8\n"
    "  func @main() -> i64 {\n"
    "  entry:\n"
    "    %2 = global @g_s\n"
    "    %3 = global @.Lstr\n"
    "    %4 = ptrtoint %3\n"
    "    %5 = const i64 9221683186994511872\n"
    "    %6 = or i64 %4, %5\n"
    "    store %6, %2 align 8\n"
    "    %7 = global @g_i\n"
    "    %8 = const i64 0\n"
    "    store %8, %7 align 8\n"
    "    br loop\n"
    "  loop:\n"
    "    %9 = load i64 %7 align 8\n"
    "    %10 = load i64 %2 align 8\n"
    "    %11 = global @.Lc0\n"
    "    %12 = const i32 1\n"
    "    %13 = const i32 1\n"
    "    %14 = call @tandem_member_get(i64 %10, ptr %11, i32 %12, i32 %13) -> i64\n"
    "    %15 = const i32 1\n"
    "    %16 = const i32 1\n"
    "    %17 = call @tandem_lt(i64 %9, i64 %14, i32 %15, i32 %16) -> i64\n"
    "    %18 = call @tandem_truthy(i64 %17) -> i1\n"
    "    condbr %18, body, done\n"
    "  body:\n"
    "    %19 = load i64 %2 align 8\n"
    "    %20 = load i64 %7 align 8\n"
    "    %21 = alloca 8 align 8\n"
    "    %22 = const i64 0\n"
    "    %23 = gep %21, %22\n"
    "    store %20, %23 align 8\n"
    "    %24 = const i32 1\n"
    "    %25 = const i32 1\n"
    "    %30 = const i32 11\n"
    "    %31 = const i32 1\n"
    "    %32 = call @tandem_method_call(i32 %30, i64 %19, i32 %31, ptr %21, i32 %24, i32 %25) -> i64\n"
    "    br latch\n"
    "  latch:\n"
    "    %33 = load i64 %7 align 8\n"
    "    %34 = const i64 4607182418800017408\n"
    "    %35 = const i32 1\n"
    "    %36 = const i32 1\n"
    "    %37 = call @tandem_add(i64 %33, i64 %34, i32 %35, i32 %36) -> i64\n"
    "    store %37, %7 align 8\n"
    "    br loop\n"
    "  done:\n"
    "    %38 = const i64 0\n"
    "    ret i64 %38\n"
    "  }\n"
    "  declare @tandem_member_get(i64, ptr, i32, i32) -> i64\n"
    "  declare @tandem_lt(i64, i64, i32, i32) -> i64\n"
    "  declare @tandem_truthy(i64) -> i1\n"
    "  declare @tandem_method_call(i32, i64, i32, ptr, i32, i32) -> i64\n"
    "  declare @tandem_add(i64, i64, i32, i32) -> i64\n"
    "}\n";

// Same loop, with the access written through tandem_index_get.
static const char *loop_index =
    "module {\n"
    "  const global @.Lc0 align 1 size 7 data 108 101 110 103 116 104 0\n"
    "  global @g_a align 8 size 8\n"
    "  global @g_i align 8 size 8\n"
    "  func @main() -> i64 {\n"
    "  entry:\n"
    "    %2 = global @g_a\n"
    "    %7 = global @g_i\n"
    "    %8 = const i64 0\n"
    "    store %8, %7 align 8\n"
    "    br loop\n"
    "  loop:\n"
    "    %9 = load i64 %7 align 8\n"
    "    %10 = load i64 %2 align 8\n"
    "    %11 = global @.Lc0\n"
    "    %12 = const i32 1\n"
    "    %13 = const i32 1\n"
    "    %14 = call @tandem_member_get(i64 %10, ptr %11, i32 %12, i32 %13) -> i64\n"
    "    %15 = const i32 1\n"
    "    %16 = const i32 1\n"
    "    %17 = call @tandem_lt(i64 %9, i64 %14, i32 %15, i32 %16) -> i64\n"
    "    %18 = call @tandem_truthy(i64 %17) -> i1\n"
    "    condbr %18, body, done\n"
    "  body:\n"
    "    %19 = load i64 %2 align 8\n"
    "    %20 = load i64 %7 align 8\n"
    "    %24 = const i32 1\n"
    "    %25 = const i32 1\n"
    "    %32 = call @tandem_index_get(i64 %19, i64 %20, i32 %24, i32 %25) -> i64\n"
    "    br latch\n"
    "  latch:\n"
    "    %33 = load i64 %7 align 8\n"
    "    %34 = const i64 4607182418800017408\n"
    "    %35 = const i32 1\n"
    "    %36 = const i32 1\n"
    "    %37 = call @tandem_add(i64 %33, i64 %34, i32 %35, i32 %36) -> i64\n"
    "    store %37, %7 align 8\n"
    "    br loop\n"
    "  done:\n"
    "    %38 = const i64 0\n"
    "    ret i64 %38\n"
    "  }\n"
    "  declare @tandem_member_get(i64, ptr, i32, i32) -> i64\n"
    "  declare @tandem_lt(i64, i64, i32, i32) -> i64\n"
    "  declare @tandem_truthy(i64) -> i1\n"
    "  declare @tandem_index_get(i64, i64, i32, i32) -> i64\n"
    "  declare @tandem_add(i64, i64, i32, i32) -> i64\n"
    "}\n";

// The same array loop with the counter written in its body. That store breaks
// the guard's value, so the checked call must stay.
static const char *loop_index_stored =
    "module {\n"
    "  const global @.Lc0 align 1 size 7 data 108 101 110 103 116 104 0\n"
    "  global @g_a align 8 size 8\n"
    "  global @g_i align 8 size 8\n"
    "  func @main() -> i64 {\n"
    "  entry:\n"
    "    %2 = global @g_a\n"
    "    %7 = global @g_i\n"
    "    %8 = const i64 0\n"
    "    store %8, %7 align 8\n"
    "    br loop\n"
    "  loop:\n"
    "    %9 = load i64 %7 align 8\n"
    "    %10 = load i64 %2 align 8\n"
    "    %11 = global @.Lc0\n"
    "    %12 = const i32 1\n"
    "    %13 = const i32 1\n"
    "    %14 = call @tandem_member_get(i64 %10, ptr %11, i32 %12, i32 %13) -> i64\n"
    "    %15 = const i32 1\n"
    "    %16 = const i32 1\n"
    "    %17 = call @tandem_lt(i64 %9, i64 %14, i32 %15, i32 %16) -> i64\n"
    "    %18 = call @tandem_truthy(i64 %17) -> i1\n"
    "    condbr %18, body, done\n"
    "  body:\n"
    "    %19 = load i64 %2 align 8\n"
    "    %21 = const i64 0\n"
    "    store %21, %7 align 8\n"
    "    %20 = load i64 %7 align 8\n"
    "    %24 = const i32 1\n"
    "    %25 = const i32 1\n"
    "    %32 = call @tandem_index_get(i64 %19, i64 %20, i32 %24, i32 %25) -> i64\n"
    "    br latch\n"
    "  latch:\n"
    "    %33 = load i64 %7 align 8\n"
    "    %34 = const i64 4607182418800017408\n"
    "    %35 = const i32 1\n"
    "    %36 = const i32 1\n"
    "    %37 = call @tandem_add(i64 %33, i64 %34, i32 %35, i32 %36) -> i64\n"
    "    store %37, %7 align 8\n"
    "    br loop\n"
    "  done:\n"
    "    %38 = const i64 0\n"
    "    ret i64 %38\n"
    "  }\n"
    "  declare @tandem_member_get(i64, ptr, i32, i32) -> i64\n"
    "  declare @tandem_lt(i64, i64, i32, i32) -> i64\n"
    "  declare @tandem_truthy(i64) -> i1\n"
    "  declare @tandem_index_get(i64, i64, i32, i32) -> i64\n"
    "  declare @tandem_add(i64, i64, i32, i32) -> i64\n"
    "}\n";

// Same array loop, with an array mutator between the guard and the access.
static const char *loop_index_mutated =
    "module {\n"
    "  const global @.Lc0 align 1 size 7 data 108 101 110 103 116 104 0\n"
    "  global @g_a align 8 size 8\n"
    "  global @g_i align 8 size 8\n"
    "  func @main() -> i64 {\n"
    "  entry:\n"
    "    %2 = global @g_a\n"
    "    %7 = global @g_i\n"
    "    %8 = const i64 0\n"
    "    store %8, %7 align 8\n"
    "    br loop\n"
    "  loop:\n"
    "    %9 = load i64 %7 align 8\n"
    "    %10 = load i64 %2 align 8\n"
    "    %11 = global @.Lc0\n"
    "    %12 = const i32 1\n"
    "    %13 = const i32 1\n"
    "    %14 = call @tandem_member_get(i64 %10, ptr %11, i32 %12, i32 %13) -> i64\n"
    "    %15 = const i32 1\n"
    "    %16 = const i32 1\n"
    "    %17 = call @tandem_lt(i64 %9, i64 %14, i32 %15, i32 %16) -> i64\n"
    "    %18 = call @tandem_truthy(i64 %17) -> i1\n"
    "    condbr %18, body, done\n"
    "  body:\n"
    "    %19 = load i64 %2 align 8\n"
    "    %20 = load i64 %7 align 8\n"
    "    %23 = const i64 0\n"
    "    call @tandem_array_push(i64 %19, i64 %23) -> void\n"
    "    %24 = const i32 1\n"
    "    %25 = const i32 1\n"
    "    %32 = call @tandem_index_get(i64 %19, i64 %20, i32 %24, i32 %25) -> i64\n"
    "    br latch\n"
    "  latch:\n"
    "    %33 = load i64 %7 align 8\n"
    "    %34 = const i64 4607182418800017408\n"
    "    %35 = const i32 1\n"
    "    %36 = const i32 1\n"
    "    %37 = call @tandem_add(i64 %33, i64 %34, i32 %35, i32 %36) -> i64\n"
    "    store %37, %7 align 8\n"
    "    br loop\n"
    "  done:\n"
    "    %38 = const i64 0\n"
    "    ret i64 %38\n"
    "  }\n"
    "  declare @tandem_member_get(i64, ptr, i32, i32) -> i64\n"
    "  declare @tandem_lt(i64, i64, i32, i32) -> i64\n"
    "  declare @tandem_truthy(i64) -> i1\n"
    "  declare @tandem_index_get(i64, i64, i32, i32) -> i64\n"
    "  declare @tandem_array_push(i64, i64) -> void\n"
    "  declare @tandem_add(i64, i64, i32, i32) -> i64\n"
    "}\n";

// A constant index into a string literal (header length 6).
static const char *const_index =
    "module {\n"
    "  const global @.Lstr align 8 size 40 data 1 0 0 0 40 0 0 0 6 0 0 0 0 0 0 64 0 0 0 0 0 0 0 0 6 0 0 0 0 0 0 0 97 98 99 100 101 102 0 0\n"
    "  func @main() -> i64 {\n"
    "  entry:\n"
    "    %2 = global @.Lstr\n"
    "    %3 = ptrtoint %2\n"
    "    %4 = const i64 9221683186994511872\n"
    "    %5 = or i64 %3, %4\n"
    "    %6 = alloca 8 align 8\n"
    "    %7 = const i64 0\n"
    "    %8 = const i64 4607182418800017408\n"
    "    %9 = gep %6, %7\n"
    "    store %7, %9 align 8\n"
    "    %10 = const i32 11\n"
    "    %11 = const i32 1\n"
    "    %12 = const i32 1\n"
    "    %13 = const i32 1\n"
    "    %14 = call @tandem_method_call(i32 %10, i64 %5, i32 %11, ptr %6, i32 %12, i32 %13) -> i64\n"
    "    ret i64 %14\n"
    "  }\n"
    "  declare @tandem_method_call(i32, i64, i32, ptr, i32, i32) -> i64\n"
    "}\n";

// The same literal with index 7, past its six-byte length.
static const char *const_index_oob =
    "module {\n"
    "  const global @.Lstr align 8 size 40 data 1 0 0 0 40 0 0 0 6 0 0 0 0 0 0 64 0 0 0 0 0 0 0 0 6 0 0 0 0 0 0 0 97 98 99 100 101 102 0 0\n"
    "  func @main() -> i64 {\n"
    "  entry:\n"
    "    %2 = global @.Lstr\n"
    "    %3 = ptrtoint %2\n"
    "    %4 = const i64 9221683186994511872\n"
    "    %5 = or i64 %3, %4\n"
    "    %6 = alloca 8 align 8\n"
    "    %7 = const i64 0\n"
    "    %8 = const i64 4619567317775286272\n"
    "    %9 = gep %6, %7\n"
    "    store %8, %9 align 8\n"
    "    %10 = const i32 11\n"
    "    %11 = const i32 1\n"
    "    %12 = const i32 1\n"
    "    %13 = const i32 1\n"
    "    %14 = call @tandem_method_call(i32 %10, i64 %5, i32 %11, ptr %6, i32 %12, i32 %13) -> i64\n"
    "    ret i64 %14\n"
    "  }\n"
    "  declare @tandem_method_call(i32, i64, i32, ptr, i32, i32) -> i64\n"
    "}\n";

// A dominating length check (`if (i < a.length)`) with the index never
// modified.
static const char *dominating_check =
    "module {\n"
    "  const global @.Lc0 align 1 size 7 data 108 101 110 103 116 104 0\n"
    "  global @g_a align 8 size 8\n"
    "  global @g_i align 8 size 8\n"
    "  func @main() -> i64 {\n"
    "  entry:\n"
    "    %2 = global @g_a\n"
    "    %7 = global @g_i\n"
    "    %8 = const i64 0\n"
    "    store %8, %7 align 8\n"
    "    %9 = load i64 %7 align 8\n"
    "    %10 = load i64 %2 align 8\n"
    "    %11 = global @.Lc0\n"
    "    %12 = const i32 1\n"
    "    %13 = const i32 1\n"
    "    %14 = call @tandem_member_get(i64 %10, ptr %11, i32 %12, i32 %13) -> i64\n"
    "    %15 = const i32 1\n"
    "    %16 = const i32 1\n"
    "    %17 = call @tandem_lt(i64 %9, i64 %14, i32 %15, i32 %16) -> i64\n"
    "    %18 = call @tandem_truthy(i64 %17) -> i1\n"
    "    condbr %18, body, done\n"
    "  body:\n"
    "    %19 = load i64 %2 align 8\n"
    "    %20 = load i64 %7 align 8\n"
    "    %24 = const i32 1\n"
    "    %25 = const i32 1\n"
    "    %32 = call @tandem_index_get(i64 %19, i64 %20, i32 %24, i32 %25) -> i64\n"
    "    ret i64 %32\n"
    "  done:\n"
    "    %38 = const i64 0\n"
    "    ret i64 %38\n"
    "  }\n"
    "  declare @tandem_member_get(i64, ptr, i32, i32) -> i64\n"
    "  declare @tandem_lt(i64, i64, i32, i32) -> i64\n"
    "  declare @tandem_truthy(i64) -> i1\n"
    "  declare @tandem_index_get(i64, i64, i32, i32) -> i64\n"
    "}\n";

// A promoted loop counter: the same shape as loop_index after local promotion
// turns the alloca into a phi.
static const char *loop_index_phi =
    "module {\n"
    "  const global @.Lc0 align 1 size 7 data 108 101 110 103 116 104 0\n"
    "  global @g_a align 8 size 8\n"
    "  func @main() -> i64 {\n"
    "  entry:\n"
    "    %2 = global @g_a\n"
    "    %8 = const i64 0\n"
    "    br loop\n"
    "  loop:\n"
    "    %4 = phi i64 [%8, entry], [%37, latch]\n"
    "    %10 = load i64 %2 align 8\n"
    "    %11 = global @.Lc0\n"
    "    %12 = const i32 1\n"
    "    %13 = const i32 1\n"
    "    %14 = call @tandem_member_get(i64 %10, ptr %11, i32 %12, i32 %13) -> i64\n"
    "    %15 = const i32 1\n"
    "    %16 = const i32 1\n"
    "    %17 = call @tandem_lt(i64 %4, i64 %14, i32 %15, i32 %16) -> i64\n"
    "    %18 = call @tandem_truthy(i64 %17) -> i1\n"
    "    condbr %18, body, done\n"
    "  body:\n"
    "    %19 = load i64 %2 align 8\n"
    "    %24 = const i32 1\n"
    "    %25 = const i32 1\n"
    "    %32 = call @tandem_index_get(i64 %19, i64 %4, i32 %24, i32 %25) -> i64\n"
    "    br latch\n"
    "  latch:\n"
    "    %34 = const i64 4607182418800017408\n"
    "    %35 = const i32 1\n"
    "    %36 = const i32 1\n"
    "    %37 = call @tandem_add(i64 %4, i64 %34, i32 %35, i32 %36) -> i64\n"
    "    br loop\n"
    "  done:\n"
    "    %38 = const i64 0\n"
    "    ret i64 %38\n"
    "  }\n"
    "  declare @tandem_member_get(i64, ptr, i32, i32) -> i64\n"
    "  declare @tandem_lt(i64, i64, i32, i32) -> i64\n"
    "  declare @tandem_truthy(i64) -> i1\n"
    "  declare @tandem_index_get(i64, i64, i32, i32) -> i64\n"
    "  declare @tandem_add(i64, i64, i32, i32) -> i64\n"
    "}\n";


// A wide switch gives the join block more than 64 predecessors. Dominance
// tracking must size its predecessor and successor lists for the actual
// counts instead of overflowing a fixed 64-entry stack array.
static void check_many_predecessors(void) {
    const int n = 70;
    size_t cap = 4096 + (size_t)n * 96;
    char *ir = (char *)calloc(1, cap);
    size_t off = 0;
    off += (size_t)snprintf(ir + off, cap - off,
        "module {\n"
        "  func @main() -> i64 {\n"
        "  entry:\n"
        "    %%0 = const i64 0\n"
        "    switch %%0, join [");
    for (int i = 0; i < n; i++)
        off += (size_t)snprintf(ir + off, cap - off, "%s %d -> case%d", i ? "," : "", i, i);
    off += (size_t)snprintf(ir + off, cap - off, " ]\n");
    for (int i = 0; i < n; i++)
        off += (size_t)snprintf(ir + off, cap - off, "  case%d:\n    br join\n", i);
    off += (size_t)snprintf(ir + off, cap - off,
        "  join:\n"
        "    %%1 = const i64 0\n"
        "    ret i64 %%1\n"
        "  }\n"
        "}\n");
    expect_text("many predecessors", ir, 0, "switch %0, join", NULL);
    free(ir);
}

int main(void) {
    expect_text("loop charCodeAt", loop_charcode, 1,
                "call @tandem_str_charcode_inbounds(", "call @tandem_method_call(");
    expect_text("loop array index", loop_index, 1,
                "call @tandem_index_get_inbounds(", "call @tandem_index_get(");
    expect_text("stored counter keeps the check", loop_index_stored, 0,
                "call @tandem_index_get(", "call @tandem_index_get_inbounds(");
    expect_text("mutated array keeps the check", loop_index_mutated, 0,
                "call @tandem_index_get(", "call @tandem_index_get_inbounds(");
    expect_text("constant index in literal", const_index, 1,
                "call @tandem_str_charcode_inbounds", "call @tandem_method_call");
    expect_text("constant index past literal length", const_index_oob, 0,
                "call @tandem_method_call(", "call @tandem_str_charcode_inbounds(");
    expect_text("dominating length check", dominating_check, 1,
                "call @tandem_index_get_inbounds(", "call @tandem_index_get(");
    expect_text("promoted phi counter", loop_index_phi, 1,
                "call @tandem_index_get_inbounds(", "call @tandem_index_get(");
    check_many_predecessors();
    if (failures) {
        fprintf(stderr, "opt_bounds_tests: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("opt_bounds_tests: %d checks passed\n", checks);
    return 0;
}
