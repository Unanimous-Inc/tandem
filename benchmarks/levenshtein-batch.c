/* A batch of Levenshtein distances: many pairs of a fixed length, summed.
 *
 * The C twin of benchmarks/levenshtein-batch.tdm.
 *
 *   cc -O2 benchmarks/levenshtein-batch.c -o levenshtein-batch-c
 *   ./levenshtein-batch-c [length] [pairs]
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define SEED_A 12345
#define SEED_B 777

static void make_string(char *out, int n, unsigned long seed) {
    static const char alphabet[] = "ACGT";
    unsigned long s = seed;
    for (int i = 0; i < n; i++) {
        s = (s * 16807UL) % 2147483647UL;
        out[i] = alphabet[(s >> 29) % 4];
    }
    out[n] = '\0';
}

static int distance_rows(const char *a, const char *b, int m, int n) {
    int *prev = malloc(sizeof(int) * (size_t)(n + 1));
    int *cur = malloc(sizeof(int) * (size_t)(n + 1));
    for (int j = 0; j <= n; j++) {
        prev[j] = j;
        cur[j] = 0;
    }
    for (int i = 1; i <= m; i++) {
        cur[0] = i;
        for (int j = 1; j <= n; j++) {
            int best = prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1);
            if (prev[j] + 1 < best) best = prev[j] + 1;
            if (cur[j - 1] + 1 < best) best = cur[j - 1] + 1;
            cur[j] = best;
        }
        int *swap = prev;
        prev = cur;
        cur = swap;
    }
    int result = prev[n];
    free(prev);
    free(cur);
    return result;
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
    int len = argc > 1 ? atoi(argv[1]) : 128;
    int pairs = argc > 2 ? atoi(argv[2]) : 32;

    char a64[65], b64[65];
    make_string(a64, 64, SEED_A);
    make_string(b64, 64, SEED_B);
    assert(distance_rows("kitten", "sitting", 6, 7) == 3);
    assert(distance_rows(a64, b64, 64, 64) == 36);

    char **as = malloc(sizeof(char *) * (size_t)pairs);
    char **bs = malloc(sizeof(char *) * (size_t)pairs);
    for (int i = 0; i < pairs; i++) {
        as[i] = malloc((size_t)len + 1);
        bs[i] = malloc((size_t)len + 1);
        make_string(as[i], len, SEED_A + (unsigned long)i * 7919UL);
        make_string(bs[i], len, SEED_B + (unsigned long)i * 104729UL);
    }

    long reps = bench_repeat();
    double t0 = now_ms();
    long long total = 0;
    for (long rep = 0; rep < reps; rep++) {
        total = 0;
        for (int i = 0; i < pairs; i++) total += distance_rows(as[i], bs[i], len, len);
        bench_barrier();
    }
    double ms = now_ms() - t0;

    printf("levenshtein-batch len=%d pairs=%d total=%lld\n", len, pairs, total);
    printf("elapsed: %.3f ms\n", ms);

    for (int i = 0; i < pairs; i++) {
        free(as[i]);
        free(bs[i]);
    }
    free(as);
    free(bs);
    return 0;
}
