// Unit tests for compiler/ir.c: the v5 typed SSA IR, its arena-backed builder,
// the canonical text printer and the parser. The driver is tests/ir-tests.sh.

#include "../compiler/ir.h"

#include <math.h>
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

static char *text_of(const IrModule *m) {
    char *t = ir_module_text(m);
    return t;
}

// ---- builder round-trip through the canonical text -----------------------

static void test_builder_golden(void) {
    IrModule *m = ir_module_new();
    uint8_t msg[5] = {0x68, 0x65, 0x6c, 0x6c, 0x6f};
    ir_module_global(m, "counter", 8, 8, false, false, NULL, 0);
    ir_module_global(m, "msg", 5, 1, true, false, msg, 5);
    IrType ep[1] = {IR_T_I64};
    ir_module_declare(m, "ext", ir_sig(m, IR_T_I64, 1, ep, false));

    IrType ap[2] = {IR_T_I64, IR_T_I64};
    IrSig *asig = ir_sig(m, IR_T_I64, 2, ap, false);
    IrFunc *f = ir_module_func(m, "adder", asig, true);
    IrBlock *entry = ir_block_new(f, NULL);
    IrBlock *yes = ir_block_new(f, "yes");
    IrBlock *no = ir_block_new(f, "no");
    CHECK(strcmp(entry->label, "entry") == 0);
    CHECK(f->nparams == 2);
    CHECK(ir_val_is_param(f, 0) && ir_val_is_param(f, 1));
    CHECK(ir_val_type(f, 0) == IR_T_I64);

    IrBuilder b;
    ir_builder_init(&b, m, f);
    CHECK(b.block == entry);
    IrInst *add = ir_bin(&b, IR_ADD, 0, 1);
    CHECK(add && add->id == 2);
    IrInst *cmp = ir_icmp(&b, IR_ICMP_SLT, add->id, 0);
    CHECK(cmp && cmp->id == 3);
    CHECK(ir_condbr(&b, cmp->id, yes, no) != NULL);
    IrBlock *succ[4];
    uint32_t ns = ir_block_succs(entry, succ, 4);
    CHECK(ns == 2 && succ[0] == yes && succ[1] == no);
    IrBlock *preds[4];
    CHECK(ir_block_preds(f, yes, preds, 4) == 1 && preds[0] == entry);
    ir_builder_at(&b, yes);
    ir_ret(&b, add->id);
    ir_builder_at(&b, no);
    ir_ret(&b, 0);

    const char *want =
        "module {\n"
        "  global @counter align 8 size 8\n"
        "  const global @msg align 1 size 5 data 104 101 108 108 111\n"
        "  declare @ext(i64) -> i64\n"
        "  func internal @adder(i64, i64) -> i64 {\n"
        "  entry:\n"
        "    %2 = add i64 %0, %1\n"
        "    %3 = icmp slt i64 %2, %0\n"
        "    condbr %3, yes, no\n"
        "  yes:\n"
        "    ret i64 %2\n"
        "  no:\n"
        "    ret i64 %0\n"
        "  }\n"
        "}\n";
    char *got = text_of(m);
    CHECK(got && strcmp(got, want) == 0);
    if (got && strcmp(got, want) != 0) fprintf(stderr, "--- got ---\n%s", got);

    IrParseError err;
    IrModule *back = ir_parse_module(got, &err);
    CHECK(back != NULL);
    if (back) {
        char *again = text_of(back);
        CHECK(again && strcmp(again, want) == 0);
        free(again);
        IrFunc *bf = ir_module_find_func(back, "adder");
        CHECK(bf && bf->nblocks == 3 && bf->nparams == 2);
        CHECK(bf && ir_val_type(bf, 2) == IR_T_I64);
        CHECK(ir_module_find_global(back, "msg")->is_const);
        ir_module_free(back);
    }
    free(got);
    ir_module_free(m);
}

// ---- every instruction family parses, prints and parses again -------------

static const char *all_ops_text =
    "module {\n"
    "  global @g align 8 size 8\n"
    "  const global @s align 1 size 5 data 104 101 108 108 111\n"
    "  extern global @ext align 8 size 8\n"
    "  declare @callee(i64, f64) -> i64\n"
    "  declare @printf(ptr, ...) -> i32\n"
    "  func @weird(i64, ptr, f64) -> i64 {\n"
    "  entry:\n"
    "    %3 = const i64 -1\n"
    "    %4 = const i8 -128\n"
    "    %5 = const ptr null\n"
    "    %6 = const f64 0x1.8p+1\n"
    "    %7 = const f64 -0x0p+0\n"
    "    %8 = const f64 inf\n"
    "    %9 = const f64 nan\n"
    "    %10 = add i64 %3, %0\n"
    "    %11 = sub i64 %10, %3\n"
    "    %12 = mul i64 %11, %3\n"
    "    %13 = sdiv i64 %12, %3\n"
    "    %14 = udiv i64 %13, %3\n"
    "    %15 = srem i64 %14, %3\n"
    "    %16 = urem i64 %15, %3\n"
    "    %17 = and i64 %16, %3\n"
    "    %18 = or i64 %17, %3\n"
    "    %19 = xor i64 %18, %3\n"
    "    %20 = shl i64 %19, %3\n"
    "    %21 = lshr i64 %20, %3\n"
    "    %22 = ashr i64 %21, %3\n"
    "    %23 = neg i64 %22\n"
    "    %24 = fadd f64 %2, %6\n"
    "    %25 = fsub f64 %24, %6\n"
    "    %26 = fmul f64 %25, %6\n"
    "    %27 = fdiv f64 %26, %6\n"
    "    %28 = frem f64 %27, %6\n"
    "    %29 = fneg f64 %28\n"
    "    %30 = fcmp olt %29, %2\n"
    "    %31 = fcmp uno %29, %2\n"
    "    %32 = icmp eq %23, %0\n"
    "    %33 = trunc %23 to i32\n"
    "    %34 = zext %33 to i64\n"
    "    %35 = sext %33 to i64\n"
    "    %36 = sitofp %35 to f64\n"
    "    %37 = uitofp %34 to f64\n"
    "    %38 = fptosi %36 to i64\n"
    "    %39 = fptoui %37 to i64\n"
    "    %40 = bitcast %36 to i64\n"
    "    %41 = inttoptr %40\n"
    "    %42 = ptrtoint %41\n"
    "    %43 = alloca 16 align 8\n"
    "    %44 = gep %43, %3\n"
    "    %45 = load i64 %44 align 8\n"
    "    %46 = load i8 %5 align 1\n"
    "    %47 = global @g\n"
    "    store %45, %44 align 8\n"
    "    memcpy %43, %44, %3 align 8\n"
    "    memset %43, %46, %3 align 8\n"
    "    %48 = call @callee(i64 %45, f64 %36) -> i64\n"
    "    %49 = call pure @callee(i64 %48, f64 %36) -> i64\n"
    "    %50 = calli safepoint %41(i64 %49, f64 %36) -> i64\n"
    "    call @printf(ptr %5 | i64 %50, f64 %36) -> i32\n"
    "    %51 = call tail @callee(i64 %50, f64 %36) -> i64\n"
    "    condbr %32, next, done\n"
    "  next:\n"
    "    %52 = phi i64 [%51, entry], [%53, next]\n"
    "    %53 = add i64 %52, %3\n"
    "    switch %53, done [ 0 -> done, 1 -> next ]\n"
    "  done:\n"
    "    ret i64 %53\n"
    "  }\n"
    "}\n";

static void test_roundtrip_all_ops(void) {
    IrParseError err;
    IrModule *m = ir_parse_module(all_ops_text, &err);
    if (!m) {
        fprintf(stderr, "parse failed line %d col %d: %s\n", err.line, err.col,
                err.msg);
        CHECK(m != NULL);
        return;
    }
    char *t1 = text_of(m);
    CHECK(t1 && strcmp(t1, all_ops_text) == 0);
    if (t1 && strcmp(t1, all_ops_text) != 0) fprintf(stderr, "--- got ---\n%s", t1);

    IrModule *m2 = ir_parse_module(t1, &err);
    CHECK(m2 != NULL);
    if (m2) {
        char *t2 = text_of(m2);
        CHECK(t2 && strcmp(t2, t1) == 0);
        IrFunc *f = ir_module_find_func(m2, "weird");
        CHECK(f && f->nblocks == 3 && f->nvalues == 54);
        CHECK(ir_val_type(f, 6) == IR_T_F64);
        CHECK(ir_val_type(f, 41) == IR_T_PTR);
        CHECK(ir_val_type(f, 30) == IR_T_I1);
        IrInst *sw = f->blocks[1]->last;
        CHECK(sw && sw->op == IR_SWITCH && sw->u.sw.ncases == 2);
        CHECK(sw && sw->u.sw.cases[0].key == 0 && sw->u.sw.cases[0].dest == f->blocks[2]);
        IrInst *tail = f->blocks[0]->last->prev;
        CHECK(tail && tail->op == IR_CALL && (tail->u.call.flags & IR_CALL_TAIL));
        bool saw_calli = false;
        for (IrInst *i = f->blocks[0]->first; i; i = i->next)
            if (i->op == IR_CALLI && (i->u.call.flags & IR_CALL_SAFEPOINT))
                saw_calli = true;
        CHECK(saw_calli);
        free(t2);
        ir_module_free(m2);
    }
    free(t1);
    ir_module_free(m);
}

// ---- builder helpers ------------------------------------------------------

static void test_builder_helpers(void) {
    IrModule *m = ir_module_new();
    IrType ps[2] = {IR_T_I64, IR_T_I64};
    IrFunc *f = ir_module_func(m, "f", ir_sig(m, IR_T_I64, 2, ps, false), false);
    IrBlock *entry = ir_block_new(f, NULL);
    IrBlock *then = ir_block_new(f, "then");
    IrBlock *other = ir_block_new(f, "other");
    IrBlock *join = ir_block_new(f, "join");

    IrBuilder b;
    ir_builder_init(&b, m, f);
    IrInst *c = ir_const_f64(&b, NAN);
    CHECK(c->type == IR_T_F64);
    CHECK(c->u.c.f != c->u.c.f); // canonical NaN
    IrInst *ci = ir_const_int(&b, IR_T_I8, 255);
    CHECK(ci->u.c.i == 255);
    IrInst *cb = ir_const_bool(&b, true);
    CHECK(cb->type == IR_T_I1 && cb->u.c.i == 1);
    IrInst *cn = ir_const_null(&b);
    CHECK(cn->type == IR_T_PTR && cn->u.c.is_null);

    IrInst *gep = ir_gep_const(&b, cn->id, 16);
    CHECK(gep && gep->op == IR_GEP);
    const IrInst *off = ir_val_def(f, gep->u.gep.off);
    CHECK(off && off->op == IR_CONST && off->u.c.i == 16);
    bool is_int = ir_icmp(&b, IR_ICMP_SLT, 0, 1) != NULL;
    CHECK(is_int);
    ir_condbr(&b, cb->id, then, other);
    ir_builder_at(&b, then);
    IrInst *n = ir_bin(&b, IR_ADD, 0, 1);
    CHECK(n && n->id == f->nvalues - 1);
    // A phi emitted after a non-phi still goes to the top of the block.
    IrInst *phi = ir_phi(&b, IR_T_I64);
    CHECK(phi && then->first == phi);
    ir_phi_add(phi, 0, entry);
    ir_phi_add(phi, 1, then);
    CHECK(phi->u.phi.narms == 2 && phi->u.phi.arms[1].block == then);

    IrCase cs[2] = {{7, other}, {9, join}};
    ir_builder_at(&b, other);
    ir_switch(&b, 0, join, cs, 2);
    IrBlock *succ[8];
    CHECK(ir_block_succs(other, succ, 8) == 2 && succ[0] == join && succ[1] == other);
    ir_builder_at(&b, join);
    ir_ret(&b, 0);
    ir_builder_at(&b, then);
    // insert before an existing instruction
    IrInst *before = n;
    ir_builder_before(&b, before);
    IrInst *z = ir_bin(&b, IR_SUB, 1, 0);
    CHECK(z && z->next == before && before->prev == z);

    // operand queries and replacement
    IrVal ops[8];
    CHECK(ir_inst_operands(n, ops, 8) == 2 && ops[0] == 0 && ops[1] == 1);
    CHECK(ir_inst_replace_operand(n, 1, 5) == 1);
    CHECK(n->u.bin.b == 5);
    CHECK(ir_inst_replace_operand(phi, 1, 2) == 1);
    CHECK(phi->u.phi.arms[1].val == 2);

    // removing a linked instruction
    uint32_t before_n = then->ninst;
    ir_inst_remove(z);
    CHECK(then->ninst == before_n - 1 && then->first == phi);

    // arena growth across chunks
    ir_builder_at(&b, join);
    IrInst *last = NULL;
    for (int i = 0; i < 4000; i++) last = ir_const_int(&b, IR_T_I64, i);
    CHECK(last && last->type == IR_T_I64 && last->u.c.i == 3999);
    CHECK(last->id >= 4000);
    CHECK(ir_val_type(f, last->id) == IR_T_I64);
    CHECK(ir_val_def(f, last->id) == last);

    char *txt = text_of(m);
    IrParseError perr;
    IrModule *m2 = ir_parse_module(txt, &perr);
    CHECK(m2 != NULL);
    if (m2) ir_module_free(m2);
    free(txt);
    ir_module_free(m);
}

static void test_parse_errors(void) {
    IrParseError err;
    CHECK(ir_parse_module("module { func @f( -> void {} }", &err) == NULL);
    CHECK(err.msg[0] != 0);
    CHECK(ir_parse_module("module { func @f() -> void { entry: frobnicate } }", &err) == NULL);
    CHECK(strstr(err.msg, "frobnicate") != NULL);
    CHECK(ir_parse_module(
              "module { func @f() -> void { entry: %0 = const i64 1\n %0 = const i64 2\n ret void } }",
              &err) == NULL);
    CHECK(ir_parse_module(
              "module { func @f() -> void { entry: br nowhere } }",
              &err) == NULL);
    // A forward reference parses; the verifier is what refuses it.
    IrModule *fwd = ir_parse_module(
        "module { func @f() -> void { entry: ret i64 %0 } }", &err);
    CHECK(fwd != NULL);
    if (fwd) ir_module_free(fwd);
    // Comments are accepted.
    IrModule *m = ir_parse_module(
        "module { ; hi\n func @f() -> void { entry: ; empty\n ret void } }", &err);
    CHECK(m != NULL);
    if (m) ir_module_free(m);
}

int main(void) {
    test_builder_golden();
    test_roundtrip_all_ops();
    test_builder_helpers();
    test_parse_errors();
    if (failures) {
        fprintf(stderr, "ir_tests: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("ir_tests: %d checks passed\n", checks);
    return 0;
}
