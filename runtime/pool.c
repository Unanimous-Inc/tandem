// Tandem runtime: the native worker pool.
//
// The event loop and the allocator/collector are single-threaded by design
// (see coro.c and core.c). This file adds just enough threading for native
// work that would otherwise block the loop -- getaddrinfo is the first user.
// A worker never sees a Value, a coroutine or the Tandem heap: a job is a
// plain C function over plain C data, and its `done` callback runs back on
// the event-loop thread, where Values are safe again.
//
// Sizing is lazy and adaptive. No thread exists until the first job; the pool
// grows while the queue is non-empty and every worker is busy, and idle
// workers retire after a timeout down to one. Caps keep a core for the loop
// on CPU work and leave headroom for blocking calls. TANDEM_WORKERS and
// TANDEM_WORKERS_MAX override them; the environment is read exactly once.

#define _GNU_SOURCE
#include "tandem.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// pipe2() is Linux-only; Darwin gets the same descriptor flags through
// fcntl. Returns 0 on success and -1 with errno set, like pipe2().
static int pool_pipe(int fds[2], int flags) {
#ifdef __APPLE__
    (void)flags;
    if (pipe(fds) != 0) return -1;
    for (int i = 0; i < 2; i++) {
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
        fcntl(fds[i], F_SETFL, fcntl(fds[i], F_GETFL) | O_NONBLOCK);
    }
    return 0;
#else
    return pipe2(fds, flags);
#endif
}

#define POOL_QUEUE_LIMIT 64
#define POOL_MAX_WORKERS 64
#define POOL_DEFAULT_IDLE_MS 30000

typedef struct Job Job;
typedef struct SpaceWaiter SpaceWaiter;

struct Job {
    Job *next_queue; // queue or completion list
    Job *next_all, *prev_all;
    TandemJobRun run;
    TandemJobDone done;
    void *arg;
    Value keep;
    int state; // 0 queued, 1 running, 2 done
    bool blocking;
};

// A coroutine parked because the queue was full. The completion pump
// resolves its promise once a slot frees.
struct SpaceWaiter {
    SpaceWaiter *next;
    Value promise;
};

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t work_cv;  // workers wait for a job
    pthread_cond_t space_cv; // blocking submitters wait for a slot
    pthread_cond_t done_cv;  // blocking submitters and shutdown wait

    Job *qhead, *qtail;
    int qlen, qlimit;
    Job *done_head, *done_tail;
    int n_done;
    Job *all_head, *all_tail; // everything in flight, for the GC root scan

    SpaceWaiter *space_waiters; // queued for a slot
    SpaceWaiter *ready_waiters; // a slot freed: resolve on the next pump

    int live;    // worker threads alive right now
    int running; // jobs executing right now
    int cap;     // never exceed this many workers
    bool shutdown;

    unsigned long submitted, completed, rejected;
    unsigned long peak_queue, peak_threads;
} Pool;

static Pool pools[TANDEM_POOL_CLASSES];
static bool pool_inited = false;
static int wake_fds[2] = {-1, -1};
static int idle_timeout_ms = POOL_DEFAULT_IDLE_MS;
static int pool_ncpu = 1;

static bool config_fixed = false; // TANDEM_WORKERS=N
static int config_fixed_n = 0;
static bool config_max_set = false; // TANDEM_WORKERS_MAX=N
static int config_max_n = 0;

static void pool_gc_roots(void);

static void pool_fatal(const char *what) {
    fprintf(stderr, "Tandem: %s\n", what);
    fflush(stderr);
    exit(1);
}

// ---- configuration -------------------------------------------------------

static bool parse_count(const char *text, int *out) {
    if (!text || !*text) return false;
    char *end = NULL;
    errno = 0;
    long n = strtol(text, &end, 10);
    if (errno != 0 || end == text || n < 1) return false;
    while (*end == ' ' || *end == '\t') end++;
    if (*end) return false;
    if (n > POOL_MAX_WORKERS) n = POOL_MAX_WORKERS;
    *out = (int)n;
    return true;
}

static void read_config(void) {
    const char *workers = getenv("TANDEM_WORKERS");
    int n = 0;
    if (workers && *workers && strcmp(workers, "auto") != 0) {
        if (parse_count(workers, &n)) {
            config_fixed = true;
            config_fixed_n = n;
        } else {
            fprintf(stderr,
                    "Tandem: ignoring TANDEM_WORKERS=%s (want auto or 1..%d)\n",
                    workers, POOL_MAX_WORKERS);
        }
    }
    const char *max = getenv("TANDEM_WORKERS_MAX");
    if (max && *max) {
        if (parse_count(max, &n)) {
            config_max_set = true;
            config_max_n = n;
        } else {
            fprintf(stderr,
                    "Tandem: ignoring TANDEM_WORKERS_MAX=%s (want 1..%d)\n",
                    max, POOL_MAX_WORKERS);
        }
    }
}

static int pool_cap(TandemPoolClass cls) {
    if (config_fixed) return config_fixed_n;
    int cap = cls == TANDEM_POOL_BLOCKING ? pool_ncpu * 2
                                         : (pool_ncpu > 1 ? pool_ncpu - 1 : 1);
    if (config_max_set && cap > config_max_n) cap = config_max_n;
    if (cap > POOL_MAX_WORKERS) cap = POOL_MAX_WORKERS;
    if (cap < 1) cap = 1;
    return cap;
}

// ---- initialisation ------------------------------------------------------

void tandem_pool_set_idle_timeout_ms(int ms) {
    if (ms >= 0) idle_timeout_ms = ms;
}

void tandem_pool_init(void) {
    if (pool_inited) return;

    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu < 1) ncpu = 1;
    if (ncpu > POOL_MAX_WORKERS) ncpu = POOL_MAX_WORKERS;
    pool_ncpu = (int)ncpu;
    read_config();

    if (pool_pipe(wake_fds, O_NONBLOCK | O_CLOEXEC) != 0)
        pool_fatal("cannot create the worker wake pipe");

    for (int i = 0; i < TANDEM_POOL_CLASSES; i++) {
        Pool *p = &pools[i];
        memset(p, 0, sizeof *p);
        p->qlimit = POOL_QUEUE_LIMIT;
        p->cap = pool_cap((TandemPoolClass)i);
        if (pthread_mutex_init(&p->mu, NULL) != 0) pool_fatal("mutex init");
        pthread_condattr_t attr;
        pthread_condattr_init(&attr);
#ifndef __APPLE__
        // Darwin condvars time out against the real-time clock only.
        pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
#endif
        if (pthread_cond_init(&p->work_cv, &attr) != 0 ||
            pthread_cond_init(&p->space_cv, &attr) != 0 ||
            pthread_cond_init(&p->done_cv, &attr) != 0)
            pool_fatal("condvar init");
        pthread_condattr_destroy(&attr);
    }

    // Set only once the mutexes the GC root scan takes exist.
    pool_inited = true;
    tandem_gc_add_root_fn(pool_gc_roots);
}

int tandem_pool_event_fd(void) { return wake_fds[0]; }

// One byte per event; a full pipe is fine because it is already readable.
static void wake_loop_locked(void) {
    if (wake_fds[1] < 0) return;
    char b = 1;
    ssize_t n = write(wake_fds[1], &b, 1);
    (void)n;
}

// ---- in-flight list (GC roots) -------------------------------------------

static void all_push_locked(Pool *p, Job *j) {
    j->next_all = NULL;
    j->prev_all = p->all_tail;
    if (p->all_tail) p->all_tail->next_all = j;
    else p->all_head = j;
    p->all_tail = j;
}

static void all_remove_locked(Pool *p, Job *j) {
    if (j->prev_all) j->prev_all->next_all = j->next_all;
    else p->all_head = j->next_all;
    if (j->next_all) j->next_all->prev_all = j->prev_all;
    else p->all_tail = j->prev_all;
    j->next_all = j->prev_all = NULL;
}

// The collector only runs on the event-loop thread; workers never allocate
// from the Tandem heap, so taking each pool's mutex here is enough.
static void pool_gc_roots(void) {
    if (!pool_inited) return;
    for (int i = 0; i < TANDEM_POOL_CLASSES; i++) {
        Pool *p = &pools[i];
        pthread_mutex_lock(&p->mu);
        for (Job *j = p->all_head; j; j = j->next_all)
            tandem_gc_mark(j->keep);
        for (SpaceWaiter *w = p->space_waiters; w; w = w->next)
            tandem_gc_mark(w->promise);
        for (SpaceWaiter *w = p->ready_waiters; w; w = w->next)
            tandem_gc_mark(w->promise);
        pthread_mutex_unlock(&p->mu);
    }
}

// ---- workers -------------------------------------------------------------

static void *worker_main(void *arg);

static void spawn_locked(Pool *p) {
    if (p->shutdown || p->live >= p->cap) return;
    pthread_t t;
    if (pthread_create(&t, NULL, worker_main, p) != 0) {
        // With no worker at all a queued job could never run; that is a
        // resource failure worth reporting rather than a silent hang.
        if (p->live == 0) pool_fatal("cannot start a worker thread");
        return;
    }
    pthread_detach(t);
    p->live++;
    if ((unsigned long)p->live > p->peak_threads)
        p->peak_threads = (unsigned long)p->live;
}

static void mono_deadline(struct timespec *ts, int ms) {
#ifdef __APPLE__
    clock_gettime(CLOCK_REALTIME, ts);
#else
    clock_gettime(CLOCK_MONOTONIC, ts);
#endif
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec++;
        ts->tv_nsec -= 1000000000L;
    }
}

static void *worker_main(void *arg) {
    Pool *p = (Pool *)arg;
#ifdef __APPLE__
    pthread_setname_np("tandem-worker");
#else
    pthread_setname_np(pthread_self(), "tandem-worker");
#endif
    // The stack-overflow guard is per thread: a job that recurses without
    // bound overflows this thread's stack, and without an alternate stack of
    // its own the handler would have nowhere to run.
    tandem_install_stack_guard();
    pthread_mutex_lock(&p->mu);
    for (;;) {
        while (!p->shutdown && p->qlen == 0) {
            struct timespec ts;
            mono_deadline(&ts, idle_timeout_ms);
            int rc = pthread_cond_timedwait(&p->work_cv, &p->mu, &ts);
            // Retire an idle worker above the floor. Running workers never
            // wait here, so a busy job is never killed.
            if (rc == ETIMEDOUT && p->qlen == 0 && !p->shutdown &&
                p->live > 1) {
                p->live--;
                pthread_cond_signal(&p->done_cv);
                pthread_mutex_unlock(&p->mu);
                return NULL;
            }
        }
        if (p->shutdown && p->qlen == 0) break;

        Job *j = p->qhead;
        p->qhead = j->next_queue;
        if (!p->qhead) p->qtail = NULL;
        j->next_queue = NULL;
        p->qlen--;
        p->running++;
        j->state = 1;

        // A slot just freed: hand it to parked coroutines. Blocking
        // submitters wait on space_cv.
        if (p->qlen < p->qlimit && p->space_waiters) {
            while (p->space_waiters) {
                SpaceWaiter *w = p->space_waiters;
                p->space_waiters = w->next;
                w->next = p->ready_waiters;
                p->ready_waiters = w;
            }
            wake_loop_locked();
        }
        pthread_cond_broadcast(&p->space_cv);

        // Still queued work and no idle worker: grow, up to the cap.
        if (p->qlen > 0 && p->running >= p->live) spawn_locked(p);

        pthread_mutex_unlock(&p->mu);

        j->run(j->arg);

        pthread_mutex_lock(&p->mu);
        p->running--;
        p->completed++;
        j->state = 2;
        if (j->blocking) {
            pthread_cond_broadcast(&p->done_cv);
        } else {
            j->next_queue = NULL;
            if (p->done_tail) p->done_tail->next_queue = j;
            else p->done_head = j;
            p->done_tail = j;
            p->n_done++;
            wake_loop_locked();
        }
    }
    p->live--;
    pthread_cond_signal(&p->done_cv);
    pthread_mutex_unlock(&p->mu);
    return NULL;
}

// ---- submission ----------------------------------------------------------

// Caller holds p->mu. Returns the enqueued job, or NULL when full/shut down.
static Job *enqueue_locked(Pool *p, const TandemPoolJob *spec, bool blocking) {
    if (p->shutdown || p->qlen >= p->qlimit) return NULL;
    Job *j = (Job *)calloc(1, sizeof *j);
    if (!j) pool_fatal("out of memory");
    j->run = spec->run;
    j->done = spec->done;
    j->arg = spec->arg;
    j->keep = spec->keep;
    j->blocking = blocking;
    j->state = 0;

    if (p->qtail) p->qtail->next_queue = j;
    else p->qhead = j;
    p->qtail = j;
    p->qlen++;
    p->submitted++;
    if ((unsigned long)p->qlen > p->peak_queue)
        p->peak_queue = (unsigned long)p->qlen;
    all_push_locked(p, j);

    if (p->qlen > 0 && p->running >= p->live) spawn_locked(p);
    pthread_cond_signal(&p->work_cv);
    return j;
}

bool tandem_pool_submit(TandemPoolClass cls, const TandemPoolJob *job) {
    tandem_pool_init();
    if (cls < 0 || cls >= TANDEM_POOL_CLASSES) return false;
    Pool *p = &pools[cls];
    pthread_mutex_lock(&p->mu);
    bool ok = enqueue_locked(p, job, false) != NULL;
    if (!ok && !p->shutdown) p->rejected++;
    pthread_mutex_unlock(&p->mu);
    return ok;
}

// Returns a promise when the queue is full, or V_UNDEF when a retry can go
// ahead. The promise is rooted by the pool until the pump resolves it.
static Value pool_wait_space(Pool *p) {
    Value promise = tandem_promise_new();
    SpaceWaiter *w = (SpaceWaiter *)malloc(sizeof *w);
    if (!w) pool_fatal("out of memory");
    w->promise = promise;

    pthread_mutex_lock(&p->mu);
    if (p->shutdown || p->qlen < p->qlimit) {
        pthread_mutex_unlock(&p->mu);
        tandem_promise_resolve(promise, V_UNDEF);
        return V_UNDEF;
    }
    w->next = p->space_waiters;
    p->space_waiters = w;
    pthread_mutex_unlock(&p->mu);
    return promise;
}

void tandem_pool_submit_wait(TandemPoolClass cls, const TandemPoolJob *job) {
    tandem_pool_init();
    if (cls < 0 || cls >= TANDEM_POOL_CLASSES) return;
    Pool *p = &pools[cls];

    if (tandem_current_coro) {
        // Coroutine: park on promises so timers and sockets keep running.
        for (;;) {
            if (tandem_pool_submit(cls, job)) return;
            Value space = pool_wait_space(p);
            if (space != V_UNDEF) tandem_await(space, 0, 0);
            pthread_mutex_lock(&p->mu);
            bool closed = p->shutdown;
            pthread_mutex_unlock(&p->mu);
            if (closed) pool_fatal("worker pool is shut down");
        }
    }

    // No coroutine (a host embedding the runtime): block the old way.
    pthread_mutex_lock(&p->mu);
    Job *j = NULL;
    while (!p->shutdown) {
        j = enqueue_locked(p, job, true);
        if (j) break;
        pthread_cond_wait(&p->space_cv, &p->mu);
    }
    if (!j) {
        pthread_mutex_unlock(&p->mu);
        return;
    }
    while (j->state != 2) pthread_cond_wait(&p->done_cv, &p->mu);
    pthread_mutex_unlock(&p->mu);

    if (j->done) j->done(j->arg);
    pthread_mutex_lock(&p->mu);
    all_remove_locked(p, j);
    pthread_mutex_unlock(&p->mu);
    free(j);
}

// ---- event-loop side -----------------------------------------------------

void tandem_pool_pump(void) {
    if (!pool_inited) return;
    char buf[256];
    while (read(wake_fds[0], buf, sizeof buf) > 0) {
    }

    for (int i = 0; i < TANDEM_POOL_CLASSES; i++) {
        Pool *p = &pools[i];
        pthread_mutex_lock(&p->mu);
        SpaceWaiter *ready = p->ready_waiters;
        p->ready_waiters = NULL;
        Job *done = p->done_head;
        p->done_head = p->done_tail = NULL;
        p->n_done = 0;
        pthread_mutex_unlock(&p->mu);

        while (ready) {
            SpaceWaiter *next = ready->next;
            tandem_promise_resolve(ready->promise, V_UNDEF);
            free(ready);
            ready = next;
        }
        // Jobs stay on the in-flight list until done returns: a collection
        // triggered inside the callback can still see their `keep` values.
        while (done) {
            Job *next = done->next_queue;
            if (done->done) done->done(done->arg);
            pthread_mutex_lock(&p->mu);
            all_remove_locked(p, done);
            pthread_mutex_unlock(&p->mu);
            free(done);
            done = next;
        }
    }
}

bool tandem_pool_pending(void) {
    if (!pool_inited) return false;
    for (int i = 0; i < TANDEM_POOL_CLASSES; i++) {
        Pool *p = &pools[i];
        pthread_mutex_lock(&p->mu);
        bool pending = p->qlen > 0 || p->running > 0 || p->done_head ||
                       p->ready_waiters;
        pthread_mutex_unlock(&p->mu);
        if (pending) return true;
    }
    return false;
}

void tandem_pool_stats(TandemPoolClass cls, TandemPoolStats *out) {
    tandem_pool_init();
    if (!out || cls < 0 || cls >= TANDEM_POOL_CLASSES) return;
    Pool *p = &pools[cls];
    pthread_mutex_lock(&p->mu);
    out->submitted = p->submitted;
    out->completed = p->completed;
    out->rejected = p->rejected;
    out->peak_queue = p->peak_queue;
    out->peak_threads = p->peak_threads;
    out->threads = p->live;
    out->queued = p->qlen;
    pthread_mutex_unlock(&p->mu);
}

void tandem_pool_shutdown(void) {
    if (!pool_inited) return;
    for (int i = 0; i < TANDEM_POOL_CLASSES; i++) {
        Pool *p = &pools[i];
        pthread_mutex_lock(&p->mu);
        p->shutdown = true;
        pthread_cond_broadcast(&p->work_cv);
        pthread_cond_broadcast(&p->space_cv);
        pthread_cond_broadcast(&p->done_cv);
        while (p->live > 0) pthread_cond_wait(&p->done_cv, &p->mu);

        Job *j = p->qhead;
        while (j) {
            Job *next = j->next_queue;
            free(j);
            j = next;
        }
        p->qhead = p->qtail = NULL;
        p->qlen = 0;
        j = p->done_head;
        while (j) {
            Job *next = j->next_queue;
            free(j);
            j = next;
        }
        p->done_head = p->done_tail = NULL;
        p->n_done = 0;
        // Every job is gone from the in-flight list too; a later collection
        // must not walk freed nodes.
        p->all_head = p->all_tail = NULL;
        SpaceWaiter *w = p->space_waiters;
        while (w) {
            SpaceWaiter *next = w->next;
            free(w);
            w = next;
        }
        p->space_waiters = NULL;
        w = p->ready_waiters;
        while (w) {
            SpaceWaiter *next = w->next;
            free(w);
            w = next;
        }
        p->ready_waiters = NULL;
        pthread_mutex_unlock(&p->mu);
    }
    if (wake_fds[0] >= 0) close(wake_fds[0]);
    if (wake_fds[1] >= 0) close(wake_fds[1]);
    wake_fds[0] = wake_fds[1] = -1;
}

// After fork() the child has only the calling thread: workers and any locks
// they held are gone. The child drops the inherited state and lazily starts a
// fresh pool on its next job. In-flight jobs are lost, which is inherent to
// fork; a child should exec (or stay simple) rather than keep using promises.
void tandem_pool_atfork_child(void) {
    if (wake_fds[0] >= 0) close(wake_fds[0]);
    if (wake_fds[1] >= 0) close(wake_fds[1]);
    wake_fds[0] = wake_fds[1] = -1;
    memset(pools, 0, sizeof pools);
    pool_inited = false;
}
