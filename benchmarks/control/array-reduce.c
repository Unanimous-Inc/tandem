#define _GNU_SOURCE 1
/* Array iteration and reduction: one pass over n doubles computing a sum and a
 * maximum.
 *
 *   array-reduce [n]      default 4000000
 *
 * The array is built outside the timer. This is the shape nbody and collection
 * have underneath them: a loop over a flat numeric array with no allocation in
 * it, where a typed loop in a dynamic language has to stop boxing to compete. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#include "bench-timer.h"

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 4000000L;
    long passes = argc > 2 ? atol(argv[2]) : 1L;
    double *xs = malloc((size_t)n * sizeof *xs);
    if (!xs) return 2;
    uint32_t s = 12345;
    for (long i = 0; i < n; i++) xs[i] = (double)(bench_rand(&s) % 100000u) / 1024.0;

    int64_t t0 = bench_now_ns();
    double sum = 0, max = -1e300;
    for (long pass = 0; pass < passes; pass++) {
        for (long i = 0; i < n; i++) {
            double v = xs[i];
            sum += v;
            if (v > max) max = v;
        }
    }

    char line[160];
    snprintf(line, sizeof line, "array-reduce n=%ld passes=%ld sum=%.0f max=%.3f", n, passes, sum, max);
    bench_report(line, t0);
    free(xs);
    return 0;
}
