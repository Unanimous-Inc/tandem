// Unit tests for compiler/opt_dce.c: dead instruction/value elimination,
// unreachable-block removal, phi-arm pruning, and the trap/effect keep rules.
// The driver is tests/ir-dce.sh.

#include "../compiler/ir.h"
#include "../compiler/ir_verify.h"
#include "../compiler/opt_dce.h"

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

static IrModule *parse_and_verify(const char *text, int line) {
    IrParseError perr;
    IrModule *m = ir_parse_module(text, &perr);
    if (!m) {
        failures++;
        fprintf(stderr, "FAIL  line %d: parse error line %d: %s\n", line,
                perr.line, perr.msg);
        return NULL;
    }
    IrVerifyError verr;
    if (!ir_verify(m, &verr)) {
        failures++;
        fprintf(stderr, "FAIL  line %d: input does not verify: %s\n", line,
                verr.msg);
        ir_module_free(m);
        return NULL;
    }
    return m;
}

static bool post_verify(const IrModule *m, int line) {
    IrVerifyError verr;
    if (!ir_verify(m, &verr)) {
        failures++;
        fprintf(stderr, "FAIL  line %d: output does not verify: %s\n", line,
                verr.msg);
        return false;
    }
    return true;
}

static char *free_text(IrModule *m) { return ir_module_text(m); }

// ---- unused arithmetic is removed transitively ---------------------------

static void test_dead_arithmetic(void) {
    IrModule *m = parse_and_verify(
        "module {\n"
        "  func @f(i64) -> i64 {\n"
        "  entry:\n"
        "    %1 = add i64 %0, %0\n"
        "    %2 = mul i64 %1, %0\n"
        "    ret i64 %0\n"
        "  }\n"
        "}\n",
        __LINE__);
    if (!m) return;
    uint32_t removed = opt_dce_module(m);
    CHECK(removed == 2);
    post_verify(m, __LINE__);
    char *text = free_text(m);
    CHECK(text && strstr(text, "%1") == NULL);
    CHECK(text && strstr(text, "%2") == NULL);
    CHECK(text && strstr(text, "add") == NULL);
    CHECK(text && strstr(text, "mul") == NULL);
    free(text);
    ir_module_free(m);
}

// ---- an unused division by a variable is kept -----------------------------

static void test_division_kept(void) {
    IrModule *m = parse_and_verify(
        "module {\n"
        "  func @div(i64, i64) -> i64 {\n"
        "  entry:\n"
        "    %2 = sdiv i64 %0, %1\n"
        "    %3 = udiv i64 %1, %0\n"
        "    %4 = srem i64 %0, %1\n"
        "    %5 = urem i64 %1, %0\n"
        "    ret i64 %0\n"
        "  }\n"
        "}\n",
        __LINE__);
    if (!m) return;
    uint32_t removed = opt_dce_module(m);
    CHECK(removed == 0);
    post_verify(m, __LINE__);
    char *text = free_text(m);
    CHECK(text && strstr(text, "sdiv i64 %0, %1") != NULL);
    CHECK(text && strstr(text, "udiv i64 %1, %0") != NULL);
    CHECK(text && strstr(text, "srem i64 %0, %1") != NULL);
    CHECK(text && strstr(text, "urem i64 %1, %0") != NULL);
    free(text);
    ir_module_free(m);
}

// ---- loads, stores and effectful calls are kept; an unused pure call goes --

static void test_effects_kept(void) {
    IrModule *m = parse_and_verify(
        "module {\n"
        "  global @g align 8 size 8\n"
        "  declare @effect(i64) -> i64\n"
        "  declare @pure(i64) -> i64\n"
        "  func @e(i64) -> i64 {\n"
        "  entry:\n"
        "    %1 = const i64 1\n"
        "    %2 = const ptr null\n"
        "    %3 = load i64 %2 align 8\n"
        "    %4 = call @effect(i64 %0) -> i64\n"
        "    %5 = call pure @pure(i64 %0) -> i64\n"
        "    store %0, %2 align 8\n"
        "    ret i64 %0\n"
        "  }\n"
        "}\n",
        __LINE__);
    if (!m) return;
    uint32_t removed = opt_dce_module(m);
    CHECK(removed == 2); // %1 const and %5 pure call
    post_verify(m, __LINE__);
    char *text = free_text(m);
    CHECK(text && strstr(text, "load i64 %2 align 8") != NULL);
    CHECK(text && strstr(text, "call @effect") != NULL);
    CHECK(text && strstr(text, "store %0, %2 align 8") != NULL);
    CHECK(text && strstr(text, "call pure @pure") == NULL);
    free(text);
    ir_module_free(m);
}

// ---- unreachable blocks after branch folding are removed ------------------

static void test_unreachable_blocks(void) {
    IrModule *m = parse_and_verify(
        "module {\n"
        "  func @g(i64) -> i64 {\n"
        "  entry:\n"
        "    br live\n"
        "  dead:\n"
        "    %1 = const i64 7\n"
        "    %2 = add i64 %1, %0\n"
        "    ret i64 %2\n"
        "  live:\n"
        "    %3 = add i64 %0, %0\n"
        "    ret i64 %3\n"
        "  }\n"
        "}\n",
        __LINE__);
    if (!m) return;
    uint32_t removed = opt_dce_func(ir_module_find_func(m, "g"));
    CHECK(removed == 3);
    post_verify(m, __LINE__);
    IrFunc *f = ir_module_find_func(m, "g");
    CHECK(f && f->nblocks == 2);
    CHECK(ir_block_find(f, "dead") == NULL);
    char *text = free_text(m);
    CHECK(text && strstr(text, "dead") == NULL);
    CHECK(text && strstr(text, "%1") == NULL);
    CHECK(text && strstr(text, "%2") == NULL);
    free(text);
    ir_module_free(m);
}

// ---- pruning a fully reachable function is a no-op ------------------------

static void test_prune_reachable_noop(void) {
    IrModule *m = parse_and_verify(
        "module {\n"
        "  func @ok(i64, i64) -> i64 {\n"
        "  entry:\n"
        "    %2 = icmp slt %0, %1\n"
        "    condbr %2, yes, no\n"
        "  yes:\n"
        "    ret i64 %0\n"
        "  no:\n"
        "    ret i64 %1\n"
        "  }\n"
        "}\n",
        __LINE__);
    if (!m) return;
    IrFunc *f = ir_module_find_func(m, "ok");
    uint32_t removed = ir_remove_unreachable_blocks(f);
    CHECK(removed == 0);
    CHECK(f && f->nblocks == 3);
    CHECK(f && f->blocks[0]->id == 0 && f->blocks[1]->id == 1 &&
          f->blocks[2]->id == 2);
    CHECK(ir_block_find(f, "yes") != NULL);
    CHECK(ir_block_find(f, "no") != NULL);
    post_verify(m, __LINE__);
    ir_module_free(m);
}

// ---- phi arms naming a removed unreachable predecessor are pruned ---------

static void test_phi_arms_pruned(void) {
    IrModule *m = parse_and_verify(
        "module {\n"
        "  func @h(i64) -> i64 {\n"
        "  entry:\n"
        "    br live\n"
        "  dead:\n"
        "    %1 = const i64 7\n"
        "    br merge\n"
        "  live:\n"
        "    br merge\n"
        "  merge:\n"
        "    %2 = phi i64 [%1, dead], [%0, live]\n"
        "    ret i64 %2\n"
        "  }\n"
        "}\n",
        __LINE__);
    if (!m) return;
    uint32_t removed = opt_dce_func(ir_module_find_func(m, "h"));
    CHECK(removed == 2);
    post_verify(m, __LINE__);
    IrFunc *f = ir_module_find_func(m, "h");
    CHECK(f && f->nblocks == 3);
    CHECK(ir_block_find(f, "dead") == NULL);
    char *text = free_text(m);
    CHECK(text && strstr(text, "phi i64 [%0, live]") != NULL);
    CHECK(text && strstr(text, "dead") == NULL);
    free(text);
    ir_module_free(m);
}

// ---- switch successors keep every case arm live ---------------------------

static void test_switch_successors_kept(void) {
    IrModule *m = parse_and_verify(
        "module {\n"
        "  func @sw(i64) -> i64 {\n"
        "  entry:\n"
        "    switch %0, def [ 0 -> zero ]\n"
        "  zero:\n"
        "    br merge\n"
        "  def:\n"
        "    br merge\n"
        "  merge:\n"
        "    %1 = phi i64 [%0, zero], [%0, def]\n"
        "    ret i64 %1\n"
        "  dead:\n"
        "    %2 = const i64 9\n"
        "    ret i64 %2\n"
        "  }\n"
        "}\n",
        __LINE__);
    if (!m) return;
    uint32_t removed = opt_dce_func(ir_module_find_func(m, "sw"));
    CHECK(removed == 2);
    post_verify(m, __LINE__);
    IrFunc *f = ir_module_find_func(m, "sw");
    CHECK(f && f->nblocks == 4);
    CHECK(ir_block_find(f, "zero") != NULL);
    CHECK(ir_block_find(f, "def") != NULL);
    CHECK(ir_block_find(f, "dead") == NULL);
    ir_module_free(m);
}

// ---- unreachable cycles are removed without spinning ----------------------

static void test_unreachable_cycle(void) {
    IrModule *m = parse_and_verify(
        "module {\n"
        "  func @cyc(i64) -> i64 {\n"
        "  entry:\n"
        "    br live\n"
        "  live:\n"
        "    ret i64 %0\n"
        "  cycle:\n"
        "    br cycle2\n"
        "  cycle2:\n"
        "    br cycle\n"
        "  }\n"
        "}\n",
        __LINE__);
    if (!m) return;
    uint32_t removed = opt_dce_func(ir_module_find_func(m, "cyc"));
    CHECK(removed == 2);
    post_verify(m, __LINE__);
    IrFunc *f = ir_module_find_func(m, "cyc");
    CHECK(f && f->nblocks == 2);
    CHECK(ir_block_find(f, "cycle") == NULL);
    CHECK(ir_block_find(f, "cycle2") == NULL);
    CHECK(f && f->blocks[0]->id == 0 && f->blocks[1]->id == 1);
    ir_module_free(m);
}

// ---- unused pure value instructions inside live blocks are removed --------

static void test_dead_values_in_live_block(void) {
    IrModule *m = parse_and_verify(
        "module {\n"
        "  func @v(ptr, i64) -> i64 {\n"
        "  entry:\n"
        "    %2 = const i64 3\n"
        "    %3 = gep %0, %2\n"
        "    %4 = icmp slt %1, %2\n"
        "    %5 = add i64 %1, %2\n"
        "    ret i64 %5\n"
        "  }\n"
        "}\n",
        __LINE__);
    if (!m) return;
    uint32_t removed = opt_dce_module(m);
    CHECK(removed == 2); // %2 gep and %3 icmp; %1 is still used by %4
    post_verify(m, __LINE__);
    char *text = free_text(m);
    CHECK(text && strstr(text, "gep") == NULL);
    CHECK(text && strstr(text, "icmp") == NULL);
    CHECK(text && strstr(text, "add i64 %1, %2") != NULL);
    free(text);
    ir_module_free(m);
}

int main(void) {
    test_dead_arithmetic();
    test_division_kept();
    test_effects_kept();
    test_unreachable_blocks();
    test_prune_reachable_noop();
    test_phi_arms_pruned();
    test_switch_successors_kept();
    test_unreachable_cycle();
    test_dead_values_in_live_block();
    if (failures) {
        fprintf(stderr, "ir_dce_tests: %d of %d checks failed\n", failures,
                checks);
        return 1;
    }
    printf("ir_dce_tests: %d checks passed\n", checks);
    return 0;
}
