// Unit tests for runtime/pool.c.
//
//   pool_test cap           TANDEM_WORKERS=2: never more than two workers
//   pool_test serial        TANDEM_WORKERS=1: jobs run one at a time
//   pool_test backpressure  queue fills, submit refuses, no unbounded growth
//   pool_test shrink        idle workers retire back to one
//
// The driver is tests/pool-tests.sh, which sets the environment (the pool
// reads it once, at init) and can build this with ThreadSanitizer.
//
// The pool links against a few runtime symbols it only uses when a coroutine
// is parked on backpressure. These tests drive the pool from a plain main
// thread, so the stubs below are enough to link.

#define _GNU_SOURCE
#include "../runtime/tandem.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// ---- minimal runtime stubs ----------------------------------------------

Coro *tandem_current_coro = NULL;
const char *tandem_here_file = "pool_test.c";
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

typedef struct {
    pthread_mutex_t mu;
    int running;
    int max_running;
    int done;
    int ms;
    bool gated;
    pthread_mutex_t gate_mu;
    pthread_cond_t gate_cv;
    bool released;
} Work;

static void work_init(Work *w, int ms, bool gated) {
    memset(w, 0, sizeof *w);
    pthread_mutex_init(&w->mu, NULL);
    pthread_mutex_init(&w->gate_mu, NULL);
    pthread_cond_init(&w->gate_cv, NULL);
    w->ms = ms;
    w->gated = gated;
}

static void work_destroy(Work *w) {
    pthread_mutex_destroy(&w->mu);
    pthread_mutex_destroy(&w->gate_mu);
    pthread_cond_destroy(&w->gate_cv);
}

static void work_run(void *arg) {
    Work *w = (Work *)arg;
    pthread_mutex_lock(&w->mu);
    w->running++;
    if (w->running > w->max_running) w->max_running = w->running;
    pthread_mutex_unlock(&w->mu);

    if (w->gated) {
        pthread_mutex_lock(&w->gate_mu);
        while (!w->released) pthread_cond_wait(&w->gate_cv, &w->gate_mu);
        pthread_mutex_unlock(&w->gate_mu);
    } else if (w->ms > 0) {
        sleep_ms(w->ms);
    }

    pthread_mutex_lock(&w->mu);
    w->running--;
    pthread_mutex_unlock(&w->mu);
}

static void work_done(void *arg) {
    Work *w = (Work *)arg;
    pthread_mutex_lock(&w->mu);
    w->done++;
    pthread_mutex_unlock(&w->mu);
}

static TandemPoolJob job_for(Work *w) {
    TandemPoolJob job = {work_run, work_done, w, V_UNDEF};
    return job;
}

static void release(Work *w) {
    pthread_mutex_lock(&w->gate_mu);
    w->released = true;
    pthread_cond_broadcast(&w->gate_cv);
    pthread_mutex_unlock(&w->gate_mu);
}

// Runs completions until the pool has nothing left. The pool is driven from
// this thread, the way the event loop drives it in a real program.
static bool drain(int timeout_ms) {
    for (int waited = 0; waited <= timeout_ms; waited += 2) {
        tandem_pool_pump();
        if (!tandem_pool_pending()) {
            tandem_pool_pump();
            return true;
        }
        sleep_ms(2);
    }
    return false;
}

static int failures = 0;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL: ");                                          \
            fprintf(stderr, __VA_ARGS__);                                       \
            fprintf(stderr, "\n");                                             \
            failures++;                                                        \
        }                                                                      \
    } while (0)

// ---- cases ---------------------------------------------------------------

static void test_cap(void) {
    TandemPoolStats before, after;
    tandem_pool_stats(TANDEM_POOL_BLOCKING, &before);
    CHECK(before.threads == 0, "pool started %d threads before the first job",
          before.threads);
    Work w;
    work_init(&w, 40, false);
    for (int i = 0; i < 12; i++) {
        TandemPoolJob job = job_for(&w);
        CHECK(tandem_pool_submit(TANDEM_POOL_BLOCKING, &job), "submit %d", i);
    }
    CHECK(drain(5000), "cap jobs did not finish");
    tandem_pool_stats(TANDEM_POOL_BLOCKING, &after);
    CHECK(w.done == 12, "completed %d of 12", w.done);
    CHECK(w.max_running <= 2, "ran %d jobs at once with cap 2", w.max_running);
    CHECK(after.peak_threads <= 2, "peak threads %lu with cap 2",
          after.peak_threads);
    CHECK(after.peak_threads >= 2, "never grew past one worker (%lu)",
          after.peak_threads);
    CHECK(after.peak_queue > 0, "peak queue was never recorded");
    printf("ok    cap: max_running=%d peak_threads=%lu peak_queue=%lu\n",
           w.max_running, after.peak_threads, after.peak_queue);
    work_destroy(&w);
}

static void test_serial(void) {
    Work w;
    work_init(&w, 15, false);
    for (int i = 0; i < 5; i++) {
        TandemPoolJob job = job_for(&w);
        CHECK(tandem_pool_submit(TANDEM_POOL_BLOCKING, &job), "submit %d", i);
    }
    CHECK(drain(5000), "serial jobs did not finish");
    TandemPoolStats st;
    tandem_pool_stats(TANDEM_POOL_BLOCKING, &st);
    CHECK(w.done == 5, "completed %d of 5", w.done);
    CHECK(w.max_running == 1, "TANDEM_WORKERS=1 ran %d jobs at once",
          w.max_running);
    CHECK(st.peak_threads == 1, "TANDEM_WORKERS=1 grew to %lu threads",
          st.peak_threads);
    work_destroy(&w);
    printf("ok    serial: max_running=1 peak_threads=%lu\n", st.peak_threads);
}

static void test_backpressure(void) {
    Work w;
    work_init(&w, 0, true);
    int accepted = 0;
    bool refused = false;
    for (int i = 0; i < 1000; i++) {
        TandemPoolJob job = job_for(&w);
        if (tandem_pool_submit(TANDEM_POOL_BLOCKING, &job)) {
            accepted++;
        } else {
            refused = true;
            break;
        }
    }
    TandemPoolStats st;
    tandem_pool_stats(TANDEM_POOL_BLOCKING, &st);
    CHECK(refused, "the bounded queue never pushed back");
    CHECK(st.rejected >= 1, "rejection was not counted");
    CHECK(st.peak_queue <= 64, "queue grew past its bound: %lu", st.peak_queue);
    CHECK(st.peak_threads <= 1, "spawned past the cap: %lu", st.peak_threads);

    release(&w);
    CHECK(drain(10000), "backpressure jobs did not finish");
    CHECK(w.done == accepted, "completed %d of %d", w.done, accepted);
    work_destroy(&w);
    printf("ok    backpressure: accepted=%d rejected=%lu peak_queue=%lu\n",
           accepted, st.rejected, st.peak_queue);
}

static void test_shrink(void) {
    tandem_pool_set_idle_timeout_ms(50);
    Work w;
    work_init(&w, 20, false);
    for (int i = 0; i < 8; i++) {
        TandemPoolJob job = job_for(&w);
        CHECK(tandem_pool_submit(TANDEM_POOL_BLOCKING, &job), "submit %d", i);
    }
    CHECK(drain(5000), "shrink jobs did not finish");
    TandemPoolStats st;
    tandem_pool_stats(TANDEM_POOL_BLOCKING, &st);
    CHECK(st.threads > 1, "pool never grew before shrinking (%d)", st.threads);

    int threads = st.threads;
    for (int waited = 0; waited < 2000; waited += 10) {
        sleep_ms(10);
        tandem_pool_stats(TANDEM_POOL_BLOCKING, &st);
        if (st.threads == 1) break;
    }
    CHECK(st.threads == 1, "idle pool kept %d threads", st.threads);
    work_destroy(&w);
    printf("ok    shrink: %d -> %d threads after idle\n", threads, st.threads);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s cap|serial|backpressure|shrink\n", argv[0]);
        return 2;
    }
    tandem_pool_init();
    if (strcmp(argv[1], "cap") == 0) test_cap();
    else if (strcmp(argv[1], "serial") == 0) test_serial();
    else if (strcmp(argv[1], "backpressure") == 0) test_backpressure();
    else if (strcmp(argv[1], "shrink") == 0) test_shrink();
    else {
        fprintf(stderr, "unknown case %s\n", argv[1]);
        return 2;
    }
    tandem_pool_shutdown();
    return failures == 0 ? 0 : 1;
}
