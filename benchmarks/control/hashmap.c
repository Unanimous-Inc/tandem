#define _GNU_SOURCE 1
/* Hash map insert + lookup: n string keys "k<i>" inserted with a value, then n
 * lookups, with the keys built outside the timer so the row measures the table.
 *
 *   hashmap [n]           default 300000
 *
 * The C side is the open-addressing table a C programmer writes for this job:
 * power-of-two capacity, linear probing, FNV-1a, keys stored as pointers into
 * the prebuilt key buffer. That is the shape a runtime's map has to beat. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "bench-timer.h"

typedef struct { const char *key; uint32_t hash; long val; } Slot;

#define BITS 20
#define CAP (1u << BITS)

static uint32_t fnv1a(const char *s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= (unsigned char)s[i]; h *= 16777619u; }
    return h;
}

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 300000L;

    unsigned *ids = malloc((size_t)n * sizeof(unsigned));
    char *keys = calloc((size_t)n * 12, 1);
    size_t *klen = malloc((size_t)n * sizeof(size_t));
    if (!ids || !keys || !klen) return 2;
    uint32_t s = 12345;
    for (long i = 0; i < n; i++) {
        ids[i] = bench_rand(&s) % 1000003u;
        klen[i] = (size_t)snprintf(keys + (size_t)i * 12, 12, "k%u", ids[i]);
    }

    Slot *slots = calloc(CAP, sizeof(Slot));
    if (!slots) return 2;

    int64_t t0 = bench_now_ns();
    for (long i = 0; i < n; i++) {
        const char *k = keys + (size_t)i * 12;
        size_t kl = klen[i];
        uint32_t h = fnv1a(k, kl);
        size_t at = h & (CAP - 1);
        while (slots[at].key) {
            if (slots[at].hash == h && memcmp(slots[at].key, k, kl) == 0) break;
            at = (at + 1) & (CAP - 1);
        }
        if (!slots[at].key) { slots[at].key = k; slots[at].hash = h; }
        slots[at].val = i;
    }
    long found = 0;
    for (long i = 0; i < n; i++) {
        const char *k = keys + (size_t)i * 12;
        size_t kl = klen[i];
        uint32_t h = fnv1a(k, kl);
        size_t at = h & (CAP - 1);
        while (slots[at].key) {
            if (slots[at].hash == h && memcmp(slots[at].key, k, kl) == 0) { found++; break; }
            at = (at + 1) & (CAP - 1);
        }
    }

    char line[160];
    snprintf(line, sizeof line, "hashmap n=%ld found=%ld", n, found);
    bench_report(line, t0);
    free(ids); free(keys); free(klen); free(slots);
    return 0;
}
