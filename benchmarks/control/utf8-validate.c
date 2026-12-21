#define _GNU_SOURCE 1
/* UTF-8 validation: walk a text of n code points and check every sequence is a
 * well-formed UTF-8 encoding of a Unicode scalar.
 *
 *   utf8-validate [n]     default 2000000
 *
 * This is the shape a parser meets when text arrives from a socket: bytes in,
 * a yes/no out. The C side walks bytes and decodes; the Tandem side walks a
 * runtime string, whose code points the runtime has already decoded, so it
 * checks scalar ranges rather than continuation bytes. The row's README entry
 * says so: the two are the same property, not the same instruction count. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "bench-timer.h"

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 2000000L;

    unsigned char *buf = malloc((size_t)n * 4 + 4);
    if (!buf) return 2;
    size_t len = 0;
    uint32_t s = 12345;
    for (long i = 0; i < n; i++) {
        uint32_t r = bench_rand(&s) % 100u;
        if (r < 70) {
            buf[len++] = (unsigned char)('a' + bench_rand(&s) % 26u);
        } else if (r < 85) {
            buf[len++] = 0xC3; buf[len++] = 0xA9;               /* U+00E9 */
        } else if (r < 95) {
            buf[len++] = 0xE2; buf[len++] = 0x82; buf[len++] = 0xAC; /* U+20AC */
        } else {
            buf[len++] = 0xF0; buf[len++] = 0x9F; buf[len++] = 0x98; buf[len++] = 0x80;
        }
    }

    int64_t t0 = bench_now_ns();
    long cps = 0;
    int valid = 1;
    size_t i = 0;
    while (i < len) {
        unsigned char c = buf[i];
        size_t need;
        uint32_t cp, min;
        if (c < 0x80) { cps++; i++; continue; }
        else if ((c & 0xE0) == 0xC0) { need = 1; cp = c & 0x1F; min = 0x80; }
        else if ((c & 0xF0) == 0xE0) { need = 2; cp = c & 0x0F; min = 0x800; }
        else if ((c & 0xF8) == 0xF0) { need = 3; cp = c & 0x07; min = 0x10000; }
        else { valid = 0; break; }
        if (i + need >= len) { valid = 0; break; }
        for (size_t k = 1; k <= need; k++) {
            unsigned char cc = buf[i + k];
            if ((cc & 0xC0) != 0x80) { valid = 0; goto done; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) { valid = 0; break; }
        cps++;
        i += need + 1;
    }
done:;

    char line[128];
    snprintf(line, sizeof line, "utf8-validate cps=%ld valid=%d", cps, valid);
    bench_report(line, t0);
    free(buf);
    return 0;
}
