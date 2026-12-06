#include <stdio.h>
#include <stdlib.h>
#include <time.h>
int main(void) {
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    size_t cap = 64, len = 0;
    char *s = malloc(cap);
    for (int i = 0; i < 20000; i++) {
        if (len + 2 > cap) { cap *= 2; s = realloc(s, cap); }
        s[len++] = (char)('0' + i % 10);
    }
    printf("%zu\n", len);
    clock_gettime(CLOCK_MONOTONIC, &b);
    double ms = (b.tv_sec - a.tv_sec) * 1000.0 + (b.tv_nsec - a.tv_nsec) / 1e6;
    printf("elapsed: %.2f ms\n", ms);
    return 0;
}
