/* Levenshtein edit distance with the full (m+1) x (n+1) matrix.
 *
 * The C twin of benchmarks/levenshtein-matrix.tdm: same LCG, same strings, same
 * asserts, same rounds, same output line. Distances are ints here, which is the
 * ordinary C choice; Tandem has one number type and uses doubles.
 *
 *   cc -O2 benchmarks/levenshtein-matrix.c -o levenshtein-matrix-c
 *   ./levenshtein-matrix-c [length] [rounds]
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

static int distance(const char *a, const char *b) {
    int m = (int)strlen(a);
    int n = (int)strlen(b);
    int *cells = malloc(sizeof(int) * (size_t)(m + 1) * (size_t)(n + 1));
    int stride = n + 1;
    /* d[i][j] lives at cells[i * (n + 1) + j] */
#define D(i, j) cells[(size_t)(i) * (size_t)stride + (size_t)(j)]
    for (int i = 0; i <= m; i++) D(i, 0) = i;
    for (int j = 0; j <= n; j++) D(0, j) = j;
    for (int i = 1; i <= m; i++) {
        for (int j = 1; j <= n; j++) {
            int best = D(i - 1, j - 1) + (a[i - 1] == b[j - 1] ? 0 : 1);
            if (D(i - 1, j) + 1 < best) best = D(i - 1, j) + 1;
            if (D(i, j - 1) + 1 < best) best = D(i, j - 1) + 1;
            D(i, j) = best;
        }
    }
    int result = D(m, n);
#undef D
    free(cells);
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
    int n = argc > 1 ? atoi(argv[1]) : 512;
    int rounds = argc > 2 ? atoi(argv[2]) : 1;

    char a64[65], b64[65];
    make_string(a64, 64, SEED_A);
    make_string(b64, 64, SEED_B);

    assert(distance("kitten", "sitting") == 3);
    assert(distance("book", "back") == 2);
    assert(distance("", "") == 0);
    assert(distance("", "abc") == 3);
    assert(distance(a64, b64) == 36);
    assert(distance(a64, a64) == 0);

    char *a = malloc((size_t)n + 1);
    char *b = malloc((size_t)n + 1);
    make_string(a, n, SEED_A);
    make_string(b, n, SEED_B);

    long reps = bench_repeat();
    double t0 = now_ms();
    long long total = 0;
    for (long rep = 0; rep < reps; rep++) {
        total = 0;
        for (int r = 0; r < rounds; r++) total += distance(a, b);
        bench_barrier();
    }
    double ms = now_ms() - t0;

    printf("levenshtein-matrix n=%d rounds=%d distance=%lld total=%lld\n", n,
           rounds, total / rounds, total);
    printf("elapsed: %.3f ms\n", ms);

    free(a);
    free(b);
    return 0;
}
