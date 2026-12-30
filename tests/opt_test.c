// Unit tests for the optimization pipeline (compiler/opt.h, compiler/opt.c):
// the pass table, the -O level mapping, the canonical order, the per-pass
// switch, the pass record and its trace format. The driver is tests/opt-tests.sh.
//
// Built twice: with HOOKS defined the test supplies a strong hook for every
// pass (compiler/opt_fold.c and siblings are not in the test link) so it can
// observe the order and the switching; without HOOKS it proves the weak-hook
// path records every pass as not implemented and changes nothing.

#define _POSIX_C_SOURCE 200809L

#include "../compiler/ir.h"
#include "../compiler/ir_verify.h"
#include "../compiler/opt.h"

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
#define CHECK_STR(got, want) check(strcmp((got), (want)) == 0, (got), __LINE__)

#ifdef WITH_HOOKS

static char hook_log[256];
static int hook_calls[OPT_PASS_COUNT];
static OptPassResult hook_result[OPT_PASS_COUNT];

static OptPassResult record_hook(OptPass p, const char *name) {
    hook_calls[p]++;
    size_t len = strlen(hook_log);
    if (len && len + 1 < sizeof hook_log) {
        hook_log[len] = ',';
        hook_log[len + 1] = 0;
        len++;
    }
    strncat(hook_log, name, sizeof hook_log - len - 1);
    return hook_result[p];
}

OptPassResult opt_promote(IrModule *m) {
    (void)m;
    return record_hook(OPT_PROMOTE, "promote");
}
OptPassResult opt_fold(IrModule *m) {
    (void)m;
    return record_hook(OPT_FOLD, "fold");
}
OptPassResult opt_inline(IrModule *m) {
    (void)m;
    return record_hook(OPT_INLINE, "inline");
}
OptPassResult opt_dce(IrModule *m) {
    (void)m;
    return record_hook(OPT_DCE, "dce");
}
OptPassResult opt_bounds(IrModule *m) {
    (void)m;
    return record_hook(OPT_BOUNDS, "bounds");
}
OptPassResult opt_narrow(IrModule *m) {
    (void)m;
    return record_hook(OPT_NARROW, "narrow");
}

static void reset_hooks(void) {
    hook_log[0] = 0;
    memset(hook_calls, 0, sizeof hook_calls);
    memset(hook_result, 0, sizeof hook_result);
}

#endif /* WITH_HOOKS */

static char *capture_trace(const OptResult *r) {
    FILE *f = tmpfile();
    if (!f) return strdup("");
    opt_result_print(f, r);
    long n = ftell(f);
    if (n < 0) n = 0;
    rewind(f);
    char *buf = calloc((size_t)n + 1, 1);
    if (buf && n) {
        if (fread(buf, 1, (size_t)n, f) != (size_t)n) buf[0] = 0;
    }
    fclose(f);
    return buf ? buf : strdup("");
}

static bool has_line(const char *text, const char *want) {
    return strstr(text, want) != NULL;
}

static void test_table(void) {
    CHECK(strcmp(opt_pass_name(OPT_PROMOTE), "promote") == 0);
    CHECK(strcmp(opt_pass_name(OPT_FOLD), "fold") == 0);
    CHECK(strcmp(opt_pass_name(OPT_INLINE), "inline") == 0);
    CHECK(strcmp(opt_pass_name(OPT_DCE), "dce") == 0);
    CHECK(strcmp(opt_pass_name(OPT_BOUNDS), "bounds") == 0);
    CHECK(strcmp(opt_pass_name(OPT_NARROW), "narrow") == 0);
    CHECK(strcmp(opt_pass_file(OPT_FOLD), "opt_fold.c") == 0);
    CHECK(strcmp(opt_pass_file(OPT_NARROW), "opt_narrow.c") == 0);
    for (int p = 0; p < OPT_PASS_COUNT; p++)
        CHECK(opt_pass_from_name(opt_pass_name((OptPass)p)) == p);
    CHECK(opt_pass_from_name("bogus") == -1);
    CHECK(opt_pass_from_name(NULL) == -1);
}

static void test_levels(void) {
    CHECK(opt_level_from_flag("-O0") == OPT_LEVEL_0);
    CHECK(opt_level_from_flag("-O1") == OPT_LEVEL_1);
    CHECK(opt_level_from_flag("-O2") == OPT_LEVEL_2);
    CHECK(opt_level_from_flag("-O3") == OPT_LEVEL_3);
    CHECK(opt_level_from_flag("-Os") == OPT_LEVEL_2);
    CHECK(opt_level_from_flag(NULL) == OPT_LEVEL_3);
    CHECK(opt_level_from_flag("-Ox") == OPT_LEVEL_3);

    CHECK(opt_level_mask(OPT_LEVEL_0) == 0);
    uint32_t m1 = opt_level_mask(OPT_LEVEL_1);
    CHECK(m1 == ((1u << OPT_PROMOTE) | (1u << OPT_FOLD) | (1u << OPT_DCE)));
    uint32_t all = (1u << OPT_PASS_COUNT) - 1u;
    CHECK(opt_level_mask(OPT_LEVEL_2) == all);
    CHECK(opt_level_mask(OPT_LEVEL_3) == all);
}

#ifdef WITH_HOOKS

static void test_order_and_levels(void) {
    IrModule *m = ir_module_new();

    reset_hooks();
    OptOptions o2 = opt_options_from_level(OPT_LEVEL_2);
    OptResult r2;
    opt_pipeline_run(m, &o2, &r2);
    CHECK_STR(hook_log, "promote,fold,inline,dce,bounds,narrow");
    CHECK(r2.nran == 6 && r2.nchanged == 0);
    CHECK(r2.level == OPT_LEVEL_2);
    for (int p = 0; p < OPT_PASS_COUNT; p++) {
        CHECK(r2.rec[p].enabled);
        CHECK(r2.rec[p].implemented);
        CHECK(r2.rec[p].ran);
        CHECK(!r2.rec[p].changed);
        CHECK(hook_calls[p] == 1);
    }

    reset_hooks();
    OptOptions o1 = opt_options_from_level(OPT_LEVEL_1);
    OptResult r1;
    opt_pipeline_run(m, &o1, &r1);
    CHECK_STR(hook_log, "promote,fold,dce");
    CHECK(r1.nran == 3);
    CHECK(r1.rec[OPT_PROMOTE].enabled && r1.rec[OPT_FOLD].enabled && r1.rec[OPT_DCE].enabled);
    CHECK(!r1.rec[OPT_INLINE].enabled && !r1.rec[OPT_INLINE].ran);
    CHECK(!r1.rec[OPT_BOUNDS].enabled && !r1.rec[OPT_BOUNDS].ran);
    CHECK(!r1.rec[OPT_NARROW].enabled && !r1.rec[OPT_NARROW].ran);
    CHECK(hook_calls[OPT_INLINE] == 0 && hook_calls[OPT_BOUNDS] == 0 &&
          hook_calls[OPT_NARROW] == 0);

    reset_hooks();
    OptOptions o0 = opt_options_from_level(OPT_LEVEL_0);
    OptResult r0;
    opt_pipeline_run(m, &o0, &r0);
    CHECK_STR(hook_log, "");
    CHECK(r0.nran == 0);
    for (int p = 0; p < OPT_PASS_COUNT; p++) CHECK(!r0.rec[p].ran);

    reset_hooks();
    OptResult rd;
    opt_pipeline_run(m, NULL, &rd);
    CHECK_STR(hook_log, "promote,fold,inline,dce,bounds,narrow");

    ir_module_free(m);
}

static void test_switch_env(void) {
    IrModule *m = ir_module_new();
    OptResult r;
    OptOptions o;

    unsetenv("TANDEM_OPT_PASSES");
    reset_hooks();
    o = opt_options_from_level(OPT_LEVEL_2);
    setenv("TANDEM_OPT_PASSES", "fold", 1);
    opt_options_apply_env(&o);
    opt_pipeline_run(m, &o, &r);
    CHECK_STR(hook_log, "fold");
    CHECK(r.nran == 1 && r.rec[OPT_FOLD].ran && !r.rec[OPT_PROMOTE].ran);

    reset_hooks();
    o = opt_options_from_level(OPT_LEVEL_2);
    setenv("TANDEM_OPT_PASSES", "fold, dce\nbounds", 1);
    opt_options_apply_env(&o);
    opt_pipeline_run(m, &o, &r);
    CHECK_STR(hook_log, "fold,dce,bounds");

    reset_hooks();
    o = opt_options_from_level(OPT_LEVEL_2);
    setenv("TANDEM_OPT_PASSES", "none", 1);
    opt_options_apply_env(&o);
    opt_pipeline_run(m, &o, &r);
    CHECK_STR(hook_log, "");
    CHECK(r.nran == 0);

    reset_hooks();
    o = opt_options_from_level(OPT_LEVEL_1);
    setenv("TANDEM_OPT_PASSES", "all", 1);
    opt_options_apply_env(&o);
    opt_pipeline_run(m, &o, &r);
    CHECK_STR(hook_log, "promote,fold,dce");

    reset_hooks();
    o = opt_options_from_level(OPT_LEVEL_2);
    setenv("TANDEM_OPT_PASSES", "narrow", 1);
    opt_options_apply_env(&o);
    opt_pipeline_run(m, &o, &r);
    CHECK_STR(hook_log, "narrow");

    // An unknown token is ignored and does not drop the names beside it.
    reset_hooks();
    o = opt_options_from_level(OPT_LEVEL_2);
    setenv("TANDEM_OPT_PASSES", "fold,bogus", 1);
    opt_options_apply_env(&o);
    opt_pipeline_run(m, &o, &r);
    CHECK_STR(hook_log, "fold");

    // An empty value leaves the level's set alone.
    reset_hooks();
    o = opt_options_from_level(OPT_LEVEL_2);
    setenv("TANDEM_OPT_PASSES", "", 1);
    opt_options_apply_env(&o);
    opt_pipeline_run(m, &o, &r);
    CHECK_STR(hook_log, "promote,fold,inline,dce,bounds,narrow");

    unsetenv("TANDEM_OPT_PASSES");

    // TANDEM_OPT_TRACE: any non-empty value except "0" turns tracing on.
    o = opt_options_from_level(OPT_LEVEL_2);
    unsetenv("TANDEM_OPT_TRACE");
    opt_options_apply_env(&o);
    CHECK(!o.trace);
    setenv("TANDEM_OPT_TRACE", "0", 1);
    opt_options_apply_env(&o);
    CHECK(!o.trace);
    setenv("TANDEM_OPT_TRACE", "1", 1);
    opt_options_apply_env(&o);
    CHECK(o.trace);
    unsetenv("TANDEM_OPT_TRACE");

    ir_module_free(m);
}

static void test_record_and_trace(void) {
    IrModule *m = ir_module_new();
    reset_hooks();
    hook_result[OPT_FOLD].changed = true;
    hook_result[OPT_FOLD].edits = 3;
    hook_result[OPT_NARROW].changed = true;
    hook_result[OPT_NARROW].edits = 2;
    hook_result[OPT_BOUNDS].changed = false;
    hook_result[OPT_BOUNDS].edits = 9; // edits without a change are not counted

    OptOptions o = opt_options_from_level(OPT_LEVEL_2);
    OptResult r;
    opt_pipeline_run(m, &o, &r);
    CHECK(r.nran == 6);
    CHECK(r.nchanged == 2);
    CHECK(r.rec[OPT_FOLD].changed && r.rec[OPT_FOLD].edits == 3);
    CHECK(r.rec[OPT_NARROW].changed && r.rec[OPT_NARROW].edits == 2);
    CHECK(!r.rec[OPT_BOUNDS].changed);

    char *trace = capture_trace(&r);
    CHECK(has_line(trace, "tandem: opt -O2: pass fold ran changed=1 edits=3"));
    CHECK(has_line(trace, "tandem: opt -O2: pass promote ran changed=0 edits=0"));
    CHECK(has_line(trace,
                   "tandem: opt -O2: passes=promote,fold,inline,dce,bounds,narrow "
                   "changed=fold,narrow edits=5"));
    free(trace);

    OptOptions o0 = opt_options_from_level(OPT_LEVEL_0);
    OptResult r0;
    opt_pipeline_run(m, &o0, &r0);
    char *t0 = capture_trace(&r0);
    CHECK(has_line(t0, "tandem: opt -O0: pass fold skipped (disabled)"));
    CHECK(has_line(t0, "tandem: opt -O0: passes=none changed=none edits=0"));
    free(t0);

    OptOptions o1 = opt_options_from_level(OPT_LEVEL_1);
    OptResult r1;
    opt_pipeline_run(m, &o1, &r1);
    char *t1 = capture_trace(&r1);
    CHECK(has_line(t1, "tandem: opt -O1: pass inline skipped (disabled)"));
    char summary[128];
    opt_result_summary(&r1, summary, sizeof summary);
    CHECK_STR(summary, "promote,fold,dce");
    free(t1);

    ir_module_free(m);
}

// A module goes in and comes out byte-identical when no hook changes it, and
// still verifies.
static void test_module_untouched(void) {
    IrModule *m = ir_module_new();
    IrType ps[1] = {IR_T_I64};
    IrFunc *f = ir_module_func(m, "id", ir_sig(m, IR_T_I64, 1, ps, false), false);
    IrBlock *entry = ir_block_new(f, NULL);
    IrBuilder b;
    ir_builder_init(&b, m, f);
    ir_builder_at(&b, entry);
    IrInst *c = ir_const_int(&b, IR_T_I64, 1);
    IrInst *a = ir_bin(&b, IR_ADD, 0, c->id);
    ir_ret(&b, a->id);
    CHECK(ir_verify(m, NULL));
    char *before = ir_module_text(m);

    reset_hooks();
    OptOptions o = opt_options_from_level(OPT_LEVEL_2);
    OptResult r;
    opt_pipeline_run(m, &o, &r);
    char *after = ir_module_text(m);
    CHECK(strcmp(before, after) == 0);
    CHECK(ir_verify(m, NULL));
    CHECK(r.nchanged == 0);
    free(before);
    free(after);
    ir_module_free(m);
}

#else /* !WITH_HOOKS */

static void test_no_hooks(void) {
    IrModule *m = ir_module_new();
    OptOptions o = opt_options_from_level(OPT_LEVEL_2);
    OptResult r;
    opt_pipeline_run(m, &o, &r);
    CHECK(r.nran == 0);
    CHECK(r.nchanged == 0);
    for (int p = 0; p < OPT_PASS_COUNT; p++) {
        CHECK(r.rec[p].enabled);
        CHECK(!r.rec[p].implemented);
        CHECK(!r.rec[p].ran);
    }
    char summary[128];
    opt_result_summary(&r, summary, sizeof summary);
    CHECK_STR(summary, "none");
    char *trace = capture_trace(&r);
    CHECK(has_line(trace, "tandem: opt -O2: pass fold skipped (not implemented)"));
    CHECK(has_line(trace, "tandem: opt -O2: passes=none changed=none edits=0"));
    free(trace);
    ir_module_free(m);
}

#endif /* WITH_HOOKS */

int main(void) {
    test_table();
    test_levels();
#ifdef WITH_HOOKS
    test_order_and_levels();
    test_switch_env();
    test_record_and_trace();
    test_module_untouched();
#else
    test_no_hooks();
#endif
    if (failures) {
        fprintf(stderr, "opt_test: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("opt_test: %d checks passed\n", checks);
    return 0;
}
