# Benchmarks: tandem vs C vs Python

`bench-suite.sh` runs the same workload three ways — in Tandem, in C compiled
with `cc -O2`, and in Python 3 — on identical inputs, and reports wall time.
The point is a comparison someone else can reproduce and check, not a table
that flatters Tandem. Nothing here is tuned to lose: the C is the ordinary C
you would write for the job, and the Python is the ordinary Python.

The older `bench.sh` / `bench-fast.sh` table (Tandem against hand-written C at
`-O3`) still exists and is unchanged; this suite is the one that answers
"how does Tandem compare to C and to Python on the same laptop".

This suite answers "how does Tandem compare to C and to Python". The table an
optimization claim has to appear in is a different one and lives next door:
[`control/README.md`](control/README.md) runs each workload twice — Tandem and C,
both `-O2` — interleaved, five rounds, medians, and publishes the ratio with the
command that produced it. `make bench` runs that one; `make bench-legacy` runs
the `-O3` table in this directory and `make bench-suite` runs `bench-suite.sh`.

The twenty-two rows quoted in [`docs/benchmark-results.md`](../docs/benchmark-results.md)
are produced by `bench-22.sh` (`make bench-22`): it builds the same twenty-two
workloads in a head Tandem tree and, when one is named, in a base (clean main)
tree and in their C twins (`clang -O2 -lm`), interleaves the arms every round,
keeps each passing row at 50 ms of Tandem work or more with the repeat count
printed, records the 1-minute load before and after every run, and prints the
median per row beside the per-row delta against base. It exits 3 when a passing
row is more than 2% slower, which is the S9 merge bar. `--compile-time` times
`tandem check`, `tandem ir`, `tandem build` and `clang -O3 -c` on the merged
runtime+program bitcode, with the own backend's build time beside them when it
can build the program.

## What is measured

Every workload is a separate process. The program takes its size from `argv`, so
the three languages run the same input, not a similar one. Each program prints a
result line and then

    elapsed: <ms> ms

`elapsed` is the program's own monotonic clock (`CLOCK_MONOTONIC` in C,
`time.perf_counter()` in Python, `Date.now()` in Tandem) wrapped around the
workload and nothing else: input generation, the checksum and the printing are
outside it. Process start-up is therefore excluded, which matters because
Python's is ~25 ms and the rest is under 1 ms; including it would measure a
different question. External wall time around the whole process is in the CSV
as a sanity check on that claim.

## How the numbers are taken

- **the languages are interleaved, not blocked.** One round runs tandem, C,
  C-push and Python back to back on the same input; the round repeats `--reps`
  times (default 5). Four numbers in a row were therefore taken within a second
  or two of each other, under the same contention — which is the only way a ratio
  survives a shared machine. A suite that measures tandem for a minute and then
  Python for a minute is comparing two different machines.
- **cold** — round 0, the first run of each binary after it was built, one per
  language. Its pages are not in the page cache yet and, for Python, the script
  has not been read yet.
- **warm** — round 1 is discarded, then rounds 2..`--reps`+1 are measured. Warm
  here means the operating system has the executable, the Python source and the
  shared libraries in the page cache; it does **not** mean a warm JIT, because
  none of the three has one. For Tandem it also means the binary is already
  built: the compiler's own throughput is not part of the runtime figure. The
  build is timed separately by `time make` if you want it.
- **a measurement that does not finish is recorded as such**, with the time it
  was given: `collection` in Tandem does not complete at 60,000 elements within
  30 seconds, and the table says that instead of a timeout dressed up as a
  number. Every run is capped, so one workload cannot hold the machine.
- **a passing row must time at least 50 ms of Tandem work inside its timed
  region.** A row whose timed region is shorter is repeated inside that region
  until the total clears 50 ms: for a workload whose timed region already
  loops a `rounds` or `pairs` argument the harness multiplies that argument by
  the repeat count, and for the others it passes `BENCH_REPEAT` (default 1) and
  the program runs its workload that many times inside its own monotonic
  timer. The reported figure is the total divided by the repeat count either
  way. The repeat count is chosen from a pilot of the Tandem binary
  alone (the fastest of three warm runs) and is printed beside every row. A row
  already at or over 50 ms runs once with its size and numbers unchanged. A
  pass built on a sub-2 ms region is not a pass.
- **the headline number is the minimum** of that language's measured rounds.
  On a box that other work shares, the minimum is the round least disturbed by
  something else, so it is the closest thing to the workload's own cost. The
  mean and the median are printed beside it; when they are far from the minimum,
  the box was busy and the row should be read as a range, not a figure.
- **each row carries the CPU share of the round that produced its minimum** —
  the process's own CPU time divided by its wall time, read from bash's
  `TIMEFORMAT`. That column is an instruction, not decoration:
  **if both sides held 90% or more of a CPU, the ratio is a measurement; if
  either is much below, the ratio is a direction.** `bintree` at 0.98x with
  Tandem at 0.83 and C at 0.94 means Tandem's side is the inflated one;
  `string-parts` at 14x with C at 0.33 means the reverse. The wall-clock number
  cannot tell you which of those you are looking at; the share can.
- **the CPU share is the number that decides whether a ratio means anything,
  and load average does not measure it.** Load average counts runnable work; the
  share of the wall clock the process actually held a CPU is a different, much
  smaller number on a contended box. On `beasted` (Intel i7-7600U, 2 cores, 4
  threads) `bintree` at depth 16 held a CPU for 0.98 ms out of every 6.35 ms of
  wall time — a share of **0.15** — while the load average read 3.5 and
  `/proc/stat` steal was 0.0. Under that much interference a 20 ms row reads 22
  ms or 41 ms on the same binary, and a pair whose true gap is under ~2x cannot
  be ordered at all. So: **the suite's ratios are lower bounds, and only an
  interleaved comparison (the languages measured run by run, as
  `benchmarks/bench.sh` does, with each side's CPU share printed beside it) is
  load-independent.** The load average is still recorded before and after every
  workload and lands in the CSV; it is context, not a validity check.
- **the result lines are compared** across the three languages **and across
  rounds**: a mismatch, or a program that answers differently from one round to
  the next, fails the suite with a nonzero exit. Interleaving changed the timing
  method and deliberately did not weaken this: a fast wrong answer is still not
  a benchmark result. (Verifying that gate needs care — see the `$?` note at the
  end of this file.)

## The workloads

Sizes are chosen so the slowest implementation takes roughly a second, not so
that any one language looks good. The Levenshtein strings run at 8, 32, 128, 512
and 2048 characters. A distance at 8 characters is a few microseconds, which no
timer resolves, so the program takes a `rounds` argument and computes the same
pair that many times — 4000, 300, 20, 1 and 1 respectively — so that every size
is about a second of work on the slowest implementation. The repeat count is
identical in all three languages for a given row, so the comparison stands; the
2048 case needs no repeats and is the one honest measurement of a long string.

| workload | shape | what it costs |
|---|---|---|
| `levenshtein-matrix` | full `(m+1) x (n+1)` DP matrix over two seeded strings | 3 reads + 1 write per cell, plus one row allocation per row; the classic quadratic-memory form |
| `levenshtein-rows` | two rolling rows instead of the full matrix | 3 reads + 1 write per cell, O(n) memory; same answer as the matrix version |
| `levenshtein-batch` | 32 pairs of 128 characters, distances summed | the shape a caller with a list of records has: the same row DP, working set in cache between pairs |
| `nbody` | the five-body solar-system integration, 0.01 day per step | floating point only: `sqrt`, multiplies, struct/class field access in the inner loop |
| `bintree` | build a balanced binary tree, then sum it recursively | one call frame and one heap node per element; a recursion benchmark that is also an allocation benchmark |
| `collection` | map, filter, map to strings and join; size on `argv`, 50,000 by default | one boxed value and one heap string per element, plus a join |

`collection` is the million-element string/collection workload the brief asked
for: a million elements take about 100 ms, and `docs/benchmark-results.md` has
the curve. Its default is 50,000 elements to keep
`make bench` quick; the suite passes the sizes it wants, and `--skip collection`
leaves the workload out entirely. `nbody` stands in for the floating-point shapes (nbody rather than
spectral-norm because spectral-norm is dominated by one tight `sqrt` loop, which
says less about a language; nbody keeps the split between loop arithmetic and
field access). `bintree` is the recursion shape; `fib` already exists in the old
benchmark and would only repeat it.

### Inputs

Every input is generated from a Park–Miller LCG in all three languages, with the
same multiplier, modulus and seed, so the strings and numbers are identical
byte for byte:

    s = (s * 16807) % 2147483647        from s = 12345

The Levenshtein strings take one character per step from `ACGT` using the top
two bits of the state. Each program asserts the distances of a fixed set of
pairs (`kitten`/`sitting` = 3, a seeded 64-character pair = 36, a string against
itself = 0) before the timed run, so a benchmark that computes the wrong thing
fails instead of timing it.

### What the assertions cover

| workload | asserted |
|---|---|
| `levenshtein-matrix`, `levenshtein-rows` | five pinned distances, including a seeded 64-character pair |
| `nbody` | the starting energy of the solar system is −0.169075164 |
| `bintree` | a depth-4 tree sums to 186; the empty tree to 0 |
| `collection` | the small pipeline keeps 7, 28 and 49; the rolling hash of `"abc"` is 1677554 |

The full-size result lines are compared across the three languages by the
runner, which is the check that the big inputs agree.

## Running it

    make                                  # the compiler
    flock -w 300 /tmp/capy-heavy.lock ./benchmarks/bench-suite.sh
    flock /tmp/capy-heavy.lock ./benchmarks/bench-suite.sh --reps 9 --only levenshtein
    flock /tmp/capy-heavy.lock ./benchmarks/bench-suite.sh --skip collection

### Asking for more resolution

`bench.sh` runs every program with no arguments, which is what keeps `make bench`
and CI quick: most rows then finish in a few milliseconds and are printed in
whole milliseconds. For a row that small, one millisecond is more than ten
percent of it, so a change worth less than that cannot be seen at all — a row
cannot resolve what it is printed in.

`TANDEM_BENCH_ARGS` is how a run asks for more:

    TANDEM_BENCH_ARGS='2048 2' ./benchmarks/bench.sh levenshtein-rows
    TANDEM_BENCH_ARGS=auto ./benchmarks/bench.sh

The first form passes the words to **both** binaries, so Tandem and C measure the
same workload at the same input — a size that only one side got would compare two
different programs. The second selects, per row, the size that puts that row near
a second of work, for the workloads whose default is too small to resolve
anything; a row measured that way prints its arguments beside the ratio. Unset,
neither binary gets an argument and the run is exactly what it was before the
variable existed.

A workload's size is its own `argv`, so the words have to match the program:
`length rounds` for `levenshtein-rows` and `levenshtein-matrix`, `length` for
`levenshtein-batch`, `size` for `string-parts`, `steps` for `nbody`, `depth reps`
for `bintree`, `size` for `collection` and `map-set`. `fib`, `generator`,
`objects`, `sum`, `string-build` and `array-pipeline` take no arguments at all.

Results land in `benchmarks/results/<timestamp>.csv` and `.md`, with
`<timestamp>.meta` beside them. The CSV has one row per (workload, size,
language) with cold, min, median, mean, reps, the load average either side, the
CPU share of each minimum and the run stamp; the Markdown file is the table
below, generated from the same CSV.

**Every run names its toolchain and the state of the machine.** Before the
first build the runner records the C compiler the suite builds with
(`$cc --version`; `cc` is gcc here), clang if it is installed, CPython
(`python3 -VV`), the Tandem commit and whether that tree was dirty, the CPU
model with its thread and core counts, the kernel, the frequency governor, the
turbo state, the package temperature and the load average. It prints that one
line three times: on stdout as it starts, as the line directly above the
Markdown table, and into `<timestamp>.meta`; the Markdown header adds the same
thermal and load state at the end of the run. The last column of every CSV row
is the run stamp that names it. Copy the toolchain line with the table — a row
without a compiler version is not a row.

Both halves of that line earned their place. The published Levenshtein rows were
two days stale and up to 300x wrong. And `benchmarks/bintree.c` measures 21.5 ms
on one run and 40.6 ms on another with the same `cc -O2` and the same source:
fifty samples inside one process range from 3.9 ms to 25 ms per round, while
`CLOCK_PROCESS_CPUTIME_ID` says each round only cost 0.98 ms of CPU. This box is
an i7-7600U — two cores, four threads — and any wall-clock benchmark on it is
measuring what share of the clock it got. Record the machine, or the number is
not comparable with last week's.

**A benchmark suite is a claim about a machine**, so the machine and its
interference belong in the output, not in the reader's assumptions — that is what
the stamp, the interleaved rounds and the CPU-share column are for. Anyone adding
a workload gets all three for free by writing `<name>.tdm`, `<name>.c` and
`<name>.py` that print the same result line and take their size from `argv`.

Sizes are the runner's, not the document's: every collection size the published
table shows — 20,000, 50,000, 100,000, 200,000 and 1,000,000 — is in
`sizes_for`, so any row that appears in a document can be regenerated by
`--only collection`. Do not publish a row the runner cannot produce.

## One trap worth knowing

A `tandem` binary is not self-contained: at build time it compiles the runtime
from `<its TANDEM_RUNTIME_DIR>/runtime`, so a binary you saved under `/tmp`
builds *tomorrow's* source with *yesterday's* compiler. Pair an old compiler
with newer runtime sources and a `Str` header written by one side is read by the
other, which produces nonsense that looks like memory corruption: a string of
`é` printing as `0x01 0x00`, a length of 2048 where 1024 was expected. Before
comparing two binaries for an A/B, check that each was built from a tree whose
compiler and `runtime/` belong to each other — a saved binary and a saved
source tree, not a saved binary and a moving one.

## Reading the table

`tandem/C` and `tandem/Python` are ratios of the minima: 1.0x is parity, 4.0x
means Tandem took four times as long. A row where Tandem is slower than both is
a fact about the runtime and is reported as found; the reasons the current
build shows are collected at the bottom of `docs/benchmark-results.md`.

## Not in the comparison: coroutine costs

`coro.tdm` is not a Tandem-vs-C workload and has no `.c` partner, so `bench.sh`
and `bench-suite.sh` skip it. It measures the *language's own* operations —
coroutine spawn, `yield`/resume, `await` on a resolved result, the scheduler's
suspend path, a 10k fan-out, and the timer heap — each as microseconds per
operation and as a ratio to a plain function call measured the same way.

    ./benchmarks/coro-cost.sh                 every shape, three runs each
    ./benchmarks/coro-cost.sh timer fanout    selected shapes

**One shape per process, deliberately.** `coro.tdm` takes a shape name on `argv`
and the driver runs each in its own process, three times. The first version of
this benchmark measured every shape in one run, put the timer rows after a 10k
fan-out, and reported a timer round trip 300x higher than a fresh process does —
the rows were measuring each other's aftermath. `burst-effect` measures that
effect on purpose rather than avoiding it: it runs the same timer loop before and
after a burst in one process.

`tandem run` does not forward arguments to the program, so a single shape is
measured by building once and running the binary:

    bin/tandem build benchmarks/coro.tdm -o /tmp/coro && /tmp/coro timer

Results, and the correction above, are in `docs/benchmark-results.md`
("Coroutine, await and timer costs").

## Verifying that the correctness gate still fails

The suite exits nonzero when the three implementations disagree, and that is the
one property interleaving must not have softened. Testing it is easy to get
wrong: `./bench-suite.sh --only string-parts | tail -5; echo $?` reports the exit
status of `tail`, not of the suite, so a deliberately broken twin looks like a
pass. Capture the status directly, or turn on `pipefail`:

    ./benchmarks/bench-suite.sh --only string-parts > /tmp/out 2>&1; echo "exit=$?"
    grep 'result lines differ' /tmp/out

With one character of `string-parts.py`'s printed hash changed, that prints
`exit=1` and `string-parts default: result lines differ`.

## The wasm target

`bench-wasm.sh` compiles four rows (`nbody 200000`, `bintree 14 2`,
`collection 1000000`, `levenshtein-rows 2048`) with `tandem wasm` and runs
them under node with `playground/wasi-shim.js`; each row prints the median of
`BENCH_WASM_RUNS` (default 5) self-timed runs. The wasm build is `-O0` for the
GC stack scan, so these numbers are not comparable to the native `-O3`/`-O2`
rows; the recorded table and the caveats are in `docs/benchmark-results.md`
("The wasm target: four rows, wall time and instructions").

## Cross-language comparison (Tandem, Bun, Node, Deno, Go, C)

[`cross-lang/README.md`](cross-lang/README.md) is the other comparison this
directory keeps: the same four workloads (hello, nbody, string-parts,
collection) in Tandem, JavaScript, Go and C, run as the binaries each toolchain
produces, timed startup-to-exit with medians over 11 interleaved rounds,
load average and binary size beside every row. It names the gap on every row
where Tandem is not first. Build with
`./benchmarks/cross-lang/build.sh`, measure with
`python3 benchmarks/cross-lang/bench.py`.
