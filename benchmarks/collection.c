/* Collection pipeline: map, filter, map to strings, join, over a million
 * elements.
 *
 * The C twin of benchmarks/collection.tdm. Generating the input is outside the
 * timed region in both, as is the sum and the hash; the timed region is the
 * three passes over the array plus the join. Strings are formatted into a
 * growable buffer, which is what C does when it joins.
 *
 *   cc -O2 benchmarks/collection.c -o collection-c
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void make_ints(long long *xs, int n) {
    unsigned long s = 12345;
    for (int i = 0; i < n; i++) {
        s = (s * 16807UL) % 2147483647UL;
        xs[i] = (long long)(s % 1000003UL);
    }
}

static unsigned long hash_text(const char *text) {
    unsigned long h = 0;
    for (const char *p = text; *p; p++) {
        h = (h * 131UL + (unsigned long)(unsigned char)*p) % 4294967296UL;
    }
    return h;
}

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
    int N = argc > 1 ? atoi(argv[1]) : 50000;
    assert(hash_text("abc") == 1677554UL);

    long long *xs = malloc(sizeof(long long) * N);
    long long *mapped = malloc(sizeof(long long) * N);
    long long *kept = malloc(sizeof(long long) * N);
    make_ints(xs, N);

    long reps = bench_repeat();
    int nk = 0;
    char *joined = NULL;
    double t0 = now_ms();

    for (long rep = 0; rep < reps; rep++) {
        free(joined);
        for (int i = 0; i < N; i++) mapped[i] = xs[i] * 3 + 1;
        nk = 0;
        for (int i = 0; i < N; i++) {
            if (mapped[i] % 7 == 0) kept[nk++] = mapped[i];
        }
        size_t cap = (size_t)nk * 8;
        joined = malloc(cap);
        size_t len = 0;
        for (int i = 0; i < nk; i++) {
            char buf[24];
            int w = snprintf(buf, sizeof buf, "%lld", kept[i]);
            if (len + (size_t)w + 2 > cap) {
                while (len + (size_t)w + 2 > cap) cap *= 2;
                joined = realloc(joined, cap);
            }
            if (i > 0) joined[len++] = ',';
            memcpy(joined + len, buf, (size_t)w);
            len += (size_t)w;
        }
        joined[len] = '\0';
        bench_barrier();
    }
    double ms = now_ms() - t0;

    long long sum = 0;
    for (int i = 0; i < nk; i++) sum += kept[i];

    printf("collection n=%d kept=%d sum=%lld length=%zu hash=%lu\n", N, nk, sum,
           strlen(joined), hash_text(joined));
    printf("elapsed: %.3f ms\n", ms);

    free(joined);
    free(kept);
    free(mapped);
    free(xs);
    return 0;
}
