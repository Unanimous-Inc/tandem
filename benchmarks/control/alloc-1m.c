#define _GNU_SOURCE 1
/* Allocating a million small objects: a node with a value and a link, chained
 * into a list, then summed.
 *
 *   alloc-1m [n]          default 1000000
 *
 * The C side calls malloc once per node and free once per node, which is the
 * allocation-heavy shape a runtime's arena is supposed to beat. An arena would
 * be faster here and is deliberately not used: this row is the baseline the
 * arena has to beat, not a demonstration of it. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#include "bench-timer.h"

typedef struct Node { long v; struct Node *next; } Node;

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 1000000L;

    int64_t t0 = bench_now_ns();
    Node *head = NULL;
    for (long i = 0; i < n; i++) {
        Node *nd = malloc(sizeof *nd);
        nd->v = i;
        nd->next = head;
        head = nd;
    }
    double total = 0;
    long count = 0;
    for (Node *p = head; p; p = p->next) { total += (double)p->v; count++; }
    for (Node *p = head; p;) { Node *next = p->next; free(p); p = next; }

    char line[160];
    snprintf(line, sizeof line, "alloc-1m n=%ld count=%ld total=%.0f", n, count, total);
    bench_report(line, t0);
    return 0;
}
