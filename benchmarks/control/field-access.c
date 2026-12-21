#define _GNU_SOURCE 1
/* Struct/field access in a loop: n particles, ten passes over them reading and
 * writing two fields, then a sum.
 *
 *   field-access [n]      default 200000
 *
 * The C side is the obvious struct array, contiguous in memory. A dynamic
 * language can only stay near it if a property read is an offset load rather
 * than a hash lookup, which is the whole point of this row. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#include "bench-timer.h"

typedef struct { double x, y; long id; } Particle;

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 200000L;
    Particle *ps = malloc((size_t)n * sizeof *ps);
    if (!ps) return 2;
    for (long i = 0; i < n; i++) { ps[i].x = (double)i; ps[i].y = 1.0; ps[i].id = i; }

    int64_t t0 = bench_now_ns();
    for (int k = 0; k < 10; k++) {
        for (long i = 0; i < n; i++) {
            Particle *p = &ps[i];
            p->x += p->y;
            p->y *= 0.99;
        }
    }
    double total = 0;
    for (long i = 0; i < n; i++) total += ps[i].x + (double)ps[i].id;

    char line[160];
    snprintf(line, sizeof line, "field-access n=%ld total=%.0f", n, total);
    bench_report(line, t0);
    free(ps);
    return 0;
}
