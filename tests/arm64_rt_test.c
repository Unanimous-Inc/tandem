// arm64 runtime call table and lowering: C runtime write/exit, printf-style
// variadic prototype, and Tandem runtime entry points.

#include "../compiler/arm64_gen.h"
#include "../compiler/arm64_rt.h"
#include "../compiler/ir.h"

#include <stdio.h>
#include <string.h>

static int checks;
static int failures;

static void check(bool ok, const char *what, int line) {
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "arm64_rt_tests: line %d: %s\n", line, what);
    }
}

#define CHECK(c) check((c), #c, __LINE__)

static IrModule *parse(const char *src) {
    IrParseError err;
    IrModule *m = ir_parse_module(src, &err);
    if (!m)
        fprintf(stderr, "arm64_rt_tests: parse failed at %d:%d: %s\n", err.line,
                err.col, err.msg);
    return m;
}

static void words_eq(const char *name, const Arm64Code *code,
                     const uint32_t *want, size_t nwant) {
    if (code->nwords != nwant) {
        failures++;
        checks++;
        fprintf(stderr, "arm64_rt_tests: %s emitted %zu words, want %zu\n", name,
                code->nwords, nwant);
        return;
    }
    for (size_t i = 0; i < nwant; i++) {
        checks++;
        if (code->words[i] != want[i]) {
            failures++;
            fprintf(stderr, "arm64_rt_tests: %s word %zu got 0x%08x, want 0x%08x\n",
                    name, i, code->words[i], want[i]);
        }
    }
}

static void test_runtime_table(void) {
    CHECK(arm64_rt_find("write") != NULL);
    CHECK(arm64_rt_find("exit") != NULL);
    CHECK(arm64_rt_find("printf") != NULL);
    CHECK(arm64_rt_find("tandem_add") != NULL);
    CHECK(arm64_rt_find("tandem_init") != NULL);
    CHECK(arm64_rt_find("tandem_cabi_boot") != NULL);
    CHECK(arm64_rt_find("tandem_unknown") == NULL);
    CHECK(arm64_rt_is_runtime("write"));
    CHECK(arm64_rt_is_runtime("tandem_str_new"));
    CHECK(!arm64_rt_is_runtime("helper"));

    const Arm64RtSig *w = arm64_rt_find("write");
    CHECK(w && w->ret == IR_T_I64 && w->nparams == 3 && !w->variadic);
    CHECK(w && w->params[0] == IR_T_I32 && w->params[1] == IR_T_PTR &&
          w->params[2] == IR_T_I64);
    const Arm64RtSig *p = arm64_rt_find("printf");
    CHECK(p && p->ret == IR_T_I32 && p->nparams == 1 && p->variadic);
    const Arm64RtSig *td = arm64_rt_find("tandem_add");
    CHECK(td && td->ret == IR_T_I64 && td->nparams == 4 && !td->variadic);

    IrModule *m = ir_module_new();
    IrType write_params[] = {IR_T_I32, IR_T_PTR, IR_T_I64};
    IrSig *ws = ir_sig(m, IR_T_I64, 3, write_params, false);
    char err[160] = {0};
    CHECK(arm64_rt_validate("write", ws, err, sizeof err));
    CHECK(err[0] == '\0');
    IrType wrong_params[] = {IR_T_I32, IR_T_PTR};
    IrSig *bad = ir_sig(m, IR_T_I64, 2, wrong_params, false);
    CHECK(!arm64_rt_validate("write", bad, err, sizeof err));
    CHECK(strstr(err, "takes 3 parameters") != NULL);
    IrType fmt_params[] = {IR_T_PTR};
    IrSig *ps = ir_sig(m, IR_T_I32, 1, fmt_params, true);
    err[0] = '\0';
    CHECK(arm64_rt_validate("printf", ps, err, sizeof err));
    IrSig *notvar = ir_sig(m, IR_T_I32, 1, fmt_params, false);
    CHECK(!arm64_rt_validate("printf", notvar, err, sizeof err));
    CHECK(strstr(err, "variadic") != NULL);
    ir_module_free(m);
}

static void test_runtime_calls(void) {
    IrModule *m = parse(
        "module {\n"
        "  extern global @errno align 8 size 8\n"
        "  declare @write(i32, ptr, i64) -> i64\n"
        "  declare @exit(i32) -> void\n"
        "  declare @tandem_add(i64, i64, i32, i32) -> i64\n"
        "  func @rt() -> i64 {\n"
        "  entry:\n"
        "    %0 = const i32 1\n"
        "    %1 = global @errno\n"
        "    %2 = const i64 2\n"
        "    %3 = call @write(i32 %0, ptr %1, i64 %2) -> i64\n"
        "    %4 = const i64 3\n"
        "    %5 = const i32 0\n"
        "    %6 = const i32 0\n"
        "    %7 = call @tandem_add(i64 %4, i64 %3, i32 %5, i32 %6) -> i64\n"
        "    %8 = const i32 0\n"
        "    call @exit(i32 %8) -> void\n"
        "    ret i64 %7\n"
        "  }\n"
        "}\n");
    CHECK(m != NULL);
    if (!m) return;
    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    const uint32_t want[] = {
        0xA9BF7BFDu, 0x910003FDu, 0xD10283FFu, 0xF90027F3u, 0xF9002BF4u,
        0xF9002FF5u, 0xF90033F6u, 0xF90037F7u, 0xF9003BF8u, 0xF9003FF9u,
        0xF90043FAu, 0xF90047FBu, 0xF9004BFCu, 0x52800029u, 0xF90003E9u,
        0x90000009u, 0x91000129u, 0xF90007E9u, 0xD2800049u, 0xF9000BE9u,
        0xF94003E0u, 0xF94007E1u, 0xF9400BE2u, 0x94000000u, 0xF9000FE0u,
        0xD2800069u, 0xF90013E9u, 0x52800009u, 0xF90017E9u, 0x52800009u,
        0xF9001BE9u, 0xF94013E0u, 0xF9400FE1u, 0xF94017E2u, 0xF9401BE3u,
        0x94000000u, 0xF9001FE0u, 0x52800009u, 0xF90023E9u, 0xF94023E0u,
        0x94000000u, 0xF9401FE0u, 0xF94027F3u, 0xF9402BF4u, 0xF9402FF5u,
        0xF94033F6u, 0xF94037F7u, 0xF9403BF8u, 0xF9403FF9u, 0xF94043FAu,
        0xF94047FBu, 0xF9404BFCu, 0x910283FFu, 0xA8C17BFDu, 0xD65F03C0u,
    };
    words_eq("runtime_calls", &code, want, sizeof want / sizeof want[0]);
    CHECK(code.nrelocs == 5);
    if (code.nrelocs == 5) {
        CHECK(code.relocs[0].kind == ARM64_RELOC_PAGE21);
        CHECK(strcmp(code.relocs[0].symbol, "errno") == 0);
        CHECK(code.relocs[1].kind == ARM64_RELOC_PAGEOFF12);
        CHECK(strcmp(code.relocs[1].symbol, "errno") == 0);
        CHECK(code.relocs[2].kind == ARM64_RELOC_BRANCH26);
        CHECK(strcmp(code.relocs[2].symbol, "write") == 0);
        CHECK(code.relocs[3].kind == ARM64_RELOC_BRANCH26);
        CHECK(strcmp(code.relocs[3].symbol, "tandem_add") == 0);
        CHECK(code.relocs[4].kind == ARM64_RELOC_BRANCH26);
        CHECK(strcmp(code.relocs[4].symbol, "exit") == 0);
    }
    CHECK(code.listing.data && strstr(code.listing.data, "bl write") != NULL);
    CHECK(code.listing.data && strstr(code.listing.data, "bl tandem_add") != NULL);
    CHECK(code.listing.data && strstr(code.listing.data, "bl exit") != NULL);
    arm64_code_free(&code);
    ir_module_free(m);
}

int main(void) {
    test_runtime_table();
    test_runtime_calls();
    if (failures) {
        fprintf(stderr, "arm64_rt_tests: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("arm64_rt_tests: %d checks passed\n", checks);
    return 0;
}
