/* A recursive tree walk: build a balanced binary tree, then sum it recursively.
 *
 * The C twin of benchmarks/bintree.tdm: same shape, same asserts, same output.
 *
 *   cc -O2 benchmarks/bintree.c -o bintree-c
 *   ./bintree-c [depth] [rounds]
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

typedef struct Node {
    long long item;
    struct Node *left;
    struct Node *right;
} Node;

static Node *node(long long item, Node *left, Node *right) {
    Node *n = malloc(sizeof(Node));
    n->item = item;
    n->left = left;
    n->right = right;
    return n;
}

static Node *bottom_up(int depth, long long item) {
    if (depth == 0) return node(item, NULL, NULL);
    return node(item, bottom_up(depth - 1, 2 * item - 1), bottom_up(depth - 1, 2 * item));
}

static long long check(Node *t) {
    if (t == NULL) return 0;
    long long sum = t->item + check(t->left) + check(t->right);
    return sum;
}

static void free_tree(Node *t) {
    if (t == NULL) return;
    free_tree(t->left);
    free_tree(t->right);
    free(t);
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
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
    int depth = argc > 1 ? atoi(argv[1]) : 16;
    int rounds = argc > 2 ? atoi(argv[2]) : 8;

    Node *t4 = bottom_up(4, 1);
    assert(check(t4) == 186);
    free_tree(t4);
    assert(check(NULL) == 0);

    long reps = bench_repeat();
    double t0 = now_ms();
    long long total = 0;
    for (long rep = 0; rep < reps; rep++) {
        total = 0;
        for (int r = 0; r < rounds; r++) {
            Node *t = bottom_up(depth, r);
            total += check(t);
            free_tree(t);
        }
        bench_barrier();
    }
    double ms = now_ms() - t0;

    printf("bintree depth=%d rounds=%d checksum=%lld\n", depth, rounds, total);
    printf("elapsed: %.3f ms\n", ms);
    return 0;
}
