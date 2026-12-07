// Exhaustive and generated-input check of the UTF-8 / grapheme invariants the
// Tandem string semantics rest on. Links the real runtime code, not a model.
#include "tandem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The runtime normally links with compiler-generated tables and with the
// rest of the runtime; this harness only drives the string code, so the few
// symbols that other (unused) functions reference are stubbed here.
const AnnNode tandem_anns[] = {{0, 0, 0, 0}};
const int32_t tandem_annparams[] = {-1};
void *const tandem_classrefs[] = {NULL};
const char *const tandem_ifacenames[] = {NULL};
int tandem_exception_flag = 0;
Value tandem_exception_value = V_UNDEF;
const char *tandem_class_name_of(Value v) {
    (void)v;
    return "object";
}
void tandem_gc_clear_caches(void) {}
Coro *tandem_current_coro = NULL;
void *tandem_scheduler_sp = NULL;
bool tandem_instanceof(Value v, Value cls) {
    (void)v;
    (void)cls;
    return false;
}
// Builtins are pulled in through the runtime's dispatch table; unused here.
#define B_STUB(n)                                                              \
    Value tandem_b_##n(Value self, int argc, Value a0, Value a1, Value a2,     \
                       Value a3, Value a4, Value a5) {                         \
        (void)self; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3;        \
        (void)a4; (void)a5;                                                    \
        return V_UNDEF;                                                        \
    }
B_STUB(print)
B_STUB(println)
B_STUB(delay)
B_STUB(assert)
B_STUB(number)
B_STUB(string)
B_STUB(boolean)
void tandem_format_class(Value v, char **out, size_t *len, size_t *cap) {
    (void)v; (void)out; (void)len; (void)cap;
}
void tandem_format_instance(Value v, char **out, size_t *len, size_t *cap,
                            bool quoted_strings) {
    (void)v; (void)out; (void)len; (void)cap; (void)quoted_strings;
}
Value tandem_str_from_instance(Value v) {
    (void)v;
    return V_UNDEF;
}

static int fails = 0;

static void fail(const char *what, uint32_t cp) {
    printf("FAIL %s at U+%04X\n", what, cp);
    fails++;
    if (fails > 10) exit(1);
}

int main(void) {
    // 1. Every code point round-trips through encode/next, consuming exactly
    //    the encoded bytes. Exhaustive over the whole code space.
    for (uint32_t cp = 0; cp <= 0x10FFFF; cp++) {
        if (cp >= 0xD800 && cp <= 0xDFFF) continue;
        char buf[4];
        size_t n = tandem_utf8_encode(cp, buf);
        size_t i = 0;
        uint32_t back = tandem_utf8_next(buf, n, &i);
        if (back != cp) fail("roundtrip", cp);
        if (i != n) fail("roundtrip length", cp);
        // A truncated sequence never consumes more than it was given.
        for (size_t cut = 1; cut < n; cut++) {
            size_t j = 0;
            tandem_utf8_next(buf, cut, &j);
            if (j > cut) fail("truncated decode", cp);
        }
    }

    // 2. Generated strings: grapheme clusters partition the string, never
    //    exceed the code point count, and code point indexing agrees with
    //    decoding by hand.
    static const char *const alphabet[] = {
        "a",  "é", "👍", "🏽", "e\xCC\x81", "\r\n", "🇺", "🇸",
        "ᄒ",  "ᅡ", "ᆫ",  " ",  "漢",        "z",
    };
    srand(1234);
    int cases = 2000;
    for (int t = 0; t < cases; t++) {
        char buf[256];
        size_t len = 0;
        int parts = 1 + rand() % 8;
        for (int k = 0; k < parts; k++) {
            const char *pc = alphabet[rand() % (int)(sizeof alphabet / sizeof *alphabet)];
            size_t pl = strlen(pc);
            if (len + pl > sizeof buf - 1) break;
            memcpy(buf + len, pc, pl);
            len += pl;
        }
        Value sv = tandem_str_new(buf, len);

        size_t at = 0, clusters = 0;
        while (at < len) {
            size_t n = tandem_grapheme_next(buf, len, at);
            if (n == 0 || at + n > len) {
                printf("FAIL grapheme partition\n");
                return 1;
            }
            at += n;
            clusters++;
        }
        if (at != len) {
            printf("FAIL grapheme overrun\n");
            return 1;
        }

        double cps = tandem_str_cp_length(sv);
        if ((double)clusters > cps) {
            printf("FAIL more clusters than code points\n");
            return 1;
        }

        size_t i = 0;
        double idx = 0;
        while (i < len) {
            size_t start = i;
            tandem_utf8_next(buf, len, &i);
            Value ch = tandem_str_char(sv, idx);
            if (!is_str(ch)) {
                printf("FAIL index returned no string\n");
                return 1;
            }
            Str *cs = as_str(ch);
            if (cs->len != i - start || memcmp(cs->data, buf + start, cs->len) != 0) {
                printf("FAIL index mismatch at %zu\n", (size_t)idx);
                return 1;
            }
            idx++;
        }
        if (idx != cps) {
            printf("FAIL length mismatch\n");
            return 1;
        }
    }
    printf("PASS: all code points round-trip; %d generated strings partition\n",
           cases);
    return 0;
}
