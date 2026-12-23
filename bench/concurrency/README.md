# tandem's concurrency runtime against tokio

Two runtimes, the same rows, one box, one driver. Every row exists twice:
`tandem/*.tdm` is written in tandem, `tokio-runner/` is written in Rust
against tokio 1 with default features in a release build. `run.py` runs both
sides of a row inside the same round — tandem then tokio, then the other order
on the next repetition — so the two numbers of a ratio were taken seconds
apart under whatever load the machine had, and each raw line carries that
machine's load average and the share of a CPU the run held.

    ./run.sh micro      spawn, channels, timers, timer cost, blocking, cancel
    ./run.sh io         echo and http servers at 100, 1000, 10000 connections
    ./run.sh perf       the per-operation rows again under perf stat
    ./run.sh report     rebuild results/tables.md from results/raw.jsonl

`run.sh` holds `/tmp/capy-heavy.lock` for the whole run: the machine is shared
with other tandem lanes and a benchmark measured beside someone's `make -j2`
measures the box, not the runtime. Raw lines in `results/raw.jsonl`; the
report's tables are rebuilt from that file, so a rerun after other work stops
is `./run.sh report`.

## What each row is, on both sides

| row | tandem | tokio |
|---|---|---|
| `spawn-nop` | an `async fn` call that never suspends, joined with `Promise.all` — a settled promise is returned at the call site and no scheduler entry exists | `tokio::spawn(async { 1 })`, joined through `Vec<JoinHandle>` |
| `spawn-suspend` | an `async fn` that suspends once on `delay(0)` and is resumed by the event loop | `tokio::spawn` of one `sleep(Duration::ZERO)` (the same park on the timer); a `yield_now()` row is reported beside it as the floor |
| `channel-bounded`, `channel-unbounded` | **no equivalent**: tandem has no channel between tasks | `tokio::sync::mpsc` with capacity 1024 / unbounded, 4 producers, 1 consumer, 10^6 messages of 8 B and of 1 KB |
| `timer` | 10^4 coroutines each awaiting `delay(1000)`, lateness against the deadline each was given | 10^4 spawned tasks each `sleep_until(deadline)` on the same deadline |
| `timer-cost` | `setTimeout(fn, 3600000)` + `clearTimeout(h)` per pair | `timeout(Duration::ZERO, sleep(3600000))`, which registers the sleep and then drops it |
| `block` | 32 concurrent `fs.readFileAsync` of one 16 MiB file — the only way a tandem program reaches the runtime's worker pool — with a 1 ms `setInterval` ticker measuring the largest gap the event loop saw | 32 `spawn_blocking(|| fs::read(path))` with a 1 ms `tokio::time::sleep` ticker measuring its own largest gap |
| `cancel` | **no equivalent**: nothing can stop a coroutine. The file measures what happens instead (abandoned coroutines run to completion, `Promise.race` leaves its loser running, their buffers stay live) | 1000 tasks holding a 1 MiB buffer, `JoinHandle::abort()`; ticks before/after abort and the live-byte delta from a counting global allocator |
| `echo`, `http` | `net.listen`/`net.accept`/`net.recv`/`net.send`, one coroutine per connection; HTTP is hand-written keep-alive over `net.*` | `TcpListener` + one `tokio::spawn` per connection; HTTP is hand-written keep-alive over the same socket API |
| `loadgen` | the **same** Rust client for both servers: `rtbench loadgen`, 2 worker threads, one connection task each, the clock starts at a barrier once every connection is up | same |

Allocation per task on the tandem side is `memory.stats()` — the runtime's own
`allocs` and `bytes` counters, delta across the spawn-and-join window. On the
tokio side it is a counting `#[global_allocator]` that wraps `System` and is
gated on a relaxed `AtomicBool` so the untimed paths pay one branch.

An implementation that does different work is not compared. Where tandem
cannot do the work at all, the row records that and the table in
`results/tables.md` lists it under "runs that produced no number" rather than
printing a number beside tokio's.

## Cancellation, channels, and the rest: the feature matrix

tandem's model is one event loop (`runtime/coro.c`) with coroutines and
promises, a timer heap, non-blocking sockets that park the calling coroutine,
and a native worker pool (`runtime/pool.c`) that never runs tandem code. The
matrix is what that model gives and what it does not, as of this tree.

| feature | tokio | tandem today | what it would take |
|---|---|---|---|
| task spawn | `tokio::spawn` → `JoinHandle`, queued on the scheduler | an `async fn` call creates a coroutine that runs to its first suspension; the handle is the promise | nothing to build; a coroutine that never suspends is cheaper than a tokio task (measured in `spawn-nop`) |
| structured concurrency | `JoinSet`, `scope`, `select!`; a dropped handle does not cancel | none: `Promise.all`/`allSettled` joins, but nothing owns the children and nothing joins on scope exit | a scope that awaits its children on exit; with cancellation it becomes a real structured task tree |
| cancellation | `JoinHandle::abort()`, drops the future at its next await; `select!` drops the losing branch | **none**: no abort, no `AbortController`, no signal; a pending coroutine runs until it completes or the process exits | a cancellation state on `Promise` checked at every resume point (`runtime/coro.c`), and `Promise.race`/`all` that cancel the losers |
| select | `select!` over futures, losers dropped | `Promise.race` resolves with the winner and leaves every loser running (measured in `cancel`) | same cancellation work as above; `race` already has the decision point |
| channels | `mpsc`, `broadcast`, `oneshot`, `watch` | **none**: no way for one task to hand a value to another except a promise built before the handoff | a queue type in the runtime owned by the loop, with a waiter list for bounded send/recv |
| spawn_blocking | `spawn_blocking` runs any closure on a blocking pool and returns a handle | the pool exists but runs only fixed host jobs (dns, fs promise forms, per-file scan); a tandem closure cannot be submitted | the pool's hard rule is "never run tandem code, never touch the heap/GC/Values"; running closures means either a second heap per thread or a stop-the-world arrangement with the collector |
| work stealing / parallel scheduler | multi-threaded runtime, work-stealing deques | single-threaded event loop; the only parallelism is host work in the pool | the allocator and mark-sweep collector are not thread-safe (`runtime/core.c`), so a second loop needs a shared heap or an ownership split; that is the change, not the scheduler |
| timers | wheel, `sleep`/`sleep_until`/`timeout`, `Interval` | `delay`, `setTimeout`, `setInterval`, `clearTimeout`, `clearInterval`, a heap on the loop | complete; p99 wake lateness under 10^4 at once is measured in `timer` |
| non-blocking I/O | `TcpListener`/`TcpStream`, `AsyncRead`/`AsyncWrite` | `net.listen`/`connect`/`accept`/`send`/`recv`, `http.*`, `ws.*`, `h2.*`, fs/process promise forms; the loop parks the coroutine | complete for the shapes built; there is no generic readiness wrapper a user can await on their own fd |
| blocking-in-async detection | none either (`block_in_place`, `spawn_blocking` are conventions) | none: a blocking call (`fs.readFile`) inside a coroutine stalls the loop and every timer behind it | a compile-time lint or a runtime watchdog |
| async traits | `async fn` in traits needs `#[async_trait]` or AFIT; object safety is the sore point | interfaces are compile-time contracts and a member can be declared to return a promise; a class may implement it with an `async` method (this is the ordinary shape, not a workaround) | nothing |
| task-local storage | `task_local!` | none | a map keyed by coroutine on the loop |
| graceful shutdown | `CancellationToken`, runtime drop | none: the loop runs until the main coroutine returns; pending timers and coroutines are discarded at process exit | the cancellation state above, plus a drain phase in `tandem_run` |
| preemption / fairness | cooperative; a task that never awaits never yields | same: run-to-completion per resume, no budget | a poll budget counted per resume, as tokio has |

## Limits of the numbers

- Everything runs on one box (the CI host, 4 CPUs, shared with other lanes),
  and the load generator shares those CPUs with the server under test. Both
  servers meet the same client.
- The io rows use one client binary for both sides and one keep-alive request
  at a time per connection; pipelining is not measured.
- `perf` needs `perf_event_paranoid` lowered or `sudo`; the driver calls
  `sudo -n perf stat`. Where `perf` refuses, the row is missing and the report
  says so.
- Repetitions: `REPS=10` for the micro rows, `IO_REPS=5` for the servers,
  `PERF_REPS=3` for the instruction counts. The report prints the number of
  good runs behind every median.
