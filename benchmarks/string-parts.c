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

static long bench_repeat(void) {
    const char *s = getenv("BENCH_REPEAT");
    long r = s ? atol(s) : 1;
    return r > 0 ? r : 1;
}

static void bench_barrier(void) {
#if defined(__GNUC__) || defined(__clang__)
    __asm__ __volatile__("" ::: "memory");
#endif
}

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 200000;
    long reps = bench_repeat();
    double t0 = now_ms();
    char *buf = NULL;
    size_t len = 0;
    for (long rep = 0; rep < reps; rep++) {
        free(buf);
        size_t cap = (size_t)n * 4 + 4;
        len = 0;
        buf = malloc(cap);
        for (long i = 0; i < n; i++) {
            memcpy(buf + len, "abcd", 4);
            len += 4;
        }
        buf[len] = '\0';
        bench_barrier();
    }
    double ms = now_ms() - t0;
    unsigned long h = 0;
    for (size_t i = 0; i < len; i++) h = (h * 131UL + (unsigned char)buf[i]) % 4294967296UL;
    printf("string-parts n=%ld length=%zu hash=%lu\n", n, len, h);
    printf("elapsed: %.3f ms\n", ms);
    free(buf);
    return 0;
}
