/* The clock both sides of a row use: the program's own monotonic time, wrapped
 * around the workload and nothing else. A row's input generation is outside it,
 * so the number is the workload's cost and not the generator's. */
#ifndef BENCH_TIMER_H
#define BENCH_TIMER_H

#include <stdint.h>
#include <time.h>

static int64_t bench_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

/* Every C row ends with this, and the runner reads the last line. */
static void bench_report(const char *line, int64_t start_ns) {
    printf("%s\n", line);
    printf("elapsed: %lld ms\n", (long long)((bench_now_ns() - start_ns) / 1000000));
}

/* The Park-Miller generator, written identically in every C row and in every
 * Tandem row, so the two sides see the same input byte for byte. */
static uint32_t bench_rand(uint32_t *s) {
    *s = (uint32_t)(((uint64_t)*s * 16807u) % 2147483647u);
    return *s;
}

#endif
