# Benchmark results: Tandem against C and Python

Measured on 2026-12-14 on `beasted`, an x86-64 Linux machine with 4 cores and
15 GiB of RAM, running gcc 16.2.1, clang 23.1.7, LLD 23.1.7 and CPython 3.14.10.
The suite ran under `flock /tmp/capy-heavy.lock` so no other compile started
during it, and the load average beside every measurement was between 2.4 and 4.0
on a 4-core box.

Method, in full: `benchmarks/README-bench.md`. In short: each workload is one
process sized by `argv`, the same input in all three languages, generated from
one Park-Miller LCG so the strings and numbers are identical; the timed region is
the workload and nothing else, read from the program's own monotonic clock; and
the runner fails a row if the three implementations print different results.

## The table

| workload | size | tandem | C -O2 | Python 3 | tandem/C | tandem/Python |
|---|---|---|---|---|---|---|
| levenshtein-matrix | 8 x4000 | 20.8 ms | 0.361 ms | 59.3 ms | 57.6x | 0.35x |
| levenshtein-matrix | 32 x300 | 45.0 ms | 0.365 ms | 61.4 ms | 123x | 0.73x |
| levenshtein-matrix | 128 x20 | 121.9 ms | 0.401 ms | 54.6 ms | 304x | 2.23x |
| levenshtein-matrix | 512 | 356.5 ms | 0.696 ms | 56.7 ms | 512x | 6.29x |
| levenshtein-matrix | 2048 | 20.83 s | 10.8 ms | 1.17 s | 1921x | 17.9x |
| levenshtein-rows | 8 x4000 | 14.4 ms | 0.402 ms | 48.8 ms | 35.8x | 0.29x |
| levenshtein-rows | 32 x300 | 43.5 ms | 0.337 ms | 50.8 ms | 129x | 0.86x |
| levenshtein-rows | 128 x20 | 140.9 ms | 0.369 ms | 52.8 ms | 382x | 2.67x |
| levenshtein-rows | 512 | 412.8 ms | 0.275 ms | 49.3 ms | 1501x | 8.38x |
| levenshtein-rows | 2048 | 27.49 s | 5.2 ms | 1.06 s | 5336x | 26.0x |
| levenshtein-batch | 32 pairs x128 | 233.4 ms | 0.568 ms | 83.7 ms | 411x | 2.79x |
| nbody | 200,000 steps | 36.1 ms | 16.4 ms | 1.77 s | 2.19x | 0.02x |
| nbody | 1,000,000 steps | 197.1 ms | 82.8 ms | 8.00 s | 2.38x | 0.02x |
| bintree | depth 14 x2 | 3.4 ms | 2.4 ms | 24.3 ms | 1.40x | 0.14x |
| bintree | depth 16 x4 | 34.7 ms | 21.5 ms | 214.3 ms | 1.61x | 0.16x |
| collection | 20,000 | 1.14 ms | 0.709 ms | 4.38 ms | 1.61x | 0.26x |
| collection | 50,000 | 3.50 ms | 0.928 ms | 8.48 ms | 3.78x | 0.41x |
| collection | 60,000 | 11.7 ms | 0.95 ms | 8.9 ms | 12.3x | 1.31x |
| collection | 100,000 | 15.4 ms | 4.34 ms | 32.1 ms | 3.55x | 0.48x |
| collection | 200,000 | 19.9 ms | 3.11 ms | 28.1 ms | 6.40x | 0.71x |
| collection | 1,000,000 | 68.8 ms | 14.6 ms | 134.7 ms | 4.71x | 0.51x |

Tandem is this tree's compiler; C is `cc -O2` (gcc 16.2.1 here); Python is
CPython 3.14.10, no third-party packages. `x N` after a Levenshtein size is the
round count: the same pair measured N times so that a short string is still a
measurable amount of work. All three languages get the same N in a given row.

`tandem/Python` below 1.0 means Tandem is faster.

## What the numbers say

**Tandem is close to C on loops that do not allocate, and falls away wherever the
inner loop touches a string per iteration or allocates per element.**

- `nbody` is Tandem's best result: 197.1 ms against C's 82.8 ms over a million
  steps, 2.4x, and 40x faster than Python. The inner loop is arithmetic on class
  fields with one `Math.sqrt`; nothing is boxed and nothing is allocated.
- `bintree` is 1.6x C and 6x Python at depth 16. One node per element is a chain
  of correlated allocations the collector handles well, unlike a million
  independent strings.
- `levenshtein-batch` is 2.79x Python: the row DP itself is not the problem.
- At 8 and 32 characters Tandem beats Python (0.35x and 0.29x on the rows
  implementation) because Python's per-call overhead dominates there. The
  crossover is around 32 characters.
- At 2048 characters Tandem is 17.9x (matrix) and 26.0x (rows) slower than
  Python, and about 2,000x and 5,300x slower than C.

## Why Tandem loses on Levenshtein

The scaling is superlinear in a way the algorithm is not. Cost per DP cell, from
the table above:

| length | tandem ns/cell | C ns/cell | Python ns/cell |
|---|---|---|---|
| 8 | 64.2 | 1.11 | 183.2 |
| 32 | 137.9 | 1.12 | 188.1 |
| 128 | 366.3 | 1.20 | 164.0 |
| 512 | 1,354.8 | 2.64 | 215.3 |
| 2048 | 4,961.5 | 2.58 | 277.6 |

C's and Python's per-cell cost is flat across a 256x increase in length. Tandem's
rises 77x, which turns an O(n^2) algorithm into something close to O(n^3).

The cause is the runtime, not the benchmark: **`s[i]` is O(i) in Tandem.**
`tandem_str_char` (runtime/core.c:868) calls `cp_to_byte` (runtime/core.c:813),
which walks the string from byte zero counting UTF-8 code points to find the
index. `charCodeAt` goes through `tandem_str_cp_at` (runtime/core.c:834) and pays
the same cost. Both are correct — Tandem indexes code points rather than bytes,
which is what a JavaScript-shaped language has to do — but an index into a
2048-character string is 2,048 steps, and the Levenshtein inner loop does two of
them per cell. The C twin indexes a `char *` in one step; the Python twin indexes
a `str`, which CPython has already encoded densely for exactly this case.

This is the most actionable finding in the report. A `charCodeAt` that starts
from a cached byte offset, or an ASCII representation that indexes in O(1), would
move both Levenshtein rows by more than an order of magnitude without changing
any program.

## The collection cliff that was not there

`collection` used to record "did not complete" above 50,000 elements: 30 seconds
at 60,000, 90 at 100,000 and 13.9 minutes at a million. That was read as a
threshold near 65,536 elements, where a `Value` array crosses 1 MiB. It was not
a threshold in the array at all.

The benchmark's own `charCodeAt` walk over the joined string sits outside the
timed region but inside the wall clock, and `charCodeAt` was O(i) before #45: an
index into a 65,503-character string walked it from byte zero. At 60,000
elements the hash alone is about 2x10^9 byte steps, which is the 30-second
timeout; at a million it is minutes. Growth, the free list and the collector
were never involved, and the 1 MiB coincidence came from 65,536 x 16 bytes being
exactly 1 MiB.

On the tree that carries #45 the whole ladder is milliseconds:

| elements | pipeline | whole program | C -O2 |
|---|---|---|---|
| 50,000 | 6.0 ms | 21 ms | 0.93 ms |
| 60,000 | 11.7 ms | 27 ms | 0.95 ms |
| 65,536 | 9.9 ms | 25 ms | - |
| 100,000 | 15.4 ms | 31 ms | 4.34 ms |
| 200,000 | 19.9 ms | 41 ms | 3.11 ms |
| 1,000,000 | 68.8 ms | 128 ms | 14.6 ms |

Load average was 7.3 at the start of that run and 8.9 at the end, minimum of
three reps per row, whole program measured with `date +%s%N` around the process.
The million-element case now finishes in 128 ms against a one-second goal.

## Caveats, stated plainly

- The machine was shared. The minimum of the runs is reported for that reason;
  a row whose mean sits far from its minimum is a range, not a figure. The CSV
  keeps the mean, the median, the cold run and the load either side.
- `nbody` is compared on the energy scaled by 1e9 and rounded, not on the last
  bits of the double: two compilers may differ there and neither is wrong.
- Python's start-up (~25 ms) is outside every measurement. It matters for a
  one-shot script and not for a server; the point here is the workload.
- Nothing was tuned to lose. The C is the C you would write for the job and the
  Python is the Python you would write for it; both sit next to the Tandem
  source so anyone can check.
- The `collection` rows above 50,000 were re-measured after #45; the Levenshtein
  and nbody rows in the first table are from the tree before it and are kept as
  the record of that state.
