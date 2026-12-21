#define _GNU_SOURCE 1
/* substring search: every non-overlapping occurrence of a 16-byte needle in a
 * haystack of n bytes, with the needle planted at a known spacing so both
 * programs must report the same count.
 *
 *   str-search [n]        default 4000000
 *
 * The C side calls memmem, which is the search a C programmer actually calls
 * and which glibc dispatches to hand-written SIMD. That is the honest bar:
 * beating a hand-rolled for-loop would mean nothing. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "bench-timer.h"

#define NEEL 16
#define CHUNK 2000
#define PLANT_EVERY 10 /* chunks */

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 4000000L;
    long reps = argc > 2 ? atol(argv[2]) : 1L;

    char *hay = malloc((size_t)n + 1);
    if (!hay) return 2;
    uint32_t s = 12345;
    for (long i = 0; i < n; i++) {
        /* 'a'..'y' only, so a run of 'z' cannot occur by accident. */
        hay[i] = (char)('a' + bench_rand(&s) % 25u);
    }
    for (long c = 1; c * CHUNK + NEEL < n; c += PLANT_EVERY) {
        memset(hay + (long)c * CHUNK, 'z', NEEL);
    }
    hay[n] = 0;

    static const char needle[NEEL + 1] = "zzzzzzzzzzzzzzzz";

    int64_t t0 = bench_now_ns();
    long found = 0;
    for (long pass = 0; pass < reps; pass++) {
        const char *p = hay;
        size_t left = (size_t)n;
        for (;;) {
            const char *hit = memmem(p, left, needle, NEEL);
            if (!hit) break;
            found++;
            size_t adv = (size_t)(hit - p) + NEEL;
            p += adv;
            left -= adv;
        }
    }

    char line[128];
    snprintf(line, sizeof line, "str-search n=%ld reps=%ld found=%ld", n, reps, found);
    bench_report(line, t0);
    free(hay);
    return 0;
}
