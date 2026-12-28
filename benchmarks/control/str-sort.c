#define _GNU_SOURCE 1
/* Sorting strings with the default compare: fill from the Park-Miller
 * generator (outside the timer), sort with qsort and strcmp, checksum.
 *
 *   str-sort [n]           default 300000
 *
 * The C side calls qsort with a strcmp comparator, the ordinary C answer for
 * an array of strings. This row is where a sort of string arrays has to show.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "bench-timer.h"

static const char *words[] = {"alpha", "beta", "gamma", "delta", "epsilon",
                              "zeta", "eta", "theta", "iota", "kappa",
                              "lambda", "mu"};

static int cmp_str(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 300000L;
    char **xs = malloc((size_t)n * sizeof *xs);
    if (!xs) return 2;
    uint32_t s = 12345;
    for (long i = 0; i < n; i++) {
        s = (uint32_t)(((uint64_t)s * 16807u) % 2147483647u);
        const char *a = words[s % 12];
        s = (uint32_t)(((uint64_t)s * 16807u) % 2147483647u);
        const char *b = words[s % 12];
        s = (uint32_t)(((uint64_t)s * 16807u) % 2147483647u);
        uint32_t k = s % 1000u;
        char buf[64];
        snprintf(buf, sizeof buf, "%s %s %u", a, b, k);
        xs[i] = strdup(buf);
    }

    int64_t t0 = bench_now_ns();
    qsort(xs, (size_t)n, sizeof *xs, cmp_str);
    uint64_t h = 0;
    for (long i = 0; i < n; i += 997) h = (h * 31 + strlen(xs[i])) % 1000000007ull;

    char line[256];
    snprintf(line, sizeof line, "str-sort n=%ld first=%s last=%s h=%llu", n,
             xs[0], xs[n - 1], (unsigned long long)h);
    bench_report(line, t0);
    for (long i = 0; i < n; i++) free(xs[i]);
    free(xs);
    return 0;
}
