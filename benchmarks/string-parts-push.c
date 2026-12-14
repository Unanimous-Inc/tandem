/* The builder shape again, but written the way the Tandem program does it:
 * each piece is its own allocation, the pieces are collected in a pointer
 * vector that grows as it fills, and only at the end is one buffer sized and
 * the pieces copied in. That is what `parts.push("abcd"); parts.join("")`
 * costs a program that has no copy-on-write string, and it is the number to
 * read next to string-parts.c, which sidesteps both the allocation per piece
 * and the vector entirely.
 *
 *   cc -O2 benchmarks/string-parts-push.c -o string-parts-push-c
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

static char **pieces;
static size_t piece_count, piece_cap;

static void push_piece(const char *s, size_t len) {
    if (piece_count == piece_cap) {
        piece_cap = piece_cap ? piece_cap * 2 : 1024;
        pieces = realloc(pieces, piece_cap * sizeof *pieces);
        if (!pieces) abort();
    }
    char *copy = malloc(len + 1);
    if (!copy) abort();
    memcpy(copy, s, len);
    copy[len] = '\0';
    pieces[piece_count++] = copy;
}

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 200000;
    double t0 = now_ms();
    for (long i = 0; i < n; i++) push_piece("abcd", 4);

    size_t len = 0;
    for (size_t i = 0; i < piece_count; i++) len += strlen(pieces[i]);
    char *joined = malloc(len + 1);
    if (!joined) abort();
    size_t at = 0;
    for (size_t i = 0; i < piece_count; i++) {
        size_t l = strlen(pieces[i]);
        memcpy(joined + at, pieces[i], l);
        at += l;
    }
    joined[at] = '\0';
    double ms = now_ms() - t0;

    unsigned long h = 0;
    for (size_t i = 0; i < len; i++) h = (h * 131UL + (unsigned char)joined[i]) % 4294967296UL;
    printf("string-parts n=%ld length=%zu hash=%lu\n", n, len, h);
    printf("elapsed: %.3f ms\n", ms);

    for (size_t i = 0; i < piece_count; i++) free(pieces[i]);
    free(pieces);
    free(joined);
    return 0;
}
