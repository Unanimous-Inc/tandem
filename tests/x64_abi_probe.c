// The C side of the SysV x86-64 ABI proof: functions the generated assembly
// calls, and checks of the functions it defines. Every expected value is
// derived from the C compiler's own calling convention, so a disagreement is
// an ABI bug in compiler/x64_abi.c or the assertions that drive it.

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
    int64_t x;
    int64_t y;
} Pair;

typedef struct {
    int64_t x;
    double y;
} Mixed16;

long c_sum8(long a, long b, long c, long d, long e, long f, long g, long h) {
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h;
}

long c_varargs_ints(int n, ...) {
    va_list ap;
    va_start(ap, n);
    long sum = 0;
    for (int i = 0; i < n; i++) sum += va_arg(ap, long) * (i + 1);
    va_end(ap);
    return sum;
}

double c_varargs_mix(int n, ...) {
    (void)n;
    va_list ap;
    va_start(ap, n);
    long lsum = 0;
    for (int i = 0; i < 3; i++) lsum += va_arg(ap, long);
    double dsum = 0;
    for (int i = 0; i < 2; i++) dsum += va_arg(ap, double);
    va_end(ap);
    return (double)lsum + dsum * 100.0;
}

long c_va_sum_longs(long n, va_list ap) {
    long sum = 0;
    for (long i = 0; i < n; i++) sum += va_arg(ap, long) * (i + 1);
    return sum;
}

double c_va_mixed2(long n, double seed, va_list ap) {
    (void)n;
    double r = seed;
    for (int i = 0; i < 3; i++) r += va_arg(ap, long);
    for (int i = 0; i < 2; i++) r += va_arg(ap, double) * 100.0;
    return r;
}

long c_aligned_sum8(long a, long b, long c, long d, long e, long f, long g,
                    long h) {
    if (((uintptr_t)__builtin_frame_address(0) & 15) != 0) return -1000000;
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h;
}

__attribute__((noinline)) void c_noop(void) {}

// The generated assembly functions.
long abi_sum_args(long, long, long, long, long, long, long, long);
double abi_mix(long, double, long, double, long);
Pair abi_struct(Pair, long, Pair);
Mixed16 abi_mixed16(Mixed16);
long abi_overflow(long, Pair, long, Pair, long, Pair);
long abi_call_sum8(void);
long abi_call_varargs_ints(void);
double abi_call_varargs_mix(void);
long abi_va_sum(long, ...);
double abi_va_mixed(long, double, ...);
long abi_alignment_calls(void);
long abi_saved_wrap(void);
long abi_frame_kitchen(void);

static int failures;

static void expect_int(const char *what, long got, long want) {
    if (got != want) {
        fprintf(stderr, "FAIL  %s (got %ld, want %ld)\n", what, got, want);
        failures++;
    } else {
        printf("ok    %s\n", what);
    }
}

static void expect_double(const char *what, double got, double want) {
    double d = got - want;
    if (d < 0) d = -d;
    if (d > 1e-9) {
        fprintf(stderr, "FAIL  %s (got %.17g, want %.17g)\n", what, got, want);
        failures++;
    } else {
        printf("ok    %s\n", what);
    }
}

int main(void) {
    expect_int("eight integer arguments: six registers then two stack slots",
               abi_sum_args(1, 2, 3, 4, 5, 6, 7, 8), 36);
    expect_double("integer and SSE argument registers are independent",
                  abi_mix(1, 0.5, 2, 1.5, 3), 8.0);
    Pair p = {1, 2}, q = {4, 5};
    Pair r = abi_struct(p, 3, q);
    expect_int("16-byte struct arguments and rank:rdx return", r.x * 100 + r.y,
               6 * 100 + 13);
    Mixed16 m = {7, 2.0};
    Mixed16 mr = abi_mixed16(m);
    expect_int("mixed integer/SSE struct argument and return", mr.x, 15);
    expect_double("mixed struct's SSE eightbyte returned in xmm0", mr.y, 6.0);
    Pair p2 = {2, 3}, q2 = {5, 6}, r2 = {8, 9};
    expect_int("arguments spilled to the stack after register exhaustion",
               abi_overflow(1, p2, 4, q2, 7, r2), 285);
    expect_int("caller writes two stack arguments from a frame with slots",
               abi_call_sum8(), 314);
    expect_int("variadic caller sets up rdi..r9 and the stack for eight varargs",
               abi_call_varargs_ints(), 204);
    expect_double("variadic caller sets al for two SSE varargs",
                  abi_call_varargs_mix(), 460.0);
    expect_int("variadic callee's register-save area feeds va_list",
               abi_va_sum(8, 1L, 2L, 3L, 4L, 5L, 6L, 7L, 8L), 204);
    expect_double("variadic callee advances gp and fp offsets in va_list",
                  abi_va_mixed(3, 0.5, 1L, 2L, 3L, 0.25, 0.75), 106.5);
    expect_int("stack is 16-byte aligned at a call with stack arguments",
               abi_alignment_calls(), 204);
    expect_int("callee-saved registers are preserved across a call",
               abi_saved_wrap(), 15);
    expect_int("a frame with slots, callee-saved, varargs and outgoing args",
               abi_frame_kitchen(), 314);
    if (failures) {
        fprintf(stderr, "x64_abi_probe: %d check(s) failed\n", failures);
        return 1;
    }
    printf("x64_abi_probe: all checks passed\n");
    return 0;
}
