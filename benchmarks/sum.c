#include <stdio.h>
#include <time.h>
int main(void) {
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    double total = 0;
    for (double i = 1; i <= 3000000; i++) total += i;
    printf("%.0f\n", total);
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ms = (b.tv_sec - a.tv_sec) * 1000.0 + (b.tv_nsec - a.tv_nsec) / 1e6;
    printf("elapsed: %.2f ms\n", ms);
    return 0;
}
