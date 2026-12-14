/* Maps and sets at scale, in C: an open-addressing string-keyed table and an
 * open-addressing integer set, which is what a C programmer writes for this.
 *
 * The default matches map-set.tdm's, which is 100,000 so that the whole suite
 * fits the CI benchmark budget while Tandem's Map is still a linear scan.
 *
 *   cc -O2 benchmarks/map-set.c -o map-set-c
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

typedef struct { char *key; long val; } Slot;

static unsigned long str_hash(const char *s) {
    unsigned long h = 1469598103934665603UL;
    for (; *s; s++) { h ^= (unsigned char)*s; h *= 1099511628211UL; }
    return h;
}

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 100000;
    double t0 = now_ms();

    size_t cap = 1u << 21;
    Slot *tab = calloc(cap, sizeof(Slot));
    unsigned long long *imes = calloc(cap, sizeof(unsigned long long));
    char *keys = malloc((size_t)n * 16);
    size_t keyat = 0;

    unsigned long s = 12345;
    long msize = 0;
    for (long i = 0; i < n; i++) {
        s = (s * 16807UL) % 2147483647UL;
        long k = (long)(s % 1000003UL);
        char *slot = keys + keyat;
        int w = snprintf(slot, 16, "k%ld", k);
        keyat += (size_t)w + 1;
        size_t at = str_hash(slot) & (cap - 1);
        while (tab[at].key) {
            if (strcmp(tab[at].key, slot) == 0) break;
            at = (at + 1) & (cap - 1);
        }
        if (!tab[at].key) { tab[at].key = slot; msize++; }
        tab[at].val = i;
    }

    long ssize = 0;
    s = 777;
    for (long i = 0; i < n; i++) {
        s = (s * 16807UL) % 2147483647UL;
        unsigned long long k = (unsigned long long)(s % 1000003UL) + 1;
        size_t at = (size_t)((k * 11400714819323198485ULL) >> 43) & (cap - 1);
        while (imes[at]) {
            if (imes[at] == k) break;
            at = (at + 1) & (cap - 1);
        }
        if (!imes[at]) { imes[at] = k; ssize++; }
    }

    long found = 0;
    s = 4242;
    for (long i = 0; i < n; i++) {
        s = (s * 16807UL) % 2147483647UL;
        char buf[16];
        snprintf(buf, sizeof buf, "k%ld", (long)(s % 1000003UL));
        size_t at = str_hash(buf) & (cap - 1);
        while (tab[at].key) {
            if (strcmp(tab[at].key, buf) == 0) { found++; break; }
            at = (at + 1) & (cap - 1);
        }
    }

    long hits = 0;
    s = 999;
    for (long i = 0; i < n; i++) {
        s = (s * 16807UL) % 2147483647UL;
        unsigned long long k = (unsigned long long)(s % 1000003UL) + 1;
        size_t at = (size_t)((k * 11400714819323198485ULL) >> 43) & (cap - 1);
        while (imes[at]) {
            if (imes[at] == k) { hits++; break; }
            at = (at + 1) & (cap - 1);
        }
    }

    double ms = now_ms() - t0;
    printf("map-set n=%ld size=%ld set=%ld found=%ld hits=%ld\n", n, msize, ssize, found, hits);
    printf("elapsed: %.3f ms\n", ms);
    free(tab); free(imes); free(keys);
    return 0;
}
