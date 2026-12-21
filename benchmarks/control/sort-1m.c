#define _GNU_SOURCE 1
/* Sorting a million integers: fill from the Park-Miller generator (outside the
 * timer), sort, checksum.
 *
 *   sort-1m [n]           default 1000000
 *
 * The C side calls qsort with an int comparator. That is the generic library
 * sort a C programmer reaches for, and the brief's point stands: it compares
 * through a function pointer and moves elements by byte count. A production
 * sort in a runtime may legitimately do better than this, and this row is where
 * that has to show rather than be claimed. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#include "bench-timer.h"

static int cmp_int(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 1000000L;
    int *xs = malloc((size_t)n * sizeof *xs);
    if (!xs) return 2;
    uint32_t s = 12345;
    for (long i = 0; i < n; i++) xs[i] = (int)(bench_rand(&s) % 1000000u);

    int64_t t0 = bench_now_ns();
    qsort(xs, (size_t)n, sizeof *xs, cmp_int);
    double sum = 0;
    for (long i = 0; i < n; i++) sum += (double)xs[i] * (double)(i % 7);

    char line[160];
    snprintf(line, sizeof line, "sort-1m n=%ld first=%d last=%d sum=%.0f",
             n, xs[0], xs[n - 1], sum);
    bench_report(line, t0);
    free(xs);
    return 0;
}
