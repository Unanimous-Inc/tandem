#include <stdio.h>
#include <time.h>
// The semantic translation of the Tandem benchmark: a generator with its own
// state, resumed once per element, not a plain loop. The Tandem compiler
// resumes a visible generator directly, so this mirrors that (a next call,
// no per-step result allocation).
typedef struct {
    double n;
} Naturals;

static double naturals_next(Naturals *g) {
    double v = g->n;
    g->n += 1;
    return v;
}

int main(void) {
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    Naturals gen = {1};
    double total = 0;
    for (int count = 0; count < 200000; count++) {
        total += naturals_next(&gen);
    }
    printf("%.0f\n", total);
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ms = (b.tv_sec - a.tv_sec) * 1000.0 + (b.tv_nsec - a.tv_nsec) / 1e6;
    printf("elapsed: %.2f ms\n", ms);
    return 0;
}
