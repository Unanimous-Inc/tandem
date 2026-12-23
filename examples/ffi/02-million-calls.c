// The C twin of 02-million-calls.tdm: the same loop, the same function, so the
// two per-call numbers are the boundary's cost and nothing else's.
//
//   cc -O3 02-million-calls.c -lm -o 02-million-calls-c

#include <math.h>
#include <stdio.h>
#include <time.h>

static long long now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + (long long)ts.tv_nsec;
}

int main(void) {
    const long N = 20000000;
    double sum = 0.0;
    long long t0 = now_ns();
    for (long i = 0; i < N; i++) {
        double x = (double)i * 0.000001;
        sum += cos(x);
    }
    long long t1 = now_ns();
    long long ns = t1 - t0;
    printf("c: %ld calls in %.3f ms, %.3f ns/call\n", N, (double)ns / 1e6,
           (double)ns / (double)N);
    printf("sum: %.6f\n", sum);
    return 0;
}
