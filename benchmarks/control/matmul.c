#define _GNU_SOURCE 1
/* Matrix multiply: two n x n double matrices, the textbook i-j-k triple loop.
 *
 *   matmul [n]            default 320
 *
 * The C side is the plain triple loop a C programmer writes first. -O2 does not
 * block or reorder it, so this row measures the loop the source says, not what
 * a tuned BLAS would do. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#include "bench-timer.h"

int main(int argc, char **argv) {
    int n = argc > 1 ? atoi(argv[1]) : 320;
    size_t sz = (size_t)n * (size_t)n;
    double *a = malloc(sz * sizeof *a), *b = malloc(sz * sizeof *b), *c = malloc(sz * sizeof *c);
    if (!a || !b || !c) return 2;
    uint32_t s = 12345;
    for (size_t i = 0; i < sz; i++) { a[i] = (double)(bench_rand(&s) % 1000u) / 1000.0; }
    for (size_t i = 0; i < sz; i++) { b[i] = (double)(bench_rand(&s) % 1000u) / 1000.0; }

    int64_t t0 = bench_now_ns();
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < n; j++) {
            double acc = 0;
            for (int k = 0; k < n; k++) acc += a[(size_t)i * n + k] * b[(size_t)k * n + j];
            c[(size_t)i * n + j] = acc;
        }
    }
    double sum = 0;
    for (size_t i = 0; i < sz; i++) sum += c[i];

    char line[160];
    snprintf(line, sizeof line, "matmul n=%d sum=%.0f", n, sum);
    bench_report(line, t0);
    free(a); free(b); free(c);
    return 0;
}
