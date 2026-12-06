#include <stdio.h>
#include <stdlib.h>
#include <time.h>
typedef struct { double x, y; } Particle;
static void step(Particle *p) { p->x += p->y; p->y *= 0.99; }
int main(void) {
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    int n = 200000;
    Particle *ps = malloc(sizeof(Particle) * n);
    for (int i = 0; i < n; i++) { ps[i].x = i; ps[i].y = 1; }
    for (int k = 0; k < 10; k++) {
        for (int i = 0; i < n; i++) step(&ps[i]);
    }
    double total = 0;
    for (int i = 0; i < n; i++) total += ps[i].x;
    printf("%.0f\n", total);
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ms = (b.tv_sec - a.tv_sec) * 1000.0 + (b.tv_nsec - a.tv_nsec) / 1e6;
    printf("elapsed: %.2f ms\n", ms);
    return 0;
}
