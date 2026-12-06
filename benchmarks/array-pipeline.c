#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double map(double x) { return x * 2; }
static int keep(double x) { return (int)x % 3 == 0; }
int main(void) {
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    int n = 300000;
    double *xs = malloc(sizeof(double) * n);
    for (int i = 0; i < n; i++) xs[i] = i;
    double total = 0;
    for (int i = 0; i < n; i++) { double v = map(xs[i]); if (keep(v)) total += v; }
    printf("%.0f\n", total);
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ms = (b.tv_sec - a.tv_sec) * 1000.0 + (b.tv_nsec - a.tv_nsec) / 1e6;
    printf("elapsed: %.2f ms\n", ms);
    return 0;
}
