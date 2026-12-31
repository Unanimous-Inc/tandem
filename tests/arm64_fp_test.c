// arm64 f64 lowering: expected instruction words for arithmetic, comparisons,
// conversions, frame traffic and the NaN predicate table.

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
        fprintf(stderr, "arm64_fp_tests: line %d: %s\n", line, what);
    }
}

#define CHECK(c) check((c), #c, __LINE__)

static IrModule *parse(const char *src) {
    IrParseError err;
    IrModule *m = ir_parse_module(src, &err);
    if (!m) fprintf(stderr, "arm64_fp_tests: parse failed at %d:%d: %s\n", err.line, err.col, err.msg);
    return m;
}

static void words_eq(const char *name, const Arm64Code *code,
                     const uint32_t *want, size_t nwant) {
    if (code->nwords != nwant) {
        failures++;
        checks++;
        fprintf(stderr, "arm64_fp_tests: %s emitted %zu words, want %zu\n", name, code->nwords,
                nwant);
        return;
    }
    for (size_t i = 0; i < nwant; i++) {
        checks++;
        if (code->words[i] != want[i]) {
            failures++;
            fprintf(stderr, "arm64_fp_tests: %s word %zu got 0x%08x, want 0x%08x\n", name, i,
                    code->words[i], want[i]);
        }
    }
}

static void test_fadd(void) {
    IrModule *m = parse(
        "module {\n"
        "  func @dadd(f64, f64) -> f64 {\n"
        "  entry:\n"
        "    %2 = fadd f64 %0, %1\n"
        "    ret f64 %2\n"
        "  }\n"
        "}\n");
    CHECK(m != NULL);
    if (!m) return;
    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    const uint32_t want[] = {
        0xA9BF7BFDu,     0x910003FDu,     0xD101C3FFu,     0xF9000FF3u,     0xF90013F4u,
        0xF90017F5u,     0xF9001BF6u,     0xF9001FF7u,     0xF90023F8u,     0xF90027F9u,
        0xF9002BFAu,     0xF9002FFBu,     0xF90033FCu,     0xFD0003E0u,     0xFD0007E1u,
        0xFD4003E0u,     0xFD4007E1u,     0x1E612800u,     0xFD000BE0u,     0xFD400BE0u,
        0xF9400FF3u,     0xF94013F4u,     0xF94017F5u,     0xF9401BF6u,     0xF9401FF7u,
        0xF94023F8u,     0xF94027F9u,     0xF9402BFAu,     0xF9402FFBu,     0xF94033FCu,
        0x9101C3FFu,     0xA8C17BFDu,     0xD65F03C0u,
    };
    words_eq("dadd", &code, want, sizeof want / sizeof want[0]);
    CHECK(code.listing.data && strstr(code.listing.data, "fadd d0, d0, d1") != NULL);
    CHECK(code.listing.data && strstr(code.listing.data, "str d0, [sp, #0]") != NULL);
    arm64_code_free(&code);
    ir_module_free(m);
}

static void test_fcmp_words(void) {
    IrModule *m = parse(
        "module {\n"
        "  func @feq(f64, f64) -> i1 {\n"
        "  entry:\n"
        "    %2 = fcmp oeq %0, %1\n"
        "    ret i1 %2\n"
        "  }\n"
        "}\n");
    CHECK(m != NULL);
    if (!m) return;
    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    const uint32_t want[] = {
        0xA9BF7BFDu,     0x910003FDu,     0xD101C3FFu,     0xF9000FF3u,     0xF90013F4u,
        0xF90017F5u,     0xF9001BF6u,     0xF9001FF7u,     0xF90023F8u,     0xF90027F9u,
        0xF9002BFAu,     0xF9002FFBu,     0xF90033FCu,     0xFD0003E0u,     0xFD0007E1u,
        0xFD4003E0u,     0xFD4007E1u,     0x1E612000u,     0x54000060u,     0xD2800009u,
        0x14000002u,     0xD2800029u,     0xF9000BE9u,     0xF9400BE0u,     0xF9400FF3u,
        0xF94013F4u,     0xF94017F5u,     0xF9401BF6u,     0xF9401FF7u,     0xF94023F8u,
        0xF94027F9u,     0xF9402BFAu,     0xF9402FFBu,     0xF94033FCu,     0x9101C3FFu,
        0xA8C17BFDu,     0xD65F03C0u,
    };
    words_eq("fcmp_oeq", &code, want, sizeof want / sizeof want[0]);
    arm64_code_free(&code);
    ir_module_free(m);
}

static void test_fcmp_nan_conditions(void) {
    static const struct {
        IrPred pred;
        const char *c1;
        const char *c2;
    } cases[] = {
        {IR_FCMP_OEQ, "b.eq", NULL}, {IR_FCMP_ONE, "b.gt", "b.mi"},
        {IR_FCMP_OLT, "b.mi", NULL}, {IR_FCMP_OLE, "b.ls", NULL},
        {IR_FCMP_OGT, "b.gt", NULL}, {IR_FCMP_OGE, "b.ge", NULL},
        {IR_FCMP_UEQ, "b.eq", "b.vs"}, {IR_FCMP_UNE, "b.ne", NULL},
        {IR_FCMP_ULT, "b.lt", NULL}, {IR_FCMP_ULE, "b.le", NULL},
        {IR_FCMP_UGT, "b.hi", NULL}, {IR_FCMP_UGE, "b.cs", NULL},
        {IR_FCMP_ORD, "b.vc", NULL}, {IR_FCMP_UNO, "b.vs", NULL},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char src[256];
        snprintf(src, sizeof src,
                 "module {\n"
                 "  func @p(f64, f64) -> i1 {\n"
                 "  entry:\n"
                 "    %%2 = fcmp %s %%0, %%1\n"
                 "    ret i1 %%2\n"
                 "  }\n"
                 "}\n",
                 ir_pred_name(cases[i].pred));
        IrModule *m = parse(src);
        CHECK(m != NULL);
        if (!m) continue;
        Arm64Code code;
        arm64_code_init(&code);
        CHECK(arm64_emit_module(m, &code));
        if (code.listing.data) {
            CHECK(strstr(code.listing.data, cases[i].c1) != NULL);
            if (cases[i].c2) CHECK(strstr(code.listing.data, cases[i].c2) != NULL);
        }
        arm64_code_free(&code);
        ir_module_free(m);
    }
}

static void test_conversions(void) {
    {
        IrModule *m = parse(
            "module {\n"
            "  func @i2d(i64) -> f64 {\n"
            "  entry:\n"
            "    %1 = sitofp %0 to f64\n"
            "    ret f64 %1\n"
            "  }\n"
            "}\n");
        CHECK(m != NULL);
        if (m) {
            Arm64Code code;
            arm64_code_init(&code);
            CHECK(arm64_emit_module(m, &code));
            const uint32_t want[] = {
                0xA9BF7BFDu,     0x910003FDu,     0xD10183FFu,     0xF9000BF3u,     0xF9000FF4u,
                0xF90013F5u,     0xF90017F6u,     0xF9001BF7u,     0xF9001FF8u,     0xF90023F9u,
                0xF90027FAu,     0xF9002BFBu,     0xF9002FFCu,     0xF90003E0u,     0xF94003E9u,
                0x9E620120u,     0xFD0007E0u,     0xFD4007E0u,     0xF9400BF3u,     0xF9400FF4u,
                0xF94013F5u,     0xF94017F6u,     0xF9401BF7u,     0xF9401FF8u,     0xF94023F9u,
                0xF94027FAu,     0xF9402BFBu,     0xF9402FFCu,     0x910183FFu,     0xA8C17BFDu,
                0xD65F03C0u,
            };
            words_eq("sitofp_i64", &code, want, sizeof want / sizeof want[0]);
            arm64_code_free(&code);
            ir_module_free(m);
        }
    }
    {
        IrModule *m = parse(
            "module {\n"
            "  func @d2i(f64) -> i64 {\n"
            "  entry:\n"
            "    %1 = fptosi %0 to i64\n"
            "    ret i64 %1\n"
            "  }\n"
            "}\n");
        CHECK(m != NULL);
        if (m) {
            Arm64Code code;
            arm64_code_init(&code);
            CHECK(arm64_emit_module(m, &code));
            const uint32_t want[] = {
                0xA9BF7BFDu,     0x910003FDu,     0xD10183FFu,     0xF9000BF3u,     0xF9000FF4u,
                0xF90013F5u,     0xF90017F6u,     0xF9001BF7u,     0xF9001FF8u,     0xF90023F9u,
                0xF90027FAu,     0xF9002BFBu,     0xF9002FFCu,     0xFD0003E0u,     0xFD4003E0u,
                0x9E780009u,     0xF90007E9u,     0xF94007E0u,     0xF9400BF3u,     0xF9400FF4u,
                0xF94013F5u,     0xF94017F6u,     0xF9401BF7u,     0xF9401FF8u,     0xF94023F9u,
                0xF94027FAu,     0xF9402BFBu,     0xF9402FFCu,     0x910183FFu,     0xA8C17BFDu,
                0xD65F03C0u,
            };
            words_eq("fptosi_i64", &code, want, sizeof want / sizeof want[0]);
            arm64_code_free(&code);
            ir_module_free(m);
        }
    }
}

static void test_unsigned_conversion(void) {
    IrModule *m = parse(
        "module {\n"
        "  func @u2d(i32) -> f64 {\n"
        "  entry:\n"
        "    %1 = uitofp %0 to f64\n"
        "    ret f64 %1\n"
        "  }\n"
        "}\n");
    CHECK(m != NULL);
    if (!m) return;
    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    const uint32_t want[] = {
        0xA9BF7BFDu,     0x910003FDu,     0xD10183FFu,     0xF9000BF3u,     0xF9000FF4u,
        0xF90013F5u,     0xF90017F6u,     0xF9001BF7u,     0xF9001FF8u,     0xF90023F9u,
        0xF90027FAu,     0xF9002BFBu,     0xF9002FFCu,     0xF90003E0u,     0xF94003E9u,
        0x1E630120u,     0xFD0007E0u,     0xFD4007E0u,     0xF9400BF3u,     0xF9400FF4u,
        0xF94013F5u,     0xF94017F6u,     0xF9401BF7u,     0xF9401FF8u,     0xF94023F9u,
        0xF94027FAu,     0xF9402BFBu,     0xF9402FFCu,     0x910183FFu,     0xA8C17BFDu,
        0xD65F03C0u,
    };
    words_eq("uitofp_i32", &code, want, sizeof want / sizeof want[0]);
    arm64_code_free(&code);
    ir_module_free(m);
}

static void test_call_f64(void) {
    IrModule *m = parse(
        "module {\n"
        "  declare @callee(f64) -> f64\n"
        "  func @callf(f64) -> f64 {\n"
        "  entry:\n"
        "    %1 = call @callee(f64 %0) -> f64\n"
        "    ret f64 %1\n"
        "  }\n"
        "}\n");
    CHECK(m != NULL);
    if (!m) return;
    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    const uint32_t want[] = {
        0xA9BF7BFDu,     0x910003FDu,     0xD10183FFu,     0xF9000BF3u,     0xF9000FF4u,
        0xF90013F5u,     0xF90017F6u,     0xF9001BF7u,     0xF9001FF8u,     0xF90023F9u,
        0xF90027FAu,     0xF9002BFBu,     0xF9002FFCu,     0xFD0003E0u,     0xFD4003E0u,
        0x94000000u,     0xFD0007E0u,     0xFD4007E0u,     0xF9400BF3u,     0xF9400FF4u,
        0xF94013F5u,     0xF94017F6u,     0xF9401BF7u,     0xF9401FF8u,     0xF94023F9u,
        0xF94027FAu,     0xF9402BFBu,     0xF9402FFCu,     0x910183FFu,     0xA8C17BFDu,
        0xD65F03C0u,
    };
    words_eq("call_f64", &code, want, sizeof want / sizeof want[0]);
    CHECK(code.nrelocs == 1 && strcmp(code.relocs[0].symbol, "callee") == 0);
    arm64_code_free(&code);
    ir_module_free(m);
}

int main(void) {
    test_fadd();
    test_fcmp_words();
    test_fcmp_nan_conditions();
    test_conversions();
    test_unsigned_conversion();
    test_call_f64();
    if (failures) {
        fprintf(stderr, "arm64_fp_tests: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("arm64_fp_tests: %d checks passed\n", checks);
    return 0;
}
