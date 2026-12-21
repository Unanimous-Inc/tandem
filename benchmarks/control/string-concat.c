#define _GNU_SOURCE 1
/* String concatenation churn: n freshly built strings, each folded into a
 * checksum and dropped.
 *
 *   string-concat [n]     default 200000
 *
 * The C side builds each string into its own allocation because that is what
 * the Tandem side has to do: a concatenation produces a new string, and the two
 * programs must do the same work. snprintf plus strlen is the idiomatic way to
 * build and measure one in C. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "bench-timer.h"

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 200000L;

    int64_t t0 = bench_now_ns();
    uint64_t h = 0;
    for (long i = 0; i < n; i++) {
        char buf[64];
        int len = snprintf(buf, sizeof buf, "item%ld-%ld", i, i * 3);
        char *s = malloc((size_t)len + 1);
        memcpy(s, buf, (size_t)len + 1);
        h = (h * 131u + (unsigned)strlen(s)) & 0xFFFFFFFFu;
        free(s);
    }

    char line[160];
    snprintf(line, sizeof line, "string-concat n=%ld hash=%lu", n, (unsigned long)h);
    bench_report(line, t0);
    return 0;
}
