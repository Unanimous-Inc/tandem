// Runtime stubs and assertions for tests/x64_strcol_asm.c.
//
// The assembly emitted by x64_strcol.c is linked against these functions. The
// stubs implement just enough of the runtime entry points to tell a fast path
// from its fallback, and the runner builds the same object layouts the runtime
// uses (runtime/layout.h) to exercise both arms.

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint64_t Value;

#define TAG_IMM 0x7FF9000000000000ULL
#define TAG_PTR 0x7FFA000000000000ULL
#define TAG_SSTR 0x7FFB000000000000ULL
#define TAG_SSTR6 0x7FFC000000000000ULL
#define TAG_INT 0x7FFD000000000000ULL
#define MASK48 0x0000FFFFFFFFFFFFULL
#define V_TRUE (TAG_IMM | 1ULL)
#define V_UNDEF (TAG_IMM | 3ULL)
#define STR_ASCII 0x40000000u
#define SSTR_ASCII_BIT 0x0000010000000000ULL
#define SSTR_LEN_SHIFT 45

static Value ptr_value(const void *p) {
    return TAG_PTR | ((uint64_t)(uintptr_t)p & MASK48);
}
static Value box_double(double d) {
    Value v;
    memcpy(&v, &d, 8);
    return v;
}
static double unbox_double(Value v) {
    double d;
    memcpy(&d, &v, 8);
    return d;
}
static Value box_pair(int line, int col) {
    return 0xAAAA000000000000ULL | ((Value)(uint32_t)line << 32) |
           (uint32_t)col;
}

typedef struct {
    uint32_t tag; // 1
    uint32_t size;
    uint32_t len;
    uint32_t cap;
    uint64_t seek;
    uint32_t cplen;
    uint32_t pad;
    char data[64];
} FakeStr;

typedef struct {
    uint32_t tag; // 2
    uint32_t size;
    uint32_t len;
    uint32_t cap;
    Value *data;
    uint32_t flags;
    uint32_t pad;
} FakeArr;

static FakeStr make_str(const char *text, int ascii) {
    FakeStr s;
    memset(&s, 0, sizeof s);
    s.tag = 1;
    s.len = (uint32_t)strlen(text);
    s.cap = (ascii ? STR_ASCII : 0) | 64u;
    memcpy(s.data, text, s.len + 1);
    return s;
}
static FakeStr make_wide_str(const char *text) {
    FakeStr s = make_str(text, 0);
    s.cap = 64u; // no STR_ASCII: the code-point path
    return s;
}

static FakeArr make_arr(Value *data, uint32_t len, uint32_t cap) {
    FakeArr a;
    memset(&a, 0, sizeof a);
    a.tag = 2;
    a.len = len;
    a.cap = cap;
    a.data = data;
    return a;
}

static Value sstr_ascii(const char *text) {
    uint64_t w = 0;
    size_t n = strlen(text);
    memcpy(&w, text, n);
    return TAG_SSTR | (w & 0xFFFFFFFFFFULL) | ((uint64_t)n << SSTR_LEN_SHIFT) |
           SSTR_ASCII_BIT;
}

// ---- recorded calls -------------------------------------------------------

static int cp_length_calls;
static int cp_at_calls;
static int str_method_calls;
static uint32_t str_method_id;
static Value str_method_a0, str_method_a1;
static int str_method_argc;
static int note_write_calls;
static int push_calls;
static int index_get_calls, index_set_calls;
static Value index_last_idx, index_last_v;
static int last_line, last_col;

double tandem_str_cp_length(Value v) {
    (void)v;
    cp_length_calls++;
    return 99.0;
}
double tandem_str_cp_at(Value v, double idx) {
    (void)v;
    cp_at_calls++;
    return 2000.0 + idx;
}
Value tandem_str_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                        Value a2, Value a3, Value a4, Value a5) {
    (void)self;
    (void)a2;
    (void)a3;
    (void)a4;
    (void)a5;
    str_method_calls++;
    str_method_id = id;
    str_method_argc = argc;
    str_method_a0 = a0;
    str_method_a1 = a1;
    return 0x4242;
}
Value tandem_str_concat(Value a, Value b) {
    return 0xC0A0ULL | (a & 0xff) | ((b & 0xff) << 8);
}
int tandem_str_eq(Value a, Value b) { return a == b; }
int tandem_str_cmp(Value a, Value b) { return (int)a - (int)b; }
Value tandem_str_append(Value *slot, Value add) {
    *slot = add;
    return add;
}
void tandem_str_freeze(Value v) { (void)v; }
Value tandem_str_materialize(Value v) { return v; }

double tandem_array_length(Value arr) {
    FakeArr *a = (FakeArr *)(uintptr_t)(arr & MASK48);
    return (double)a->len;
}
Value tandem_index_get(Value arr, Value idx, int line, int col) {
    (void)arr;
    index_get_calls++;
    index_last_idx = idx;
    last_line = line;
    last_col = col;
    return box_pair(line, col);
}
void tandem_index_set(Value arr, Value idx, Value v, int line, int col) {
    (void)arr;
    index_set_calls++;
    index_last_idx = idx;
    index_last_v = v;
    last_line = line;
    last_col = col;
}
void tandem_array_push(Value arr, Value v) {
    push_calls++;
    FakeArr *a = (FakeArr *)(uintptr_t)(arr & MASK48);
    a->data[a->len++] = v;
}
void tandem_array_note_write(Value arr, Value v) {
    (void)arr;
    (void)v;
    note_write_calls++;
}

// ---- Map and Set direct entry points --------------------------------------

static int map_new_calls, set_new_calls;
static Value last_new_iter;
Value tandem_map_new(Value iterable) {
    map_new_calls++;
    last_new_iter = iterable;
    return 0x5A0000ULL | iterable;
}
Value tandem_map_get(Value map, Value key) { return 0x5A1000ULL | map | key; }
Value tandem_map_set(Value map, Value key, Value value) {
    return 0x5A2000ULL | map | key | value;
}
Value tandem_map_has(Value map, Value key) {
    return (map == 0x11 && key == 0x22) ? V_TRUE : TAG_IMM;
}
Value tandem_map_delete(Value map, Value key) {
    return (map == 0x11 && key == 0x22) ? V_TRUE : TAG_IMM;
}
Value tandem_map_size(Value map) { return box_double((double)(map & 0xff)); }
Value tandem_set_new(Value iterable) {
    set_new_calls++;
    last_new_iter = iterable;
    return 0x6B0000ULL | iterable;
}
Value tandem_set_add(Value set, Value value) {
    return 0x6B1000ULL | set | value;
}
Value tandem_set_has(Value set, Value value) {
    return (set == 0x33 && value == 0x44) ? V_TRUE : TAG_IMM;
}
Value tandem_set_delete(Value set, Value value) {
    return (set == 0x33 && value == 0x44) ? V_TRUE : TAG_IMM;
}
Value tandem_set_size(Value set) { return box_double((double)(set & 0xff)); }

// ---- generated wrappers ---------------------------------------------------

extern Value t_str_length(Value s);
extern Value t_str_charcode(Value s, Value i);
extern Value t_str_concat(Value a, Value b);
extern Value t_str_append(Value *slot, Value add);
extern void t_str_freeze(Value s);
extern Value t_str_materialize(Value s);
extern Value t_str_eq(Value a, Value b);
extern Value t_str_cmp(Value a, Value b);
extern Value t_arr_length(Value a);
extern Value t_arr_get(Value a, Value i, Value line, Value col);
extern void t_arr_set(Value a, Value i, Value v, Value line, Value col);
extern Value t_arr_push(Value a, Value v);
extern Value t_map_new(Value it);
extern Value t_map_get(Value m, Value k);
extern Value t_map_set(Value m, Value k, Value v);
extern Value t_map_has(Value m, Value k);
extern Value t_map_delete(Value m, Value k);
extern Value t_map_size(Value m);
extern Value t_set_new(Value it);
extern Value t_set_add(Value s, Value v);
extern Value t_set_has(Value s, Value v);
extern Value t_set_delete(Value s, Value v);
extern Value t_set_size(Value s);
extern Value t_index_get(Value a, Value i, Value line, Value col);
extern void t_index_set(Value a, Value i, Value v, Value line, Value col);
extern void t_array_push_direct(Value a, Value v);
extern Value t_char_method_direct(Value s, Value i);

static int fails;
static void check(bool cond, const char *what) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", what);
        fails++;
    }
}

int main(void) {
    FakeStr hello = make_str("hello", 1);
    Value hs = ptr_value(&hello);
    check(unbox_double(t_str_length(hs)) == 5.0, "ascii heap string length");
    check(cp_length_calls == 0, "ascii length stays inline");

    FakeStr wide = make_wide_str("abcdef");
    check(unbox_double(t_str_length(ptr_value(&wide))) == 99.0,
          "wide string length calls cp_length");
    check(cp_length_calls == 1, "cp_length called once");
    check(unbox_double(t_str_length(sstr_ascii("abc"))) == 3.0,
          "short ASCII string length");
    check(unbox_double(t_str_length(TAG_SSTR6 | 0x123456ULL)) == 99.0,
          "six-byte short string goes to cp_length");

    FakeStr abc = make_str("abc", 1);
    Value as = ptr_value(&abc);
    double d1 = unbox_double(t_str_charcode(as, box_double(1.0)));
    check(d1 == 98.0, "charCodeAt ASCII fast path");
    double dtr = unbox_double(t_str_charcode(as, box_double(-0.5)));
    check(dtr == 97.0, "charCodeAt truncates toward zero");
    double dw = unbox_double(t_str_charcode(ptr_value(&wide), box_double(1.0)));
    check(dw == 2001.0 && cp_at_calls == 1, "wide charCodeAt cp_at path");
    check(t_str_charcode(as, box_double(3.0)) == 0x4242,
          "charCodeAt out of range calls method");
    check(str_method_calls == 1 && str_method_id == 11 &&
              str_method_argc == 1 && str_method_a0 == box_double(3.0) &&
              str_method_a1 == V_UNDEF,
          "charCodeAt fallback arguments");
    check(t_str_charcode(as, ptr_value(&abc)) == 0x4242,
          "charCodeAt non-number calls method");

    Value data[8] = {10, 20, 30, 0, 0, 0, 0, 0};
    FakeArr arr = make_arr(data, 3, 8);
    Value av = ptr_value(&arr);
    check(t_arr_get(av, box_double(1.0), 7, 8) == 20, "array get fast path");
    check(t_arr_get(av, TAG_INT | 2, 7, 8) == 30,
          "array get tagged integer index");
    check(t_arr_get(av, box_double(-0.0), 7, 8) == 10,
          "array get negative zero");
    check(t_arr_get(av, box_double(1.5), 7, 8) == box_pair(7, 8) &&
              index_get_calls == 1,
          "array get fractional falls back");
    check(t_arr_get(av, box_double(3.0), 7, 8) == box_pair(7, 8) &&
              index_get_calls == 2,
          "array get past length falls back");
    check(t_arr_get(av, ptr_value(&abc), 7, 8) == box_pair(7, 8) &&
              index_get_calls == 3,
          "array get non-number falls back");
    check(t_arr_get(av, TAG_INT | ((uint64_t)(-1) & MASK48), 9, 10) ==
              box_pair(9, 10) && index_get_calls == 4,
          "array get negative tagged integer falls back");

    t_arr_set(av, box_double(1.0), 77, 3, 4);
    check(data[1] == 77 && index_set_calls == 0, "array set fast path");
    t_arr_set(av, box_double(5.0), 88, 3, 4);
    check(index_set_calls == 1 && index_last_v == 88 && last_line == 3 &&
              last_col == 4,
          "array set fallback carries line and column");

    Value pdata[8] = {1, 0, 0, 0, 0, 0, 0, 0};
    FakeArr parr = make_arr(pdata, 1, 4);
    int notes_before = note_write_calls;
    double np = unbox_double(t_arr_push(ptr_value(&parr), 0x222));
    check(np == 2.0 && pdata[1] == 0x222,
          "array push fast path grows in place");
    check(note_write_calls == notes_before + 1,
          "array push keeps payload flags");
    check(push_calls == 0, "array push fast path does not call the runtime");

    FakeArr full = make_arr(pdata, 1, 1);
    double fp = unbox_double(t_arr_push(ptr_value(&full), 0x333));
    check(fp == 2.0 && pdata[1] == 0x333 && push_calls == 1,
          "array push calls tandem_array_push when full");

    check(unbox_double(t_arr_length(av)) == 3.0, "array length fast path");
    check(t_str_concat(0x12, 0x34) == (0xC0A0 | 0x12 | (0x34 << 8)),
          "string concat marshals both args");
    Value slot = 0;
    Value ap = t_str_append(&slot, 0x777);
    check(ap == 0x777 && slot == 0x777, "string append stores through slot");
    check(t_str_materialize(0x89) == 0x89, "string materialize");
    t_str_freeze(0x89);
    check(t_str_eq(0x55, 0x55) == 1 && t_str_eq(0x55, 0x66) == 0,
          "string equality");
    check((int)t_str_cmp(5, 9) == -4, "string compare");

    check(t_map_new(0x71) == (0x5A0000ULL | 0x71) && map_new_calls == 1 &&
              last_new_iter == 0x71,
          "map new call");
    check(t_map_get(0x101, 0x2) == (0x5A1000ULL | 0x101 | 0x2), "map get call");
    check(t_map_set(0x1, 0x2, 0x4) == (0x5A2000ULL | 0x1 | 0x2 | 0x4),
          "map set call");
    check(t_map_has(0x11, 0x22) == V_TRUE, "map has call");
    check(t_map_delete(0x11, 0x22) == V_TRUE, "map delete call");
    check(unbox_double(t_map_size(0x103)) == 3.0, "map size call");
    check(t_set_new(0x72) == (0x6B0000ULL | 0x72) && set_new_calls == 1,
          "set new call");
    check(t_set_add(0x1, 0x3) == (0x6B1000ULL | 0x1 | 0x3), "set add call");
    check(t_set_has(0x33, 0x44) == V_TRUE, "set has call");
    check(t_set_delete(0x33, 0x44) == V_TRUE, "set delete call");
    check(unbox_double(t_set_size(0x104)) == 4.0, "set size call");

    // Direct runtime-call names intercepted by the same lowering: the fast
    // path must serve them and the slow path must still call the runtime.
    Value dd[8] = {41, 42, 43, 0, 0, 0, 0, 0};
    FakeArr darr = make_arr(dd, 3, 8);
    Value dv = ptr_value(&darr);
    int ig_before = index_get_calls;
    check(t_index_get(dv, box_double(2.0), 5, 6) == 43 &&
              index_get_calls == ig_before,
          "direct tandem_index_get fast path");
    check(t_index_get(dv, box_double(8.0), 5, 6) == box_pair(5, 6) &&
              index_get_calls == ig_before + 1,
          "direct tandem_index_get fallback");
    t_index_set(dv, box_double(0.0), 9, 2, 3);
    check(dd[0] == 9, "direct tandem_index_set fast path");
    Value pd[8] = {7, 0, 0, 0, 0, 0, 0, 0};
    FakeArr pdarr = make_arr(pd, 1, 4);
    int notes0 = note_write_calls;
    t_array_push_direct(ptr_value(&pdarr), 0x444);
    check(pdarr.len == 2 && pd[1] == 0x444 &&
              note_write_calls == notes0 + 1 && push_calls == 1,
          "direct tandem_array_push fast path");

    FakeStr mabc = make_str("abc", 1);
    int sm_calls = str_method_calls;
    check(unbox_double(t_char_method_direct(ptr_value(&mabc), box_double(1.0))) ==
              98.0 &&
              str_method_calls == sm_calls,
          "tandem_str_method charCodeAt fast path");
    check(t_char_method_direct(ptr_value(&mabc), box_double(9.0)) == 0x4242 &&
              str_method_calls == sm_calls + 1,
          "tandem_str_method charCodeAt fallback");

    if (fails) {
        fprintf(stderr, "%d failure(s)\n", fails);
        return 1;
    }
    puts("x64_strcol: all assertions passed");
    return 0;
}
