#define _GNU_SOURCE 1
/* Regex matching: n lines of text tested against one anchored pattern.
 *
 *   regex-match [n]       default 200000
 *
 * The C side is POSIX regcomp/regexec from the host libc, compiled once and run
 * per line: the regex a C programmer has, which is glibc's DFA/backtracking
 * engine. A runtime's own matcher has to be measured against that, not against
 * a hand-rolled literal scan. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <regex.h>
#include <stdint.h>

#include "bench-timer.h"

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 200000L;
    const char *pattern = "^([ab]+)c[0-9]{3}$";

    char *buf = malloc((size_t)n * 40 + 1);
    char **lines = malloc((size_t)n * sizeof(char *));
    if (!buf || !lines) return 2;
    uint32_t s = 12345;
    size_t at = 0;
    for (long i = 0; i < n; i++) {
        char *w = buf + at;
        lines[i] = w;
        long len = 8 + (long)(bench_rand(&s) % 12);
        for (long k = 0; k < len; k++) {
            uint32_t r = bench_rand(&s) % 100u;
            char c;
            if (r < 70) c = (char)('a' + bench_rand(&s) % 2u);
            else if (r < 80) c = (char)('0' + bench_rand(&s) % 10u);
            else c = (char)('d' + bench_rand(&s) % 20u);
            w[k] = c;
        }
        /* give a quarter of the lines the shape the pattern wants */
        if ((i & 3) == 0) {
            memcpy(w, "aabbba", 6);
            w[6] = 'c';
            w[7] = (char)('0' + (i % 10));
            w[8] = (char)('0' + ((i / 10) % 10));
            w[9] = (char)('0' + ((i / 100) % 10));
            w[10] = 0;
            len = 10;
        } else {
            w[len] = 0;
        }
        at += (size_t)len + 1;
    }

    regex_t re;
    if (regcomp(&re, pattern, REG_EXTENDED | REG_NOSUB) != 0) { printf("regcomp failed\n"); return 3; }

    int64_t t0 = bench_now_ns();
    long hits = 0;
    for (long i = 0; i < n; i++) {
        if (regexec(&re, lines[i], 0, NULL, 0) == 0) hits++;
    }

    char line[160];
    snprintf(line, sizeof line, "regex-match n=%ld hits=%ld", n, hits);
    bench_report(line, t0);
    regfree(&re);
    free(buf); free(lines);
    return 0;
}
