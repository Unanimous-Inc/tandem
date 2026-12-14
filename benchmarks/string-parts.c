/* Builder shape: append the pieces into a growable buffer, then join once.
 *
 *   cc -O2 benchmarks/string-parts.c -o string-parts-c
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 200000;
    double t0 = now_ms();
    size_t cap = (size_t)n * 4 + 4, len = 0;
    char *buf = malloc(cap);
    for (long i = 0; i < n; i++) {
        memcpy(buf + len, "abcd", 4);
        len += 4;
    }
    buf[len] = '\0';
    double ms = now_ms() - t0;
    unsigned long h = 0;
    for (size_t i = 0; i < len; i++) h = (h * 131UL + (unsigned char)buf[i]) % 4294967296UL;
    printf("string-parts n=%ld length=%zu hash=%lu\n", n, len, h);
    printf("elapsed: %.3f ms\n", ms);
    free(buf);
    return 0;
}
