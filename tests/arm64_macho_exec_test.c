// Byte-level fixture test for compiler/macho_exec.c: a canonical IR module
// becomes an arm64 MH_EXECUTE with PAGEZERO, TEXT, DATA, LINKEDIT, LC_MAIN,
// resolved internal relocations, a symbol table and an ad-hoc signature slot.

#include "../compiler/macho_exec.h"
#include "../compiler/ir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks;
static int failures;

static void check(bool ok, const char *what, int line) {
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "arm64_macho_exec_test: line %d: %s\n", line, what);
    }
}

#define CHECK(c) check((c), #c, __LINE__)

static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const unsigned char *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static uint32_t rdbe32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static bool zero_range(const unsigned char *p, size_t from, size_t to) {
    for (size_t i = from; i < to; i++)
        if (p[i] != 0) return false;
    return true;
}

static const char HELLO_IR[] =
    "module {\n"
    "  internal const global @hello_msg align 1 size 6 data 104 101 108 108 111 10\n"
    "  internal const global @hello_descriptor align 8 size 8 ptr @hello_msg\n"
    "  internal global @hello_count align 8 size 8 data 0 0 0 0 0 0 0 0\n"
    "  func @helper(i64) -> i64 {\n"
    "  entry:\n"
    "    %1 = const i64 1\n"
    "    %2 = add i64 %0, %1\n"
    "    ret i64 %2\n"
    "  }\n"
    "  func @main() -> i64 {\n"
    "  entry:\n"
    "    %0 = const i64 41\n"
    "    %1 = call @helper(i64 %0) -> i64\n"
    "    %2 = global @hello_msg\n"
    "    %3 = global @hello_count\n"
    "    ret i64 %1\n"
    "  }\n"
    "}\n";

static void check_header_and_commands(const unsigned char *p, size_t len) {
    CHECK(len == 0x80e0);
    CHECK(rd32(p + 0) == 0xfeedfacf);
    CHECK(rd32(p + 4) == 0x0100000c);
    CHECK(rd32(p + 8) == 0);
    CHECK(rd32(p + 12) == 2);
    CHECK(rd32(p + 16) == 10);
    CHECK(rd32(p + 20) == 728);
    CHECK(rd32(p + 24) == 0x200085);

    CHECK(rd32(p + 32) == 0x19);
    CHECK(rd32(p + 36) == 72);
    CHECK(strcmp((const char *)(p + 40), "__PAGEZERO") == 0);
    CHECK(rd64(p + 56) == 0);
    CHECK(rd64(p + 64) == 0x100000000ull);
    CHECK(rd64(p + 72) == 0);
    CHECK(rd64(p + 80) == 0);
    CHECK(rd32(p + 88) == 0 && rd32(p + 92) == 0 && rd32(p + 96) == 0);

    CHECK(rd32(p + 104) == 0x19);
    CHECK(rd32(p + 108) == 152);
    CHECK(strcmp((const char *)(p + 112), "__TEXT") == 0);
    CHECK(rd64(p + 128) == 0x100000000ull);
    CHECK(rd64(p + 136) == 0x4000);
    CHECK(rd64(p + 144) == 0);
    CHECK(rd64(p + 152) == 0x4000);
    CHECK(rd32(p + 160) == 7 && rd32(p + 164) == 5 && rd32(p + 168) == 1);
    CHECK(strcmp((const char *)(p + 176), "__text") == 0);
    CHECK(strcmp((const char *)(p + 192), "__TEXT") == 0);
    CHECK(rd64(p + 208) == 0x100000300ull);
    CHECK(rd64(p + 216) == 0x120);
    CHECK(rd32(p + 224) == 0x300);
    CHECK(rd32(p + 228) == 4 && rd32(p + 232) == 0 && rd32(p + 236) == 0);
    CHECK(rd32(p + 240) == 0x80000400u);

    CHECK(rd32(p + 256) == 0x19);
    CHECK(rd32(p + 260) == 232);
    CHECK(strcmp((const char *)(p + 264), "__DATA") == 0);
    CHECK(rd64(p + 280) == 0x100004000ull);
    CHECK(rd64(p + 288) == 0x4000);
    CHECK(rd64(p + 296) == 0x4000);
    CHECK(rd64(p + 304) == 0x18);
    CHECK(rd32(p + 312) == 7 && rd32(p + 316) == 3 && rd32(p + 320) == 2);
    CHECK(strcmp((const char *)(p + 328), "__const") == 0);
    CHECK(strcmp((const char *)(p + 344), "__DATA") == 0);
    CHECK(rd64(p + 360) == 0x100004000ull);
    CHECK(rd64(p + 368) == 0x10);
    CHECK(rd32(p + 376) == 0x4000 && rd32(p + 380) == 3);
    CHECK(strcmp((const char *)(p + 408), "__data") == 0);
    CHECK(strcmp((const char *)(p + 424), "__DATA") == 0);
    CHECK(rd64(p + 440) == 0x100004010ull);
    CHECK(rd64(p + 448) == 0x8);
    CHECK(rd32(p + 456) == 0x4010 && rd32(p + 460) == 3);

    CHECK(rd32(p + 488) == 0x19);
    CHECK(rd32(p + 492) == 72);
    CHECK(strcmp((const char *)(p + 496), "__LINKEDIT") == 0);
    CHECK(rd64(p + 512) == 0x100008000ull);
    CHECK(rd64(p + 520) == 0x4000);
    CHECK(rd64(p + 528) == 0x8000);
    CHECK(rd64(p + 536) == 0xe0);
    CHECK(rd32(p + 544) == 1 && rd32(p + 548) == 1 && rd32(p + 552) == 0);

    CHECK(rd32(p + 560) == 0x2);
    CHECK(rd32(p + 564) == 24);
    CHECK(rd32(p + 568) == 0x8000 && rd32(p + 572) == 5);
    CHECK(rd32(p + 576) == 0x8050 && rd32(p + 580) == 57);

    CHECK(rd32(p + 584) == 0xb);
    CHECK(rd32(p + 588) == 80);
    CHECK(rd32(p + 592) == 0 && rd32(p + 596) == 3 && rd32(p + 600) == 3);
    CHECK(rd32(p + 604) == 2 && rd32(p + 608) == 5 && rd32(p + 612) == 0);

    CHECK(rd32(p + 664) == 0xe);
    CHECK(rd32(p + 668) == 32);
    CHECK(rd32(p + 672) == 12);
    CHECK(strcmp((const char *)(p + 676), "/usr/lib/dyld") == 0);

    CHECK(rd32(p + 696) == 0x80000028u);
    CHECK(rd32(p + 700) == 24);
    CHECK(rd64(p + 704) == 0x388);
    CHECK(rd64(p + 712) == 0);

    CHECK(rd32(p + 720) == 0x32);
    CHECK(rd32(p + 724) == 24);
    CHECK(rd32(p + 728) == 1 && rd32(p + 732) == 0x000e0000 &&
          rd32(p + 736) == 0x000e0000 && rd32(p + 740) == 0);

    CHECK(rd32(p + 744) == 0x1d);
    CHECK(rd32(p + 748) == 16);
    CHECK(rd32(p + 752) == 0x8090 && rd32(p + 756) == 80);
    CHECK(zero_range(p, 760, 0x300));
}

static void check_text_and_data(const unsigned char *p) {
    CHECK(zero_range(p, 0x2f8, 0x300));
    CHECK(rd32(p + 0x300) == 0xa9bf7bfdu); // stp x29, x30, [sp, #-16]!
    CHECK(rd32(p + 0x3c8) == 0x97ffffceu); // bl _helper, resolved
    CHECK(rd32(p + 0x3d0) == 0x90000029u); // adrp x9, hello_msg@PAGE
    CHECK(rd32(p + 0x3d4) == 0x91000129u); // add x9, x9, #0
    CHECK(rd32(p + 0x3dc) == 0x90000029u);
    CHECK(rd32(p + 0x3e0) == 0x91004129u); // add x9, x9, #0x10
    CHECK(zero_range(p, 0x420, 0x4000));
    CHECK(memcmp(p + 0x4000, "hello\n", 6) == 0);
    CHECK(rd64(p + 0x4008) == 0x100004000ull);
    CHECK(zero_range(p, 0x4010, 0x4018));
    CHECK(zero_range(p, 0x4018, 0x8000));
}

static void check_symbols_and_signature(const unsigned char *p) {
    CHECK(rd32(p + 0x8000) == 1);
    CHECK(p[0x8004] == 0x0e); // N_SECT
    CHECK(p[0x8005] == 2);    // __DATA,__const
    CHECK(rd64(p + 0x8008) == 0x100004000ull);
    CHECK(rd32(p + 0x8010) == 12);
    CHECK(p[0x8014] == 0x0e && p[0x8015] == 2);
    CHECK(rd64(p + 0x8018) == 0x100004008ull);
    CHECK(rd32(p + 0x8020) == 30);
    CHECK(rd32(p + 0x8030) == 43);
    CHECK(p[0x8034] == 0x0f && p[0x8035] == 1); // global __TEXT
    CHECK(rd64(p + 0x8038) == 0x100000300ull);
    CHECK(rd32(p + 0x8040) == 51);
    CHECK(p[0x8044] == 0x0f && p[0x8045] == 1);
    CHECK(rd64(p + 0x8048) == 0x100000388ull);
    CHECK(memcmp(p + 0x8050,
                 "\0_hello_msg\0_hello_descriptor\0_hello_count\0_helper\0_main\0",
                 57) == 0);
    CHECK(zero_range(p, 0x8089, 0x8090));
    CHECK(rdbe32(p + 0x8090) == 0xfade0cc0u);
    CHECK(rdbe32(p + 0x8094) == 80);
    CHECK(rdbe32(p + 0x8098) == 1);
    CHECK(rdbe32(p + 0x809c) == 0 && rdbe32(p + 0x80a0) == 20);
    CHECK(rdbe32(p + 0x80a4) == 0xfade0c02u);
    CHECK(rdbe32(p + 0x80a8) == 57);
    CHECK(rdbe32(p + 0x80ac) == 0x00020000u && rdbe32(p + 0x80b0) == 2);
    CHECK(rdbe32(p + 0x80b4) == 57 && rdbe32(p + 0x80b8) == 44);
    CHECK(rdbe32(p + 0x80bc) == 0 && rdbe32(p + 0x80c0) == 0);
    CHECK(rdbe32(p + 0x80c4) == 0x8090);
    CHECK(p[0x80c8] == 32 && p[0x80c9] == 2 && p[0x80ca] == 0 && p[0x80cb] == 12);
    CHECK(rdbe32(p + 0x80cc) == 0);
    CHECK(memcmp(p + 0x80d0, "tandem.arm64", 13) == 0);
    CHECK(zero_range(p, 0x80dd, 0x80e0));
}

static void test_refusals(void) {
    IrModule *m = ir_parse_module(
        "module {\n"
        "  declare @write(i32, ptr, i64) -> i64\n"
        "  func @main() -> i64 {\n"
        "  entry:\n"
        "    %0 = const i32 1\n"
        "    %1 = const ptr null\n"
        "    %2 = const i64 0\n"
        "    %3 = call @write(i32 %0, ptr %1, i64 %2) -> i64\n"
        "    ret i64 %3\n"
        "  }\n"
        "}\n",
        &(IrParseError){0});
    CHECK(m != NULL);
    if (m) {
        Buf out;
        buf_init(&out);
        char err[256] = {0};
        CHECK(!arm64_macho_exec_build(m, "main", &out, err, sizeof err));
        CHECK(strstr(err, "undefined symbol _write") != NULL);
        free(out.data);
        ir_module_free(m);
    }
}

int main(int argc, char **argv) {
    IrParseError pe;
    IrModule *m = ir_parse_module(HELLO_IR, &pe);
    CHECK(m != NULL);
    if (!m) return 1;
    Buf first;
    buf_init(&first);
    char err[256] = {0};
    CHECK(arm64_macho_exec_build(m, "main", &first, err, sizeof err));
    if (err[0]) fprintf(stderr, "arm64_macho_exec_test: %s\n", err);
    const unsigned char *p = (const unsigned char *)first.data;
    check_header_and_commands(p, first.len);
    check_text_and_data(p);
    check_symbols_and_signature(p);

    Buf second;
    buf_init(&second);
    char err2[256] = {0};
    CHECK(arm64_macho_exec_build(m, "main", &second, err2, sizeof err2));
    CHECK(second.len == first.len && memcmp(second.data, first.data, first.len) == 0);
    free(second.data);
    free(first.data);
    ir_module_free(m);

    test_refusals();
    if (argc > 1) {
        IrParseError pe2;
        IrModule *m2 = ir_parse_module(HELLO_IR, &pe2);
        char werr[256] = {0};
        CHECK(m2 && arm64_macho_exec_write(m2, "main", argv[1], werr, sizeof werr));
        if (werr[0]) fprintf(stderr, "arm64_macho_exec_test: %s\n", werr);
        if (m2) ir_module_free(m2);
    }

    if (failures) {
        fprintf(stderr, "arm64_macho_exec_tests: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("arm64_macho_exec_tests: %d checks passed\n", checks);
    return 0;
}
