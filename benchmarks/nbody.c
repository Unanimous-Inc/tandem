/* N-body: the five-body solar-system integration.
 *
 * The C twin of benchmarks/nbody.tdm: same literals, same arithmetic order,
 * same asserts, same output line.
 *
 *   cc -O2 benchmarks/nbody.c -o nbody-c -lm
 *   ./nbody-c [steps]
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PI 3.141592653589793
#define SOLAR_MASS (4 * PI * PI)
#define DAYS_PER_YEAR 365.24

typedef struct {
    double x, y, z;
    double vx, vy, vz;
    double mass;
} Body;

static void solar_system(Body *b) {
    b[0] = (Body){0, 0, 0, 0, 0, 0, SOLAR_MASS};
    b[1] = (Body){4.841431442464721, -1.1603200440274284, -0.10362204447112311,
                  0.001660076642744037 * DAYS_PER_YEAR,
                  0.007699011184197404 * DAYS_PER_YEAR,
                  -0.0000690460016972063 * DAYS_PER_YEAR,
                  0.0009547919384243266 * SOLAR_MASS};
    b[2] = (Body){8.34336671824458, 4.124798564124305, -0.4035234171143214,
                  -0.002767425107268624 * DAYS_PER_YEAR,
                  0.004998528012349172 * DAYS_PER_YEAR,
                  0.000023041729757376393 * DAYS_PER_YEAR,
                  0.0002858859806661308 * SOLAR_MASS};
    b[3] = (Body){12.894369562139131, -15.111151401698631, -0.22330757889265573,
                  0.002964601375647616 * DAYS_PER_YEAR,
                  0.0023784717395948095 * DAYS_PER_YEAR,
                  -0.000029658956854023756 * DAYS_PER_YEAR,
                  0.00004366244043351563 * SOLAR_MASS};
    b[4] = (Body){15.379697114850917, -25.919314609987964, 0.17925877295037118,
                  0.0026806777249038932 * DAYS_PER_YEAR,
                  0.001628241700382423 * DAYS_PER_YEAR,
                  -0.00009515922545197159 * DAYS_PER_YEAR,
                  0.000051513890204661145 * SOLAR_MASS};

    double px = 0.0, py = 0.0, pz = 0.0;
    for (int i = 0; i < 5; i++) {
        px += b[i].vx * b[i].mass;
        py += b[i].vy * b[i].mass;
        pz += b[i].vz * b[i].mass;
    }
    b[0].vx = -px / SOLAR_MASS;
    b[0].vy = -py / SOLAR_MASS;
    b[0].vz = -pz / SOLAR_MASS;
}

static void advance(Body *b, int n, double dt) {
    for (int i = 0; i < n; i++) {
        for (int j = i + 1; j < n; j++) {
            double dx = b[i].x - b[j].x;
            double dy = b[i].y - b[j].y;
            double dz = b[i].z - b[j].z;
            double d2 = dx * dx + dy * dy + dz * dz;
            double mag = dt / (d2 * sqrt(d2));
            b[i].vx -= dx * b[j].mass * mag;
            b[i].vy -= dy * b[j].mass * mag;
            b[i].vz -= dz * b[j].mass * mag;
            b[j].vx += dx * b[i].mass * mag;
            b[j].vy += dy * b[i].mass * mag;
            b[j].vz += dz * b[i].mass * mag;
        }
    }
    for (int i = 0; i < n; i++) {
        b[i].x += dt * b[i].vx;
        b[i].y += dt * b[i].vy;
        b[i].z += dt * b[i].vz;
    }
}

static double energy(const Body *b, int n) {
    double e = 0.0;
    for (int i = 0; i < n; i++) {
        e += 0.5 * b[i].mass *
             (b[i].vx * b[i].vx + b[i].vy * b[i].vy + b[i].vz * b[i].vz);
        for (int j = i + 1; j < n; j++) {
            double dx = b[i].x - b[j].x;
            double dy = b[i].y - b[j].y;
            double dz = b[i].z - b[j].z;
            e -= b[i].mass * b[j].mass / sqrt(dx * dx + dy * dy + dz * dz);
        }
    }
    return e;
}

static long long scale_energy(double e) {
    return (long long)floor(e * 1000000000.0 + 0.5);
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
    int steps = argc > 1 ? atoi(argv[1]) : 2000000;

    Body b[5];
    Body initial[5];
    solar_system(b);
    memcpy(initial, b, sizeof b);
    assert(scale_energy(energy(b, 5)) == -169075164);

    long reps = bench_repeat();
    double t0 = now_ms();
    for (long rep = 0; rep < reps; rep++) {
        if (rep > 0) memcpy(b, initial, sizeof b);
        for (int i = 0; i < steps; i++) advance(b, 5, 0.01);
        bench_barrier();
    }
    double ms = now_ms() - t0;

    printf("nbody steps=%d energy1e9=%lld\n", steps, scale_energy(energy(b, 5)));
    printf("elapsed: %.3f ms\n", ms);
    return 0;
}
