// arm64 Darwin calling convention: expected instruction words for more than
// eight arguments, f64 stack parameters, variadic printf-style calls, external
// symbol page addressing and callee-saved frame traffic.

#include "../compiler/arm64_abi.h"
#include "../compiler/arm64_gen.h"
#include "../compiler/ir.h"

#include <stdio.h>
#include <string.h>

static int checks;
static int failures;

static void check(bool ok, const char *what, int line) {
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "arm64_abi_tests: line %d: %s\n", line, what);
    }
}

#define CHECK(c) check((c), #c, __LINE__)

static IrModule *parse(const char *src) {
    IrParseError err;
    IrModule *m = ir_parse_module(src, &err);
    if (!m)
        fprintf(stderr, "arm64_abi_tests: parse failed at %d:%d: %s\n", err.line,
                err.col, err.msg);
    return m;
}

static void words_eq(const char *name, const Arm64Code *code,
                     const uint32_t *want, size_t nwant) {
    if (code->nwords != nwant) {
        failures++;
        checks++;
        fprintf(stderr, "arm64_abi_tests: %s emitted %zu words, want %zu\n", name,
                code->nwords, nwant);
        return;
    }
    for (size_t i = 0; i < nwant; i++) {
        checks++;
        if (code->words[i] != want[i]) {
            failures++;
            fprintf(stderr, "arm64_abi_tests: %s word %zu got 0x%08x, want 0x%08x\n",
                    name, i, code->words[i], want[i]);
        }
    }
}

static void test_static_classification(void) {
    IrType gpr10[] = {IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64,
                      IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64};
    Arm64ArgPlace p[10];
    uint32_t area = arm64_abi_classify_args(gpr10, 10, 10, false, p);
    CHECK(area == 16);
    for (int k = 0; k < 8; k++) {
        CHECK(p[k].cls == ARM64_ARG_GPR);
        CHECK(p[k].reg == k);
    }
    CHECK(p[8].cls == ARM64_ARG_STACK);
    CHECK(p[8].stack_off == 0);
    CHECK(p[9].cls == ARM64_ARG_STACK);
    CHECK(p[9].stack_off == 8);

    IrType f64nine[] = {IR_T_F64, IR_T_F64, IR_T_F64, IR_T_F64, IR_T_F64,
                        IR_T_F64, IR_T_F64, IR_T_F64, IR_T_F64};
    area = arm64_abi_classify_args(f64nine, 9, 9, false, p);
    CHECK(area == 16);
    for (int k = 0; k < 8; k++) {
        CHECK(p[k].cls == ARM64_ARG_FPR);
        CHECK(p[k].reg == k);
    }
    CHECK(p[8].cls == ARM64_ARG_STACK);
    CHECK(p[8].stack_off == 0);

    IrType variadic_args[] = {IR_T_PTR, IR_T_I32, IR_T_I32, IR_T_F64};
    area = arm64_abi_classify_args(variadic_args, 4, 1, true, p);
    CHECK(area == 32);
    CHECK(p[0].cls == ARM64_ARG_GPR && p[0].reg == 0);
    CHECK(p[1].cls == ARM64_ARG_STACK && p[1].stack_off == 0);
    CHECK(p[2].cls == ARM64_ARG_STACK && p[2].stack_off == 8);
    CHECK(p[3].cls == ARM64_ARG_STACK && p[3].stack_off == 16);

    IrType mixed[] = {IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64,
                      IR_T_I64, IR_T_I64, IR_T_I64, IR_T_F64, IR_T_I64};
    area = arm64_abi_classify_args(mixed, 10, 10, false, p);
    CHECK(area == 16);
    CHECK(p[8].cls == ARM64_ARG_FPR && p[8].reg == 0);
    CHECK(p[9].cls == ARM64_ARG_STACK && p[9].stack_off == 0);
}

static void test_call_nine_args(void) {
    IrModule *m = parse(
        "module {\n"
        "  declare @take9(i64, i64, i64, i64, i64, i64, i64, i64, i64) -> i64\n"
        "  func @call9() -> i64 {\n"
        "  entry:\n"
        "    %0 = const i64 1\n"
        "    %1 = const i64 2\n"
        "    %2 = const i64 3\n"
        "    %3 = const i64 4\n"
        "    %4 = const i64 5\n"
        "    %5 = const i64 6\n"
        "    %6 = const i64 7\n"
        "    %7 = const i64 8\n"
        "    %8 = const i64 9\n"
        "    %9 = call @take9(i64 %0, i64 %1, i64 %2, i64 %3, i64 %4, i64 %5, i64 %6, i64 %7, i64 %8) -> i64\n"
        "    ret i64 %9\n"
        "  }\n"
        "}\n");
    CHECK(m != NULL);
    if (!m) return;
    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    const uint32_t want[] = {
        0xA9BF7BFDu, 0x910003FDu, 0xD10283FFu, 0xF9002BF3u, 0xF9002FF4u,
        0xF90033F5u, 0xF90037F6u, 0xF9003BF7u, 0xF9003FF8u, 0xF90043F9u,
        0xF90047FAu, 0xF9004BFBu, 0xF9004FFCu, 0xD2800029u, 0xF90003E9u,
        0xD2800049u, 0xF90007E9u, 0xD2800069u, 0xF9000BE9u, 0xD2800089u,
        0xF9000FE9u, 0xD28000A9u, 0xF90013E9u, 0xD28000C9u, 0xF90017E9u,
        0xD28000E9u, 0xF9001BE9u, 0xD2800109u, 0xF9001FE9u, 0xD2800129u,
        0xF90023E9u, 0xD10043FFu, 0xF9402BE9u, 0xF90003E9u, 0xF9400BE0u,
        0xF9400FE1u, 0xF94013E2u, 0xF94017E3u, 0xF9401BE4u, 0xF9401FE5u,
        0xF94023E6u, 0xF94027E7u, 0x94000000u, 0x910043FFu, 0xF90027E0u,
        0xF94027E0u, 0xF9402BF3u, 0xF9402FF4u, 0xF94033F5u, 0xF94037F6u,
        0xF9403BF7u, 0xF9403FF8u, 0xF94043F9u, 0xF94047FAu, 0xF9404BFBu,
        0xF9404FFCu, 0x910283FFu, 0xA8C17BFDu, 0xD65F03C0u,
    };
    words_eq("call9", &code, want, sizeof want / sizeof want[0]);
    CHECK(code.nrelocs == 1);
    if (code.nrelocs == 1) {
        CHECK(strcmp(code.relocs[0].symbol, "take9") == 0);
        CHECK(code.relocs[0].kind == ARM64_RELOC_BRANCH26);
    }
    CHECK(code.listing.data && strstr(code.listing.data, "sub sp, sp, #16") != NULL);
    CHECK(code.listing.data && strstr(code.listing.data, "str x9, [sp, #0]") != NULL);
    arm64_code_free(&code);
    ir_module_free(m);
}

static void test_callee_stack_f64(void) {
    IrModule *m = parse(
        "module {\n"
        "  func @ninth(f64, f64, f64, f64, f64, f64, f64, f64, f64) -> f64 {\n"
        "  entry:\n"
        "    ret f64 %8\n"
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
        0xF90043FAu, 0xF90047FBu, 0xF9004BFCu, 0xFD0003E0u, 0xFD0007E1u,
        0xFD000BE2u, 0xFD000FE3u, 0xFD0013E4u, 0xFD0017E5u, 0xFD001BE6u,
        0xFD001FE7u, 0xFD400BA0u, 0xFD0023E0u, 0xFD4023E0u, 0xF94027F3u,
        0xF9402BF4u, 0xF9402FF5u, 0xF94033F6u, 0xF94037F7u, 0xF9403BF8u,
        0xF9403FF9u, 0xF94043FAu, 0xF94047FBu, 0xF9404BFCu, 0x910283FFu,
        0xA8C17BFDu, 0xD65F03C0u,
    };
    words_eq("callee_stack_f64", &code, want, sizeof want / sizeof want[0]);
    CHECK(code.listing.data &&
          strstr(code.listing.data, "ldr d0, [x29, #16]") != NULL);
    arm64_code_free(&code);
    ir_module_free(m);
}

static void test_variadic_printf(void) {
    IrModule *m = parse(
        "module {\n"
        "  declare variadic @printf(ptr, ...) -> i32\n"
        "  internal const global @fmt align 1 size 3 data 37 100 0\n"
        "  func @go() -> i32 {\n"
        "  entry:\n"
        "    %0 = global @fmt\n"
        "    %1 = const i32 7\n"
        "    %2 = const i32 9\n"
        "    %3 = const f64 1.5\n"
        "    %4 = call @printf(ptr %0 | i32 %1, i32 %2, f64 %3) -> i32\n"
        "    ret i32 %4\n"
        "  }\n"
        "}\n");
    CHECK(m != NULL);
    if (!m) return;
    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    const uint32_t want[] = {
        0xA9BF7BFDu, 0x910003FDu, 0xD10203FFu, 0xF90017F3u, 0xF9001BF4u,
        0xF9001FF5u, 0xF90023F6u, 0xF90027F7u, 0xF9002BF8u, 0xF9002FF9u,
        0xF90033FAu, 0xF90037FBu, 0xF9003BFCu, 0x90000009u, 0x91000129u,
        0xF90003E9u, 0x528000E9u, 0xF90007E9u, 0x52800129u, 0xF9000BE9u,
        0xD2800009u, 0xF2E7FF09u, 0xF9000FE9u, 0xD10083FFu, 0xF94017E9u,
        0xF90003E9u, 0xF9401BE9u, 0xF90007E9u, 0xFD401FE0u, 0xFD000BE0u,
        0xF94013E0u, 0x94000000u, 0x910083FFu, 0xF90013E0u, 0xF94013E0u,
        0xF94017F3u, 0xF9401BF4u, 0xF9401FF5u, 0xF94023F6u, 0xF94027F7u,
        0xF9402BF8u, 0xF9402FF9u, 0xF94033FAu, 0xF94037FBu, 0xF9403BFCu,
        0x910203FFu, 0xA8C17BFDu, 0xD65F03C0u,
    };
    words_eq("variadic_printf", &code, want, sizeof want / sizeof want[0]);
    CHECK(code.nrelocs == 3);
    if (code.nrelocs == 3) {
        CHECK(strcmp(code.relocs[0].symbol, "fmt") == 0);
        CHECK(code.relocs[0].kind == ARM64_RELOC_PAGE21);
        CHECK(strcmp(code.relocs[1].symbol, "fmt") == 0);
        CHECK(code.relocs[1].kind == ARM64_RELOC_PAGEOFF12);
        CHECK(strcmp(code.relocs[2].symbol, "printf") == 0);
        CHECK(code.relocs[2].kind == ARM64_RELOC_BRANCH26);
    }
    CHECK(code.listing.data && strstr(code.listing.data, "sub sp, sp, #32") != NULL);
    CHECK(code.listing.data && strstr(code.listing.data, "str d0, [sp, #16]") != NULL);
    arm64_code_free(&code);
    ir_module_free(m);
}

static void test_external_symbol_address(void) {
    IrModule *m = parse(
        "module {\n"
        "  extern global @errno align 8 size 8\n"
        "  func @addr() -> ptr {\n"
        "  entry:\n"
        "    %0 = global @errno\n"
        "    ret ptr %0\n"
        "  }\n"
        "}\n");
    CHECK(m != NULL);
    if (!m) return;
    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    const uint32_t want[] = {
        0xA9BF7BFDu, 0x910003FDu, 0xD10183FFu, 0xF90007F3u, 0xF9000BF4u,
        0xF9000FF5u, 0xF90013F6u, 0xF90017F7u, 0xF9001BF8u, 0xF9001FF9u,
        0xF90023FAu, 0xF90027FBu, 0xF9002BFCu, 0x90000009u, 0x91000129u,
        0xF90003E9u, 0xF94003E0u, 0xF94007F3u, 0xF9400BF4u, 0xF9400FF5u,
        0xF94013F6u, 0xF94017F7u, 0xF9401BF8u, 0xF9401FF9u, 0xF94023FAu,
        0xF94027FBu, 0xF9402BFCu, 0x910183FFu, 0xA8C17BFDu, 0xD65F03C0u,
    };
    words_eq("extern_symbol_addr", &code, want, sizeof want / sizeof want[0]);
    CHECK(code.nrelocs == 2);
    if (code.nrelocs == 2) {
        CHECK(strcmp(code.relocs[0].symbol, "errno") == 0);
        CHECK(code.relocs[0].kind == ARM64_RELOC_PAGE21);
        CHECK(strcmp(code.relocs[1].symbol, "errno") == 0);
        CHECK(code.relocs[1].kind == ARM64_RELOC_PAGEOFF12);
    }
    arm64_code_free(&code);
    ir_module_free(m);
}

int main(void) {
    test_static_classification();
    test_call_nine_args();
    test_callee_stack_f64();
    test_variadic_printf();
    test_external_symbol_address();
    if (failures) {
        fprintf(stderr, "arm64_abi_tests: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("arm64_abi_tests: %d checks passed\n", checks);
    return 0;
}
