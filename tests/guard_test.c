// Unit tests for runtime/guard.c: the stack-overflow guard.
//
//   guard_test chain-then-overflow  a chained fault's handler returns, and the
//                                   next overflow in the same process is still
//                                   reported
//   guard_test overflow             a plain overflow is reported and exits 1
//   guard_test pool-overflow        a worker thread's overflow is reported too
//   guard_test pool-default         a fault that is not stack growth on a
//                                   worker still dies from the signal
//
// The driver is tests/guard-tests.sh, one process per case: a reported
// overflow ends the process with _exit(1), which is the behaviour the Tandem
// cases 242, 243 and 244 depend on.
//
// The first case is the one that can only be driven from C: it needs a SIGSEGV
// handler installed *before* the guard, so that the guard captures it as the
// previous action and calls it for a fault that is not a stack overflow. A
// Tandem program's `os.onSignal` no longer replaces the guard's action -- it
// registers with the guard (tandem_guard_set_user_handler) and gets only a
// signal a process sent, which cases 912 and 913 drive from Tandem itself.

#define _GNU_SOURCE
#include "../runtime/tandem.h"

#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// ---- minimal runtime stubs ----------------------------------------------

Coro *tandem_current_coro = NULL;
const char *tandem_here_file = "guard_test.c";
int tandem_here_line = 1;
int tandem_here_col = 1;

void tandem_gc_add_root_fn(void (*fn)(void)) { (void)fn; }
void tandem_gc_mark(Value v) { (void)v; }
Value tandem_promise_new(void) { return V_UNDEF; }
void tandem_promise_resolve(Value p, Value v) {
    (void)p;
    (void)v;
}
Value tandem_await(Value v, int line, int col) {
    (void)line;
    (void)col;
    return v;
}

// ---- helpers -------------------------------------------------------------

static void sleep_ms(int ms) {
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

// Recursion with no base case. The result is used and the padding is volatile,
// so the optimizer cannot turn it into a loop or drop the frame; the bound is
// here only so the compiler does not warn about the recursion being infinite,
// and it is far past the depth that overflows.
static int deep(int n) {
    volatile char pad[1024];
    pad[0] = (char)n;
    if (n == 1 << 30) return pad[0];
    return deep(n + 1) + pad[0];
}

// Bounds a case that would otherwise hang, so the driver reports a failure
// instead of waiting: on a regression the fault loops forever.
static void watchdog(int seconds) { alarm((unsigned)seconds); }

static volatile sig_atomic_t chained;
static void returning_handler(int sig) { (void)sig; chained++; }

static void overflow_job(void *arg) {
    (void)arg;
    deep(0);
}

static void raise_job(void *arg) {
    (void)arg;
    raise(SIGSEGV);
}

static bool submit(TandemJobRun run, Value keep) {
    TandemPoolJob job;
    memset(&job, 0, sizeof job);
    job.run = run;
    job.keep = keep;
    return tandem_pool_submit(TANDEM_POOL_CPU, &job);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: guard_test MODE\n");
        return 2;
    }
    const char *mode = argv[1];

    if (!strcmp(mode, "chain-then-overflow")) {
        // A handler like a host's own: it takes the fault and returns, so the
        // program carries on. The guard captured it when it was installed.
        signal(SIGSEGV, returning_handler);
        tandem_install_stack_guard();
        raise(SIGSEGV);
        raise(SIGSEGV);
        if (chained != 2) {
            fprintf(stderr, "chained %d of 2\n", (int)chained);
            return 1;
        }
        watchdog(10);
        deep(0); // exits the process
    } else if (!strcmp(mode, "overflow")) {
        tandem_install_stack_guard();
        watchdog(10);
        deep(0);
    } else if (!strcmp(mode, "pool-overflow")) {
        tandem_install_stack_guard();
        if (!submit(overflow_job, V_UNDEF)) {
            fprintf(stderr, "could not submit\n");
            return 1;
        }
        watchdog(10);
        for (;;) sleep_ms(10); // the worker's report exits the process
    } else if (!strcmp(mode, "pool-default")) {
        tandem_install_stack_guard();
        if (!submit(raise_job, V_UNDEF)) {
            fprintf(stderr, "could not submit\n");
            return 1;
        }
        watchdog(10);
        for (;;) sleep_ms(10); // the fault kills the process, as before
    } else {
        fprintf(stderr, "guard_test: unknown mode '%s'\n", mode);
        return 2;
    }

    // A reported overflow never returns here.
    fprintf(stderr, "guard_test: %s ran to completion\n", mode);
    return 1;
}
