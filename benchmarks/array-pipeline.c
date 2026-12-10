#include <stdio.h>
#include <stdlib.h>
#include <time.h>
// The semantic translation of `xs.map(...).filter(...).reduce(...)`: three
// passes with the two intermediate arrays, not one fused loop.
static double map(double x) { return x * 2; }
static int keep(double x) { return (int)x % 3 == 0; }

int main(void) {
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    int n = 300000;
    double *xs = malloc(sizeof(double) * n);
    for (int i = 0; i < n; i++) xs[i] = i;

    double *mapped = malloc(sizeof(double) * n);
    int nm = 0;
    for (int i = 0; i < n; i++) mapped[nm++] = map(xs[i]);

    double *kept = malloc(sizeof(double) * n);
    int nk = 0;
    for (int i = 0; i < nm; i++)
        if (keep(mapped[i])) kept[nk++] = mapped[i];

    double total = 0;
    for (int i = 0; i < nk; i++) total += kept[i];

    printf("%.0f\n", total);
    free(xs);
    free(mapped);
    free(kept);
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ms = (b.tv_sec - a.tv_sec) * 1000.0 + (b.tv_nsec - a.tv_nsec) / 1e6;
    printf("elapsed: %.2f ms\n", ms);
    return 0;
}
