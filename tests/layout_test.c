// Pins the own backend's tagged-value encoding and aggregate layouts against
// the runtime's own definitions (runtime/tandem.h, runtime/layout.h) and
// against the emitted machine code of compiler/x64_layout.c.
//
// The gen_* functions are in the assembly tests/layout-tests.sh builds from
// tests/layout_gen.c. The x64_* stubs exist only so this test can link
// x64_layout.c for the layout-arithmetic queries; the emitted code tested here
// is the assembly linked beside it.

#include "tandem.h"

#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "x64_layout.h"

// ---- backend line-emitter stubs (unused by the layout queries) -----------

void x64_line(X64Ctx *ctx, const char *fmt, ...) {
    (void)ctx;
    (void)fmt;
}
void x64_load_slot(X64Ctx *ctx, IrVal v, const char *reg) {
    (void)ctx;
    (void)v;
    (void)reg;
}
void x64_store_slot(X64Ctx *ctx, IrVal v, const char *reg) {
    (void)ctx;
    (void)v;
    (void)reg;
}
int x64_new_label(X64Ctx *ctx) { return ctx->label_seq++; }

// ---- generated machine code ----------------------------------------------

extern uint64_t gen_box_f64(double d);
extern double gen_unbox_f64(uint64_t v);
extern uint64_t gen_box_int(uint64_t i);
extern uint64_t gen_is_num(uint64_t v);
extern uint64_t gen_is_double(uint64_t v);
extern uint64_t gen_is_int(uint64_t v);
extern uint64_t gen_tag_of(uint64_t v);
extern uint64_t gen_tag_ptr(void *p);
extern void *gen_untag_ptr(uint64_t v);
extern void *gen_field_ptr(void *inst, uint64_t idx);
extern void *gen_elem_ptr(void *data, uint64_t idx);
extern uint64_t gen_inst_bytes(uint64_t n);
extern uint64_t gen_tuple_bytes(uint64_t n);
extern uint64_t gen_array_packed_bytes(uint64_t n);
extern uint64_t gen_str_bytes(uint64_t n);

static int failures = 0;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            failures++;                                                        \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                        \
            printf(__VA_ARGS__);                                               \
            printf("\n");                                                      \
        }                                                                      \
    } while (0)

static double double_of(uint64_t v) {
    double d;
    memcpy(&d, &v, 8);
    return d;
}

static void check_value(uint64_t v, const char *what) {
    uint32_t tag = (uint32_t)(v >> 48);
    bool expect_num = !(tag >= 0x7FF9u && tag <= 0x7FFCu);
    bool expect_double = tag < 0x7FF9u || tag > 0x7FFDu;
    CHECK((bool)gen_is_num(v) == expect_num, "gen_is_num %s: %llx", what,
          (unsigned long long)v);
    CHECK((bool)tdm_is_num(v) == expect_num, "tdm_is_num %s: %llx", what,
          (unsigned long long)v);
    CHECK((bool)gen_is_double(v) == expect_double, "gen_is_double %s: %llx",
          what, (unsigned long long)v);
    CHECK((bool)gen_is_int(v) == (tag == 0x7FFDu), "gen_is_int %s: %llx", what,
          (unsigned long long)v);
    CHECK(gen_tag_of(v) == (uint64_t)tag, "gen_tag_of %s: %llx", what,
          (unsigned long long)v);
    // The runtime's predicates and the shared ones are one implementation.
    CHECK(is_num(v) == tdm_is_num(v), "is_num delegates %s", what);
    CHECK(is_int(v) == tdm_is_int(v), "is_int delegates %s", what);
    CHECK(is_double(v) == tdm_is_double(v), "is_double delegates %s", what);
    CHECK(is_imm(v) == tdm_is_imm(v), "is_imm delegates %s", what);
    CHECK(is_ptr(v) == tdm_is_ptr(v), "is_ptr delegates %s", what);
    CHECK(is_sstr(v) == tdm_is_sstr(v), "is_sstr delegates %s", what);
}

static void test_value_encoding(void) {
    double doubles[] = {0.0,      -0.0,       1.0,        -1.0,    1.5,
                        -2.25,    3.141592653589793, 1e300, -1e300, 4.9e-324,
                        2.2250738585072014e-308, 1.0 / 0.0, -1.0 / 0.0, NAN};
    for (size_t k = 0; k < sizeof doubles / sizeof doubles[0]; k++) {
        uint64_t v = tdm_from_double(doubles[k]);
        check_value(v, "double");
        CHECK(gen_box_f64(doubles[k]) == v, "gen_box_f64 %zu", k);
    }
    // Every NaN bit pattern must come out canonical, including payloads whose
    // top 16 bits sit in the tag run.
    uint64_t nan_patterns[] = {0x7FF8000000000000ULL, 0x7FF9000000000001ULL,
                               0x7FFAFFFFFFFFFFFFULL, 0x7FFB123456789ABCULL,
                               0x7FFC000000000001ULL, 0xFFF9000000000001ULL,
                               0xFFFFFFFFFFFFFFFFULL};
    for (size_t k = 0; k < sizeof nan_patterns / sizeof nan_patterns[0]; k++) {
        double d = double_of(nan_patterns[k]);
        CHECK(d != d, "pattern %zu is NaN", k);
        CHECK(gen_box_f64(d) == CANON_NAN, "NaN canonical %zu: %llx", k,
              (unsigned long long)gen_box_f64(d));
        CHECK(tdm_from_double(d) == CANON_NAN, "tdm NaN canonical %zu", k);
        check_value(gen_box_f64(d), "canonical nan");
    }

    // Integers across the whole 48-bit payload range, including both ends.
    int64_t ints[] = {0,
                      1,
                      -1,
                      42,
                      -42,
                      INT_PAYLOAD_MIN,
                      INT_PAYLOAD_MAX,
                      INT_PAYLOAD_MIN + 1,
                      INT_PAYLOAD_MAX - 1,
                      (int64_t)1 << 40,
                      -((int64_t)1 << 40)};
    for (size_t k = 0; k < sizeof ints / sizeof ints[0]; k++) {
        uint64_t v = tdm_from_int(ints[k]);
        check_value(v, "int");
        CHECK((bool)gen_is_int(v), "gen_is_int value");
        CHECK((bool)gen_is_num(v), "int is a number");
        CHECK(gen_unbox_f64(v) == (double)ints[k], "gen_unbox_f64 %lld",
              (long long)ints[k]);
        CHECK(gen_box_int((uint64_t)ints[k]) == v, "gen_box_int %lld",
              (long long)ints[k]);
        CHECK(to_int(v) == ints[k], "runtime to_int %lld", (long long)ints[k]);
        CHECK(int_fits(ints[k]), "runtime int_fits %lld", (long long)ints[k]);
    }
    CHECK(!int_fits(INT_PAYLOAD_MAX + 1), "int_fits rejects 2^47");
    CHECK(!int_fits(INT_PAYLOAD_MIN - 1), "int_fits rejects -2^47-1");

    // Immediates, pointers and short strings.
    check_value(V_FALSE, "false");
    check_value(V_TRUE, "true");
    check_value(V_NULL, "null");
    check_value(V_UNDEF, "undefined");
    check_value(HOST_JSON, "host json");
    CHECK(V_FALSE == (TAG_IMM | 0), "V_FALSE encoding");
    CHECK(V_UNDEF == (TAG_IMM | 3), "V_UNDEF encoding");

    uint64_t tagged = gen_tag_ptr((void *)(uintptr_t)0x123456789ABULL);
    CHECK(is_ptr(tagged), "gen_tag_ptr sets TAG_PTR");
    CHECK(gen_untag_ptr(tagged) == (void *)(uintptr_t)0x123456789ABULL,
          "gen_untag_ptr round trip");
    CHECK(tagged == ptr_value((void *)(uintptr_t)0x123456789ABULL),
          "ptr_value agrees with gen_tag_ptr");

    const char *s5 = "hello";
    Value s = sstr_value(s5, 5);
    check_value(s, "sstr5");
    CHECK(is_sstr(s), "short string tag");
    CHECK(sstr_byte_len(s) == 5, "short string length");
    const char *s6 = "world!";
    check_value(sstr_value(s6, 6), "sstr6");

    // Every top-16 pattern classifies the same way in the test's independent
    // reading, the shared helper and the emitted code.
    for (uint32_t tag = 0; tag < 0x10000; tag++) {
        uint64_t v = (uint64_t)tag << 48;
        bool expect_num = !(tag >= 0x7FF9u && tag <= 0x7FFCu);
        if ((bool)tdm_is_num(v) != expect_num) {
            CHECK(false, "top16 %04x is_num", tag);
            break;
        }
        if (tag == 0x7FF9u || tag == 0x7FFAu || tag == 0x7FFBu ||
            tag == 0x7FFCu || tag == 0x7FFDu) {
            if ((bool)gen_is_num(v) != expect_num) {
                CHECK(false, "gen_is_num top16 %04x", tag);
                break;
            }
        }
    }
}

static void test_aggregate_layouts(void) {
    // The structs the runtime uses and the numbers the compiler computes must
    // be the same numbers.
    CHECK(sizeof(Obj) == OBJ_HEADER_BYTES, "sizeof(Obj) == %d", OBJ_HEADER_BYTES);
    CHECK(sizeof(Arr) == ARR_HEADER_BYTES, "sizeof(Arr) == %d", ARR_HEADER_BYTES);
    CHECK(sizeof(Inst) == OFF_INST_FIELDS, "sizeof(Inst) == %d", OFF_INST_FIELDS);
    CHECK(offsetof(Str, data) == STR_HEADER_BYTES, "Str.data == %d",
          STR_HEADER_BYTES);
    CHECK(offsetof(Str, data) == OFF_STR_DATA, "Str.data == OFF_STR_DATA");
    CHECK(offsetof(Arr, len) == OFF_ARR_LEN, "Arr.len");
    CHECK(offsetof(Arr, cap) == OFF_ARR_CAP, "Arr.cap");
    CHECK(offsetof(Arr, data) == OFF_ARR_DATA, "Arr.data");
    CHECK(offsetof(Inst, klass) == OFF_INST_KLASS, "Inst.klass");
    CHECK(offsetof(Inst, fields) == OFF_INST_FIELDS, "Inst.fields");

    void *base = (void *)(uintptr_t)0x7FFF00001000ULL;
    for (size_t i = 0; i < 32; i++) {
        CHECK(x64_layout_field_offset(i) ==
                  offsetof(Inst, fields) + VALUE_BYTES * i,
              "field offset %zu", i);
        CHECK(gen_field_ptr(base, i) ==
                  (void *)((char *)base + x64_layout_field_offset(i)),
              "gen_field_ptr %zu", i);
        CHECK(x64_layout_elem_offset(i) == VALUE_BYTES * i, "elem offset %zu", i);
        CHECK(gen_elem_ptr(base, i) == (void *)((char *)base + VALUE_BYTES * i),
              "gen_elem_ptr %zu", i);
    }

    // A field is aligned to its 8-byte slot: offset 16 for field 0, 24 for
    // field 1, and an instance never needs tail padding (16 + 8n is already a
    // multiple of 8).
    for (size_t n = 0; n < 16; n++) {
        uint64_t expect = offsetof(Inst, fields) + sizeof(Value) * n;
        CHECK(x64_layout_inst_bytes(n) == expect, "inst bytes %zu", n);
        CHECK(gen_inst_bytes(n) == expect, "gen_inst_bytes %zu", n);
        CHECK(tdm_inst_bytes(n) == sizeof(Inst) + sizeof(Value) * n,
              "tdm inst bytes %zu", n);
    }

    // A tuple is an array: its payload is n Value slots, stride 8.
    for (size_t n = 0; n < 16; n++) {
        CHECK(x64_layout_tuple_bytes(n) == 8 * n, "tuple bytes %zu", n);
        CHECK(gen_tuple_bytes(n) == 8 * n, "gen_tuple bytes %zu", n);
    }

    // A packed array's payload follows the 32-byte Arr header and the block is
    // rounded to 8; an unpacked array's element buffer is 8*cap bytes.
    for (size_t cap = 0; cap < 32; cap++) {
        size_t expect = ((sizeof(Arr) + sizeof(Value) * cap + 7) / 8) * 8;
        CHECK(x64_layout_array_packed_bytes(cap) == expect,
              "array packed bytes %zu", cap);
        CHECK(gen_array_packed_bytes(cap) == expect, "gen array packed %zu",
              cap);
        CHECK(x64_layout_elem_offset(cap) == cap * 8, "array stride %zu", cap);
    }

    // A heap Str is a 32-byte header, the bytes and a NUL, rounded to 8.
    for (size_t len = 0; len < 64; len++) {
        size_t expect = ((sizeof(Str) + len + 1 + 7) / 8) * 8;
        CHECK(x64_layout_str_bytes(len) == expect, "str bytes %zu", len);
        CHECK(gen_str_bytes(len) == expect, "gen str bytes %zu", len);
        CHECK(tdm_str_bytes(len) == expect, "tdm str bytes %zu", len);
    }

    // General alignment: the tail is padded up to the slot alignment only
    // when the size is not already a multiple of it.
    CHECK(x64_layout_align_up(0, 8) == 0, "align 0");
    CHECK(x64_layout_align_up(1, 8) == 8, "align 1");
    CHECK(x64_layout_align_up(8, 8) == 8, "align 8");
    CHECK(x64_layout_align_up(9, 8) == 16, "align 9");
    CHECK(tdm_field_offset(0) == 16, "field 0 at 16");
    CHECK(tdm_field_offset(1) == 24, "field 1 at 24");
}

int main(void) {
    test_value_encoding();
    test_aggregate_layouts();
    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("ok    tagged values and aggregate layouts\n");
    return 0;
}
