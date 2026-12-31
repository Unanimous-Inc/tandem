// Unit tests for compiler/arm64_gen.c: canonical IR lowers to the expected
// arm64 instruction words, with frames, branches and symbolic calls.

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
        fprintf(stderr, "arm64_gen_tests: line %d: %s\n", line, what);
    }
}

#define CHECK(c) check((c), #c, __LINE__)

static IrModule *parse(const char *src) {
    IrParseError err;
    IrModule *m = ir_parse_module(src, &err);
    if (!m) fprintf(stderr, "arm64_gen_tests: parse failed at %d:%d: %s\n", err.line, err.col, err.msg);
    return m;
}

static void words_eq(const char *name, const Arm64Code *code,
                     const uint32_t *want, size_t nwant) {
    if (code->nwords != nwant) {
        failures++;
        checks++;
        fprintf(stderr, "arm64_gen_tests: %s emitted %zu words, want %zu\n", name, code->nwords, nwant);
        return;
    }
    for (size_t i = 0; i < nwant; i++) {
        checks++;
        if (code->words[i] != want[i]) {
            failures++;
            fprintf(stderr, "arm64_gen_tests: %s word %zu got 0x%08x, want 0x%08x\n",
                    name, i, code->words[i], want[i]);
        }
    }
}

static void test_add32(void) {
    IrModule *m = parse(
        "module {\n"
        "  func @add(i32, i32) -> i32 {\n"
        "  entry:\n"
        "    %2 = add i32 %0, %1\n"
        "    ret i32 %2\n"
        "  }\n"
        "}\n");
    CHECK(m != NULL);
    if (!m) return;
    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    const uint32_t want[] = {
        0xA9BF7BFDu, 0x910003FDu, 0xD10083FFu,
        0xF90003E0u, 0xF90007E1u,
        0xF94003E9u, 0xF94007EAu, 0x0B0A0129u, 0xF9000BE9u,
        0xF9400BE0u, 0x910083FFu, 0xA8C17BFDu, 0xD65F03C0u,
    };
    words_eq("add32", &code, want, sizeof want / sizeof want[0]);
    CHECK(code.listing.data != NULL && strstr(code.listing.data, "add w9, w9, w10") != NULL);
    arm64_code_free(&code);
    ir_module_free(m);
}

static void test_const64(void) {
    IrModule *m = parse(
        "module {\n"
        "  func @k() -> i64 {\n"
        "  entry:\n"
        "    %0 = const i64 42\n"
        "    ret i64 %0\n"
        "  }\n"
        "}\n");
    CHECK(m != NULL);
    if (!m) return;
    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    const uint32_t want[] = {
        0xA9BF7BFDu, 0x910003FDu, 0xD10043FFu, 0xD2800549u,
        0xF90003E9u, 0xF94003E0u, 0x910043FFu, 0xA8C17BFDu, 0xD65F03C0u,
    };
    words_eq("const64", &code, want, sizeof want / sizeof want[0]);
    arm64_code_free(&code);
    ir_module_free(m);
}

static void test_load64(void) {
    IrModule *m = parse(
        "module {\n"
        "  func @ld(ptr) -> i64 {\n"
        "  entry:\n"
        "    %1 = load i64 %0 align 8\n"
        "    ret i64 %1\n"
        "  }\n"
        "}\n");
    CHECK(m != NULL);
    if (!m) return;
    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    const uint32_t want[] = {
        0xA9BF7BFDu, 0x910003FDu, 0xD10043FFu, 0xF90003E0u,
        0xF94003E9u, 0xF940012Au, 0xF90007EAu, 0xF94007E0u,
        0x910043FFu, 0xA8C17BFDu, 0xD65F03C0u,
    };
    words_eq("load64", &code, want, sizeof want / sizeof want[0]);
    arm64_code_free(&code);
    ir_module_free(m);
}

static void test_call_symbol(void) {
    IrModule *m = parse(
        "module {\n"
        "  declare @exit(i32) -> void\n"
        "  func @f() -> i32 {\n"
        "  entry:\n"
        "    %0 = const i32 7\n"
        "    call @exit(i32 %0) -> void\n"
        "    ret i32 %0\n"
        "  }\n"
        "}\n");
    CHECK(m != NULL);
    if (!m) return;
    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    const uint32_t want[] = {
        0xA9BF7BFDu, 0x910003FDu, 0xD10043FFu,
        0x528000E9u, 0xF90003E9u, 0xF94003E0u,
        0x94000000u, 0xF94003E0u, 0x910043FFu, 0xA8C17BFDu, 0xD65F03C0u,
    };
    words_eq("call_symbol", &code, want, sizeof want / sizeof want[0]);
    CHECK(code.nrelocs == 1);
    if (code.nrelocs == 1) {
        CHECK(code.relocs[0].word == 6);
        CHECK(strcmp(code.relocs[0].symbol, "exit") == 0);
    }
    CHECK(code.listing.data != NULL && strstr(code.listing.data, "bl exit") != NULL);
    arm64_code_free(&code);
    ir_module_free(m);
}

static void test_global_addr(void) {
    IrModule *m = parse(
        "module {\n"
        "  const global @msg align 1 size 2 data 104 105\n"
        "  func @addr() -> ptr {\n"
        "  entry:\n"
        "    %0 = global @msg\n"
        "    ret ptr %0\n"
        "  }\n"
        "}\n");
    CHECK(m != NULL);
    if (!m) return;
    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    const uint32_t want[] = {
        0xA9BF7BFDu, 0x910003FDu, 0xD10043FFu,
        0x90000009u, 0x91000009u, 0xF90003E9u,
        0xF94003E0u, 0x910043FFu, 0xA8C17BFDu, 0xD65F03C0u,
    };
    words_eq("global_addr", &code, want, sizeof want / sizeof want[0]);
    CHECK(code.nrelocs == 2);
    if (code.nrelocs == 2) {
        CHECK(code.relocs[0].word == 3);
        CHECK(code.relocs[0].kind == ARM64_RELOC_PAGE21);
        CHECK(strcmp(code.relocs[0].symbol, "msg") == 0);
        CHECK(code.relocs[1].word == 4);
        CHECK(code.relocs[1].kind == ARM64_RELOC_PAGEOFF12);
        CHECK(strcmp(code.relocs[1].symbol, "msg") == 0);
    }
    CHECK(code.nfuncs == 1);
    if (code.nfuncs == 1) {
        CHECK(strcmp(code.funcs[0].name, "addr") == 0);
        CHECK(code.funcs[0].word == 0);
        CHECK(code.funcs[0].nwords == 10);
    }
    arm64_code_free(&code);
    ir_module_free(m);
}

static void test_branch32(void) {
    IrModule *m = parse(
        "module {\n"
        "  func @sel(i32) -> i32 {\n"
        "  entry:\n"
        "    %1 = const i32 0\n"
        "    %2 = icmp sgt %0, %1\n"
        "    condbr %2, yes, no\n"
        "  yes:\n"
        "    ret i32 %0\n"
        "  no:\n"
        "    ret i32 %1\n"
        "  }\n"
        "}\n");
    CHECK(m != NULL);
    if (!m) return;
    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    const uint32_t want[] = {
        0xA9BF7BFDu, 0x910003FDu, 0xD10083FFu, 0xF90003E0u,
        0x52800009u, 0xF90007E9u, 0xF94003E9u, 0xF94007EAu,
        0x6B0A013Fu, 0x5400006Cu, 0xD2800009u, 0x14000002u,
        0xD2800029u, 0xF9000BE9u, 0xF9400BE9u, 0xF100013Fu,
        0x54000040u, 0x14000002u, 0x14000005u, 0xF94003E0u,
        0x910083FFu, 0xA8C17BFDu, 0xD65F03C0u, 0xF94007E0u,
        0x910083FFu, 0xA8C17BFDu, 0xD65F03C0u,
    };
    words_eq("branch32", &code, want, sizeof want / sizeof want[0]);
    arm64_code_free(&code);
    ir_module_free(m);
}

int main(void) {
    test_add32();
    test_const64();
    test_load64();
    test_call_symbol();
    test_global_addr();
    test_branch32();
    if (failures) {
        fprintf(stderr, "arm64_gen_tests: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("arm64_gen_tests: %d checks passed\n", checks);
    return 0;
}
