# Native worker pool

## Why

The runtime's event loop is one OS thread (`runtime/coro.c`), and the
allocator and conservative mark-sweep collector are not thread-safe
(`runtime/core.c`). Most host work is non-blocking already, but a few libc
calls are not: `getaddrinfo()` in particular can spend seconds in a resolver
while every timer, socket and coroutine waits behind it.

The worker pool moves exactly that kind of work off the loop thread. The same
boundary carries CPU work that is simply large: `fs.scanFilesAsync` puts one
job per file on the CPU class, so a walk over tens of thousands of files is
searched by several workers at once.

**Hard rule:** a pool thread never runs Tandem code and never touches the
Tandem heap, the GC, `Value`s or coroutines. A job receives plain C data
(byte buffers, fds, `struct addrinfo` results, encoded images) and returns
plain C data. Data crosses the boundary by copying into a C struct on submit
and is turned back into `Value`s on the event-loop thread by the job's
`done` callback.

## API (`runtime/tandem.h`)

```c
typedef enum {
    TANDEM_POOL_BLOCKING = 0, // DNS, fs, blocking crypto
    TANDEM_POOL_CPU = 1,      // encoding, rendering, per-file scans
    TANDEM_POOL_CLASSES = 2,
} TandemPoolClass;

typedef void (*TandemJobRun)(void *arg);   // worker thread: no heap, no Values
typedef void (*TandemJobDone)(void *arg);  // event-loop thread: may use Values

typedef struct {
    TandemJobRun run;
    TandemJobDone done; // optional
    void *arg;
    Value keep;          // GC-rooted until `done` returns (often the completion promise)
} TandemPoolJob;

typedef struct {
    unsigned long submitted, completed, rejected;
    unsigned long peak_queue, peak_threads;
    int threads, queued;
} TandemPoolStats;

void tandem_pool_init(void);            // called from tandem_init(); reads env once
void tandem_pool_shutdown(void);        // stop and join every worker
bool tandem_pool_submit(TandemPoolClass cls, const TandemPoolJob *job);
void tandem_pool_submit_wait(TandemPoolClass cls, const TandemPoolJob *job);
void tandem_pool_pump(void);            // event-loop thread: run finished jobs' done
bool tandem_pool_pending(void);         // queued, running, or completions waiting
int tandem_pool_event_fd(void);         // poll() this fd to be woken
void tandem_pool_stats(TandemPoolClass cls, TandemPoolStats *out);
void tandem_pool_set_idle_timeout_ms(int ms); // for tests; default 30000
```

`tandem_pool_submit` is the non-blocking form: it returns `false` when the
bounded queue is full. `tandem_pool_submit_wait` applies backpressure: inside a
coroutine it parks on a promise until a queue slot frees; outside one (a host
embedding the runtime) it waits on a condition variable. Either way it never
grows the queue without bound and never spawns past the cap.

## Sizing

Per-process, per job class (there is no per-file pool: a Tandem program is one
process):

| class    | auto cap              | used for today          |
|----------|-----------------------|-------------------------|
| BLOCKING | `2 * ncpu`            | `getaddrinfo()`, `res_query()`, the promise forms of `fs` and `os` |
| CPU      | `max(1, ncpu - 1)`     | `fs.scanFilesAsync` (a job per file) |

`ncpu` is `sysconf(_SC_NPROCESSORS_ONLN)` clamped to 1..64, so the event loop
keeps a core for the CPU class.

Adaptive policy, all under the pool mutex:

- Lazy: no thread exists until the first job; that submit starts one.
- Grow by one when the queue non-empty and every live worker is running a job,
  up to the cap.
- Shrink: an idle worker waits with a 30 s timed wait; on timeout it exits if
  more than one worker is live. A running worker is never retired.
- The queue holds 64 jobs per class.

## Overrides

Read once in `tandem_pool_init`:

- `TANDEM_WORKERS=auto|N` (default `auto`). `N` sets the cap of every class to
  `N` (1..64). With `N=1` all jobs run serially.
- `TANDEM_WORKERS_MAX=N` caps the automatic per-class cap. If
  `TANDEM_WORKERS` is a number, it wins.

Invalid values are ignored (a one-line warning), keeping the auto policy.

## Event-loop integration

Workers push finished jobs onto a completion list and write one byte to a
non-blocking pipe. `tandem_run` treats "pool pending" like a timer or fd
waiter: it polls the pipe, then calls `tandem_pool_pump`, which drains
completions and runs each `done` callback on the loop thread. Completions may
push coroutines or resolve promises, exactly like an fd becoming ready, so a
`delay()` timer still fires while a lookup is in flight.

## GC

The pool's in-flight jobs and backpressure waiters live in linked lists
guarded by the pool mutex. A GC root function registered at init marks their
`keep`/promise `Value`s. Since GC only runs on the loop thread and workers
never allocate from the Tandem heap, no allocator or collector locking is
needed.

## Failure modes

- Queue full: `submit` returns false; `submit_wait` parks (backpressure).
- Cap reached: the queue grows up to its bound, then backpressure applies.
- A stalled `getaddrinfo`/`res_query` keeps one BLOCKING worker busy; the loop
  and its timers keep running. The waiting coroutine gives up after 30 s
  (`TANDEM_TEST_POOL_TIMEOUT_MS` overrides that for tests), so the program is
  not parked forever. The in-flight libc call itself cannot be cancelled: the
  worker stays busy until the resolver returns, and the pool cap bounds how
  many can be stuck at once.
- `pthread_create` failure: the pool keeps running with the threads it has.
- Shutdown with jobs still queued: the queued jobs are dropped; callers are
  expected to shut down only after the scheduler has drained (`tandem_run`).
- A job that recurses without bound overflows the worker's stack. Each worker
  installs the runtime's stack-overflow guard as it starts
  (`tandem_install_stack_guard()` in `runtime/guard.c`), so the fault is
  reported as `Stack overflow` and the process exits 1 rather than dying on a
  bare `SIGSEGV`. Both the alternate signal stack and the stack bounds the
  handler compares against are per thread, so a thread other than the event
  loop has to install them for itself, and a thread that exits gives its
  alternate stack back. The message carries no source location for a worker:
  the statement span belongs to the event-loop thread, which is not where the
  fault happened.
- Worker threads never outlive `tandem_pool_shutdown`, which joins them
  through a live-count condition variable.

## Measurements

Arch Linux, 4 CPUs, shared machine, so these are minimums over repeated runs
pinned to one CPU rather than averages. "Before" is the runtime without the
pool; "after" is this change.

| workload | before | after |
|----------|--------|-------|
| process start-up (`hello`, 300 runs, min of 5) | 361 ms | 391 ms |
| 2000 × `net.resolve("localhost")` (min of 10) | 733 ms | 832 ms |
| 2000 × `net.resolve("127.0.0.1")` (min of 10) | — | 3 ms |
| `examples/11-web` server + client (min of 8) | 4 ms | 4 ms |

Start-up is unchanged within run-to-run noise (about 1.2 vs 1.3 ms per run;
nothing is created until the first job). A hostname lookup pays roughly 50 us
for the worker hand-off, but the resolver itself is the cost: raw C
`getaddrinfo("localhost")` measures about 0.44 ms per call on this machine, so
the after figure is essentially libc's price with the event loop left free.
Numeric hosts skip the pool entirely. The HTTP server benchmark is unchanged:
its loopback requests do not resolve names, and the loop was already
non-blocking there.

### The first CPU-class user

`fs.scanFilesAsync` over `/usr/include` -- 475 MB, 35,066 files, needle
`struct sockaddr`, 702 matches, warm cache -- on the same box, alternating
rounds, minimum of three, load average 3.2 on 4 CPUs (so the CPU class had
three workers):

| run | total | walk | scan | sort |
|---|---|---|---|---|
| `rg -j1 -F --sort path` | 342 ms | -- | -- | -- |
| `rg -F --sort path` (4 threads) | 347 ms | -- | -- | -- |
| `tools/grep-scan.tdm`, one thread, `scanLoad` | 1,054 ms | 39 ms | 995 ms | 2 ms |
| `tools/grep-parallel.tdm`, one job per file | 380 ms | 40 ms | 334 ms | 2 ms |

The scan phase is 2.98x faster across three workers, and the walk and the sort
are the same in both tandem rows, so the 674 ms the parallel scan takes off the
run is the pool and not a change of shape: all three tandem tools print the
same 702 lines ripgrep does, byte for byte. 380 ms is 1.09x ripgrep's whole run,
down from 3.03x for the single-threaded walk.

## Not done

- Compiler-emitted worker hints (`tandem_worker_hint`) are a future phase. The
  runtime adaptation is the source of truth; a static hint would only seed the
  first count.
- Further CPU-pool users (crypto, gzip, canvas) can follow `fs.scanFilesAsync`:
  each needs the same copy-in/copy-out boundary with no `Value`s.
