# Benchmark results: Tandem against C and Python

## The S9 baseline: the twenty-two rows, own backend against clean main (30 December 2026)

The twenty-two rows below are the first whole-table pass through the own
backend, taken by `benchmarks/bench-22.sh` at main `a066b5ce` (30 December
2026). The base column is that same tree building the default path (LLVM IR and
clang), the head column is `TANDEM_BACKEND=own` (the frame-slot backend, no IR
passes yet — the stage this unit starts), and the C column is
`clang-23 -O2 -lm` of each row's `.c` twin. Fifteen interleaved rounds per row,
the arm order rotated every round, on `beasted` (Intel i7-7600U, 2 cores / 4
threads, 15 GiB); the 1-minute load is printed per row beside the numbers and
ran 4.04-9.35 through the pass. Each passing row was repeated inside its timed
region to clear 50 ms of Tandem work, the repeat count is printed, and the
reported figure is the per-repetition cost. The delta column is the median of
the per-round paired deltas `(head - base) / base`.

| workload | size | own ms | clean main ms | C ms | own/C | at 1.00x | reps | repeat | own timed total ms | delta vs clean main | load |
| --- | --- | ---: | ---: | ---: | ---: | :--: | ---: | ---: | ---: | ---: | --- |
| levenshtein-matrix | 8 4000 | 104.627 | 1.802 | 0.484 | 216.17x | fail | 15 | 1 | 104.6 | +5717.0% | 4.93-5.27 |
| levenshtein-matrix | 32 300 | 126.608 | 1.258 | 0.450 | 281.35x | fail | 15 | 1 | 126.6 | +9775.8% | 4.93-4.93 |
| levenshtein-matrix | 128 20 | 106.739 | 1.152 | 0.478 | 223.30x | fail | 15 | 1 | 106.7 | +9135.7% | 4.69-4.93 |
| levenshtein-matrix | 512 1 | 79.812 | 0.878 | 0.755 | 105.71x | fail | 15 | 1 | 79.8 | +8937.7% | 4.64-4.69 |
| levenshtein-matrix | 2048 1 | 1569.775 | 15.367 | 7.456 | 210.54x | fail | 15 | 1 | 1569.8 | +10291.4% | 4.04-4.35 |
| levenshtein-rows | 8 4000 | 145.171 | 1.809 | 0.881 | 164.78x | fail | 15 | 1 | 145.2 | +7664.6% | 4.27-4.49 |
| levenshtein-rows | 32 300 | 385.482 | 2.669 | 0.890 | 433.13x | fail | 15 | 1 | 385.5 | +13264.9% | 4.49-5.73 |
| levenshtein-rows | 128 20 | 113.743 | 0.957 | 0.700 | 162.49x | fail | 15 | 1 | 113.7 | +11785.4% | 8.77-8.77 |
| levenshtein-rows | 512 1 | 84.138 | 0.851 | 0.407 | 206.73x | fail | 15 | 1 | 84.1 | +11627.4% | 8.77-9.35 |
| levenshtein-rows | 2048 1 | 1278.808 | 12.123 | 6.828 | 187.29x | fail | 15 | 1 | 1278.8 | +11689.4% | 7.12-9.24 |
| levenshtein-batch | one run | 231.173 | 1.835 | 1.387 | 166.67x | fail | 15 | 1 | 231.2 | +13759.3% | 6.63-6.90 |
| nbody | 200000 | - | - | - | - | - | - | - | - | - | own backend failed to build |
| nbody | 1000000 | - | - | - | - | - | - | - | - | - | own backend failed to build |
| bintree | 14 2 | 23.113 | 4.4067 | 7.804 | 2.96x | fail REGRESSED | 15 | 3 | 69.3 | +426.6% | 6.75-6.90 |
| bintree | 16 4 | 283.976 | 42.334 | 76.039 | 3.73x | fail REGRESSED | 15 | 1 | 284.0 | +520.9% | 6.75-7.79 |
| collection | 20000 | 3.294 | 0.746 | 0.572 | 5.76x | fail | 15 | 11 | 36.2 | +312.4% | 7.79-7.97 |
| collection | 50000 | 5.891 | 1.782 | 1.377 | 4.28x | fail | 15 | 13 | 76.6 | +284.3% | 7.89-7.97 |
| collection | 100000 | 18.043 | 4.111 | 3.761 | 4.80x | fail | 15 | 7 | 126.3 | +319.6% | 7.89-8.14 |
| collection | 200000 | 21.577 | 5.748 | 4.750 | 4.54x | fail | 15 | 3 | 64.7 | +275.4% | 6.78-7.52 |
| collection | 1000000 | 141.938 | 35.037 | 32.136 | 4.42x | fail | 15 | 1 | 141.9 | +308.9% | 7.56-8.04 |
| string-parts | one run | 22.141 | 0.169 | 0.467 | 47.46x | fail REGRESSED | 15 | 2 | 44.3 | +13205.3% | 7.11-7.56 |
| map-set | one run | 1575.769 | 817.640 | 620.762 | 2.54x | fail | 15 | 1 | 1575.8 | +87.8% | 6.35-7.42 |

**No row passes in the own backend.** Clean main passes three of the same
twenty-two rows on this pass — `bintree 14 2` (4.407 ms against C's 7.804,
0.56x), `bintree 16 4` (42.334 against 76.039, 0.56x) and `string-parts`
(0.169 against 0.467, 0.36x) — and the own backend is slower on all three:
+426.6%, +520.9% and +13205.3%. The two `nbody` rows do not build under the own
backend yet (`tandem: own backend failed`), so they have no number to report.
The gaps the passes own, row by row:

- `levenshtein-matrix`, `levenshtein-rows`, `levenshtein-batch` (11 rows,
  105x-433x): the frame-slot backend pays a stack slot and reload on every
  virtual register, with the checked character read and boxed boundary still
  there. Local promotion, folding, leaf inline and bounds-check elision own
  this group.
- `nbody` (2 rows): the build fails in the own backend; the row is blocked
  until the lowering gap is closed.
- `bintree` (2 rows, both passing on clean main): 2.96x and 3.73x against C,
  and 5.2x and 6.7x slower than clean main. Recursion and allocation sit in
  the frame-slot call path; passing rows may not end more than 2% slower.
- `collection` (5 rows, 4.3x-5.8x): the closure call path and the per-element
  `Str` allocation; closure calls and inline own this group.
- `string-parts` (1 row, passing on clean main): 47.5x against C, +13205% on
  clean main; per-character read plus builder write path.
- `map-set` (1 row, 2.54x): not a codegen gap (see the exception list above);
  the backend must not regress it and here it is 1.93x slower than clean main.

The compile-time half of the same gate is measured on the same box, in the
same quiet window, by `bench-22.sh --compile-time`:

| step (`benchmarks/map-set.tdm`) | median | min-max | reps | load |
| --- | ---: | ---: | ---: | --- |
| `tandem check` (parse + analyse) | 3.8 ms | 3.2-4.0 ms | 5 | 1.29-1.29 |
| `tandem ir` (program IR emission) | 4.7 ms | 3.7-5.4 ms | 5 | 1.29-1.29 |
| `tandem build` (warm runtime cache, `--keep`) | 16.39 s | 16.09-16.76 s | 5 | 1.23-1.61 |
| `clang -O3 -c` on the merged runtime+program bitcode | 17.32 s | 16.96-17.67 s | 3 | 1.54-2.32 |
| own backend, default (`-O3`) | 59.7 ms | 57.3-65.9 ms | 5 | 2.32-2.32 |
| own backend, `-O0` (frame slots) | 59.3 ms | 58.1-69.8 ms | 5 | 2.32-2.32 |

The own backend compiles `map-set` in 60 ms against clang's 17.3 s on the
merged bitcode (and the whole LLVM-path build's 16.4 s): the compile-time cost
is not the problem the table is about. `--keep` bypasses the program cache, so
the `tandem build` row is a real compile every time.

## The verdict: wall-clock time, the twenty-two rows at `d2f9356` (27 December 2026)

**2 of 22 rows are at or under 1.00x on this pass: `bintree` 14 x2 (0.68x), `bintree` 16 x4 (0.62x). The other 20
are above 1.00x** and named with their reasons under "The 20 rows over 1.00x
(the exception list)" below. Geomean tandem/C over the twenty-two rows is
2.076x.

**The timed table is the verdict; the retired-instruction table underneath is
the diagnostic that explains a row.** A row passes when Tandem's median wall
time is at or under C's, never on its instruction ratio. **A passing row must
have at least 50 ms of Tandem work inside its timed region.** Every row in this
pass carries the repeat count that gave at least 50 ms of Tandem work; the
repeat count is a column in the table and the Tandem timed total (`tandem ms x
repeat`) is printed beside it.

One fresh pass at **`d2f935633f4983ea5d73180452bf8b573b36813c077330e90dd737168487e626`**
(current main after #704, #705, #712, #713, #716 and #717, 27 December 2026),
measured as 15 interleaved rounds per row of new main, previous main
`b5281b97` and the C twin on one pinned core (`taskset -c 0`), with the arm
order rotated every round; the two passing `bintree` rows were re-measured at
31 rounds because the 15-round pass put them inside the load scatter. Tandem
was built from each tree by its own compiler (`TANDEM_CC=/usr/bin/clang-23`,
emitted program at the default `-O3`, runtime at `-O2`), each C twin from
`benchmarks/<row>.c` by `clang-23 -O2 -lm`. Every row is the **median** of the
interleaved rounds, timings in milliseconds from each program's own monotonic
clock. Machine: `beasted`, x86-64, Intel Core i7-7600U (2 cores / 4 threads),
15 GiB; the 1-minute load across the pass was **11.82 to 15.07** (other lanes
shared the box), printed per row below. The `delta vs b5281b97` column is the
median paired branch-vs-previous-main delta in the same rounds, so every
landing since `b5281b97` is visible row by row. Python was not re-timed on this
pass; the headline table compares new main with the previous main and the C
twin.

| workload | size | tandem ms | C ms | tandem/C | at 1.00x | reps | repeat | Tandem timed total ms | prev main ms | delta vs `b5281b97` | load |
| --- | --- | ---: | ---: | ---: | :--: | ---: | ---: | ---: | ---: | ---: | --- |
| levenshtein-matrix | 8 4000 | 10.667 | 1.586 | 6.73x | fail | 15 | 22 | 234.7 | 13.261 | -24.2% | 12.91-13.88 |
| levenshtein-matrix | 32 300 | 4.660 | 0.691 | 6.74x | fail | 15 | 37 | 172.4 | 7.609 | -43.9% | 12.57-13.41 |
| levenshtein-matrix | 128 20 | 2.654 | 0.763 | 3.48x | fail | 15 | 48 | 127.4 | 2.577 | +1.8% | 12.20-12.57 |
| levenshtein-matrix | 512 1 | 2.695 | 1.037 | 2.60x | fail | 15 | 46 | 124.0 | 2.686 | +4.5% | 12.20-13.15 |
| levenshtein-matrix | 2048 1 | 60.846 | 15.668 | 3.88x | fail | 15 | 3 | 182.5 | 58.145 | +7.4% | 13.15-13.77 |
| levenshtein-rows | 8 4000 | 3.092 | 1.203 | 2.57x | fail | 15 | 67 | 207.2 | 2.431 | +16.6% | 12.85-13.71 |
| levenshtein-rows | 32 300 | 2.379 | 0.906 | 2.63x | fail | 15 | 76 | 180.8 | 1.440 | +64.2% | 12.71-12.73 |
| levenshtein-rows | 128 20 | 2.263 | 0.928 | 2.44x | fail | 15 | 73 | 165.2 | 1.383 | +65.7% | 12.59-12.73 |
| levenshtein-rows | 512 1 | 1.781 | 0.753 | 2.36x | fail | 15 | 59 | 105.1 | 1.655 | +8.8% | 12.59-13.50 |
| levenshtein-rows | 2048 1 | 28.964 | 12.541 | 2.31x | fail | 15 | 4 | 115.9 | 30.103 | -5.1% | 13.50-13.87 |
| levenshtein-batch | one run | 5.310 | 2.049 | 2.59x | fail | 15 | 33 | 175.2 | 3.364 | +41.0% | 13.87-14.12 |
| nbody | 200000 | 53.397 | 44.061 | 1.21x | fail | 15 | 3 | 160.2 | 52.954 | -8.2% | 14.03-15.07 |
| nbody | 1000000 | 204.196 | 160.673 | 1.27x | fail | 15 | 1 | 204.2 | 203.373 | -2.7% | 14.02-15.07 |
| bintree | 14 2 | 5.403 | 7.978 | 0.68x | pass | 31 | 26 | 140.5 | 5.104 | +3.2% | 13.82-14.42 |
| bintree | 16 4 | 40.873 | 66.438 | 0.62x | pass | 31 | 3 | 122.6 | 35.680 | +10.0% | 13.44-14.04 |
| collection | 20000 | 0.539 | 0.466 | 1.16x | fail | 15 | 215 | 115.9 | 0.554 | +9.4% | 13.56-14.04 |
| collection | 50000 | 1.792 | 1.422 | 1.26x | fail | 15 | 79 | 141.6 | 1.626 | +13.1% | 12.65-13.56 |
| collection | 100000 | 6.022 | 3.879 | 1.55x | fail | 15 | 34 | 204.8 | 5.442 | +14.5% | 12.65-13.85 |
| collection | 200000 | 13.824 | 8.972 | 1.54x | fail | 15 | 20 | 276.5 | 13.457 | +9.1% | 13.85-14.33 |
| collection | 1000000 | 56.808 | 28.102 | 2.02x | fail | 15 | 3 | 170.4 | 49.971 | +10.9% | 14.19-14.47 |
| string-parts | one run | 0.156 | 0.048 | 3.26x | fail | 15 | 349 | 54.5 | 0.427 | -61.5% | 13.69-14.19 |
| map-set | one run | 1329.702 | 766.387 | 1.74x | fail | 15 | 1 | 1329.7 | 1258.312 | +4.0% | 11.82-13.69 |

The C column is each row's C baseline built in this pass: `clang-23 -O2 -lm` on
`benchmarks/<row>.c`. `collection` and `string-parts` repeated their workload
inside the timer; their per-rep figures include the cost of the heap garbage
that accumulates across the repetitions.

**What changed since `b5281b97`.** No row crossed the 1.00x line: `bintree` 14
x2 and `bintree` 16 x4 remain the only passing rows. The string work landed:
`string-parts` -61.5% (0.427 ms to 0.156 ms a repetition), `levenshtein-matrix`
8 x4000 -24.2% and 32 x300 -43.9%, `levenshtein-rows` 2048 -5.1%, `nbody`
200000 -8.2% and 1000000 -2.7%. The delta column also records the rows that
moved the other way: `levenshtein-rows` 32 x300 +64.2% and 128 x20 +65.7%,
`levenshtein-batch` +41.0%, and `bintree` 16 x4 +10.0% on its 31-round
re-measurement (IQR +5.4% to +15.5%). That last one is a passing row with a
delta above the 2% gate and is the finding to read out of this pass; the
remaining rows scatter from -8.2% to +14.5% under the shared box.

### The 20 rows over 1.00x (the exception list)

Every row over 1.00x is named here with the reason it is still over the line.
The instruction table below is the diagnostic that explains the emitter-side
gap; it is not the pass mark.

- **`levenshtein-matrix` 8 x4000 (6.73x), 32 x300 (6.74x), 128 x20 (3.48x),
  512 (2.60x), 2048 (3.88x); `levenshtein-rows` 8 x4000 (2.57x), 32 x300
  (2.63x), 128 x20 (2.44x), 512 (2.36x), 2048 (2.31x); `levenshtein-batch`
  (2.59x).** The per-cell loop still pays the checked character read (two
  range tests plus the ASCII flag), the double induction counter conversions
  and a boxed call boundary; the diagnostic instruction table shows the same
  gap on every row (0.997x to 3.87x). `levenshtein-rows` 2048 is the outlier on
  the wall clock: its retired-instruction ratio is 0.997x (parity) yet it takes
  2.31x the C wall time, so its remaining gap is time per instruction (cache /
  code layout), not an instruction-count gap; it stays excepted until that is
  explained.
- **`nbody` 200000 (1.21x), 1000000 (1.27x).** The five-body kernel is ~1.2x
  slower on wall time (1.10x on retired instructions): the boxed numeric ABI
  keeps the inner body from inlining the way clang inlines the C twin.
- **`collection` 20000 (1.16x), 50000 (1.26x), 100000 (1.55x), 200000 (1.54x),
  1000000 (2.02x).** Three closure callbacks per element through
  `tandem_arr_method` plus one heap `Str` per element make the pipeline about
  1.2-2.0x at every size; the repeated timed region also carries the GC of its
  own garbage.
- **`string-parts` (3.26x).** The row clears the 50 ms floor at repeat 349
  (Tandem timed total 54.5 ms): the C twin writes its 800 KB buffer in 0.048 ms
  a repetition, against Tandem's `Builder` at 0.156 ms. #712 and #716 closed
  most of the old 8.86x gap (-61.5% against `b5281b97`), but the row remains
  above the line and stays an exception.
- **`map-set` (1.74x).** The row builds a million map keys as `"k" + n` and
  looks each one up. To reach 1.00x the language would have to stop
  materializing a fresh string per key: a map keyed by a composite (text,
  number) value, or a string type whose short values live inside the value
  slot instead of a heap block. Both have been priced and declined twice
  (a map-set arena at -47 instructions a key, a small-string-in-value at
  -113.9).

## The diagnostic: the same rows in retired instructions, at `387c2a6f`

Instruction counts explain a row; they do not decide it. This table was measured
at **`387c2a6faa1d18a4145162f3e8fb749f2497697066dbfcde4e429e9b262195c0`** (main after
#633, 25 December 2026) and is kept as the diagnostic underneath the timed verdict.

**3 of 22 rows are at or under 1.00x on instructions: `bintree` at depth 14 x2
(0.887x), `bintree` at depth 16 x4 (0.859x), and `levenshtein-rows` 2048 (0.997x).
Geomean tandem/C over the twenty-two rows is 1.613x.**

One fresh pass, timed on 25 December 2026 (03:29Z): both
sides built here at **`387c2a6faa1d18a4145162f3e8fb749f2497697066dbfcde4e429e9b262195c0`**,
Tandem from this tree and the C twin from `benchmarks/<row>.c`, every row measured
as three interleaved reps of Tandem then C back to back, one process at a time.
Instructions retired through `perf_event_open` (`icount`), which do not move with
load; the 1-minute load average was **1.40 to 1.53** through the pass and is
recorded beside every arm in `~/.capy/work/rp-387c2a6f/rows.tsv`. Machine: `beasted`,
x86-64, Intel Core i7-7600U, 2 cores / 4 threads, 15 GiB. Compiler: **clang
23.1.7**: Tandem's emitted program was built by this tree's compiler at its default
`-O3` with the runtime at `-O2` (`TANDEM_CC=/usr/bin/clang-23`), and the C twin
was built by `clang-23 -O2` and linked with `-lm`. Both sides' result lines agreed
on every row. All three reps agreed to within 0.03% on the Tandem side and 0.10% on
the C side for every row.

| workload | size | tandem | C -O2 | tandem/C | at 1.00x |
|---|---|---|---|---|---|
| levenshtein-matrix | 8 x4000 | 21.2M | 5.5M | 3.87x | fail |
| levenshtein-matrix | 32 x300 | 10.6M | 5.2M | 2.04x | fail |
| levenshtein-matrix | 128 x20 | 7.6M | 5.3M | 1.44x | fail |
| levenshtein-matrix | 512 | 5.8M | 4.3M | 1.34x | fail |
| levenshtein-matrix | 2048 | 68.6M | 63.3M | 1.08x | fail |
| levenshtein-rows | 8 x4000 | 9.9M | 5.9M | 1.67x | fail |
| levenshtein-rows | 32 x300 | 6.9M | 5.5M | 1.25x | fail |
| levenshtein-rows | 128 x20 | 6.5M | 5.6M | 1.15x | fail |
| levenshtein-rows | 512 | 5.5M | 4.6M | 1.21x | fail |
| levenshtein-rows | 2048 | 67.4M | 67.5M | 0.997x | pass |
| levenshtein-batch | one run | 11.6M | 8.8M | 1.31x | fail |
| nbody | 200000 | 130.1M | 117.8M | 1.10x | fail |
| nbody | 1000000 | 646.9M | 588.2M | 1.10x | fail |
| bintree | 14 x2 | 21.7M | 24.5M | 0.887x | pass |
| bintree | 16 x4 | 167.1M | 194.6M | 0.859x | pass |
| collection | 20000 | 5.7M | 2.6M | 2.24x | fail |
| collection | 50000 | 13.1M | 6.2M | 2.11x | fail |
| collection | 100000 | 25.1M | 12.1M | 2.08x | fail |
| collection | 200000 | 49.4M | 24.1M | 2.05x | fail |
| collection | 1000000 | 242.7M | 119.1M | 2.04x | fail |
| string-parts | one run | 38.7M | 3.3M | 11.68x | fail |
| map-set | one run | 1.83B | 1.40B | 1.31x | fail |

Tandem's numbers here are retired instructions for the whole process, so the C
column is the baseline that matters: **it is clang 23 -O2**, not the gcc of the
older tables.

The previous official instruction pass was at `69f8ba3` and counted **3 of 22
rows** at or under 1.00x. That table predates #627, which replaced the
`string-parts` benchmark program with the `Builder` shape and #632, which
restored `levenshtein-rows` 2048 to 1.00x on instructions by forcing inline only
for a leaf function with one call site.

**The type rename in #633 changed the corpus.** `number` was removed from the type
table, so every benchmark program was migrated by value to `f64`/`i64`/`char`
annotations, and `levenshtein-matrix`, `levenshtein-rows` and `nbody` are not the
same source text as in the previous pass. The numbers below are for the migrated
programs.

### Rows that moved more than 5% against the `69f8ba3` instruction table

Six rows moved by more than 5% between the two instruction passes, all of them
faster:

- **`nbody` 200000 and 1000000: 1.25x to 1.10x (147.7M to 130.1M, 734.9M to
  646.9M).** #632's leaf-inline rule restored the inlining of `advance` (one call
  site), the change #624 introduced and #626's forced-inline condition had
  reverted.
- **`levenshtein-rows` 8 x4000: 2.16x to 1.67x (12.9M to 9.9M; -22.8%), and 32
  x300: 1.34x to 1.25x (7.4M to 6.9M; -6.8%).** These are the #629/#631 array
  reserve and fill-capacity changes landing after the previous pass, plus #632;
  not bisected per row in this pass.
- **`levenshtein-matrix` 8 x4000: 4.21x to 3.87x (23.0M to 21.2M; -8.0%).** Not
  attributed in this pass; #632 and the #633 type-annotated corpus are the
  changes in between.
- **`string-parts`: 13.36x to 11.68x (44.3M to 38.7M; -12.6%).** #627 changed the
  benchmark program from array push + join to the `Builder`.

Every other row moved by less than 1% on its ratio, and the C baseline is
unchanged on all twenty-two rows.

### The 19 rows over 1.00x on instructions

`levenshtein-matrix` 8 x4000 (3.87x), 32 x300 (2.04x), 128 x20 (1.44x), 512
(1.34x), 2048 (1.08x); `levenshtein-rows` 8 x4000 (1.67x), 32 x300 (1.25x), 128
x20 (1.15x), 512 (1.21x); `levenshtein-batch` (1.31x); `nbody` 200000 (1.10x) and
1000000 (1.10x); `collection` 20000 (2.24x), 50000 (2.11x), 100000 (2.08x), 200000
(2.05x), 1000000 (2.04x); `string-parts` (11.68x); `map-set` (1.31x).

### The diagnostic notes on `map-set` and `string-parts`

- **`map-set` -- 1.31x instructions (1.83B against C's 1.40B).** The row builds a
  million map keys as `"k" + n` and looks each one up. To reach 1.00x the language
  would have to stop materializing a fresh string per key: a map keyed by a
  composite (text, number) value, or a string type whose short values live inside
  the value slot instead of a heap block. Both have been priced and declined twice
  (a map-set arena at -47 instructions a key, a small-string-in-value at -113.9).
- **`string-parts` -- 11.68x in whole-process instructions (38.7M against C's
  3.3M), and 9.23x on the timed table above.** The program
  appends 200,000 pieces into one `Builder` and takes the result once, the same
  shape as `benchmarks/string-parts.c`. The retired-instruction count is dominated
  by the untimed final loop that hashes the 800,000-character result, which is
  ~35M of the 38.7M here (a one-piece run retires 0.93M) and costs about 44
  instructions per character against C's 2. Closing that needs an index into a
  string to be a plain bounds-checked load: today a character read still pays the
  guard that keeps a code-point index honest. That is what a `string` is, not an
  emitter change.

Measured on `archlinux`, an x86-64 Linux machine with **two physical cores and four
threads** (Intel Core i5-3320M) and 11 GiB of RAM, running **clang 23.1.7 and
CPython 3.14.10**, with `scaling_governor=schedutil`, `intel_pstate/no_turbo=0`
and a package temperature of 58 to 64 °C through this pass. The first version of
this table (14 December) was taken on `beasted` with Tandem at `a736270`; the
table above was re-measured on 24 December at `ba3337b`. The suite runs under
`flock /tmp/capy-heavy.lock` so no other compile starts during it; the 1-minute
load average was 2.27 to 3.88 through this pass.

**These numbers were measured while other work was running on the same two
cores, and that is why the suite interleaves.** A block-measured benchmark on
this box held a CPU for **0.15** of its own wall clock — 0.98 ms of CPU per 6.35
ms of wall for `bintree` at depth 16 — against a load average of 3.5 and a
`/proc/stat` steal of 0.0. A row measured language by language, minutes apart,
therefore cannot order a pair whose true gap is under about 2x, and `bintree`
proved it three times: 1.61x, 0.86x and 0.82x for the same two programs. The
table below is the answer to that. One round runs tandem, C and Python back to
back on the same input, the round repeats, and **every row carries the share of
the wall clock each side actually held** so the reader can see which rows the
machine is speaking for.

**A row is a comparison against one toolchain, on one machine state, at one
moment**, and since 16 December the suite stamps all three. `bench-suite.sh`
records the C compiler, clang, CPython, the Tandem commit with `-clean`/`-dirty`,
the CPU model with its thread and core counts, the kernel, the frequency
governor, the turbo state, the package temperature and the load average, and
prints that line directly above the table it generates, with the same thermal
and load state again at the end of the run. Copy the line with the table: a row
that arrives without it is not a measurement.

Both halves of that rule were bought with a wrong number on this page. The
`bintree` rows' **C** column read 21.5 ms on 14 December, 40.6 ms on 16 December
and 27.2 ms on the night of 16 December, with the same `cc -O2` and the same C
source each time — "What this box can resolve" below measures that spread and
finds it is the machine, not the compiler. And the eleven Levenshtein rows were
two days stale and up to 300x wrong, because the code under them changed and
nothing re-ran them.

Method, in full: `benchmarks/README-bench.md`. In short: each workload is one
process sized by `argv`, the same input in all three languages, generated from
one Park-Miller LCG so the strings and numbers are identical; the timed region is
the workload and nothing else, read from the program's own monotonic clock; and
the runner fails a row if the three implementations print different results.

## An earlier wall-clock pass, at `ba3337b` (24 December 2026, kept as history)

This pass is superseded by the timed table at the top of this page.

| workload | size | tandem ms | C ms | Python ms | tandem/C | pass at 1.00x |
|---|---|---:|---:|---:|---:|:--:|
| levenshtein-matrix | 8x4000 | 4.164 | 0.563 | 67.7 | 7.40x | FAIL |
| levenshtein-matrix | 32x300 | 2.848 | 0.629 | 72.4 | 4.53x | FAIL |
| levenshtein-matrix | 128x20 | 2.743 | 0.621 | 64.6 | 4.42x | FAIL |
| levenshtein-matrix | 512x1 | 1.806 | 1.276 | 73.6 | 1.42x | FAIL |
| levenshtein-matrix | 2048x1 | 34.148 | 10.686 | 1773.1 | 3.20x | FAIL |
| levenshtein-rows | 8x4000 | 2.308 | 0.584 | 57.8 | 3.95x | FAIL |
| levenshtein-rows | 32x300 | 1.606 | 0.607 | 67.1 | 2.65x | FAIL |
| levenshtein-rows | 128x20 | 2.003 | 0.599 | 63.4 | 3.34x | FAIL |
| levenshtein-rows | 512x1 | 1.767 | 0.496 | 68.9 | 3.56x | FAIL |
| levenshtein-rows | 2048x1 | 25.070 | 7.763 | 1490.8 | 3.23x | FAIL |
| levenshtein-batch | default | 2.422 | 0.969 | 99.7 | 2.50x | FAIL |
| nbody | 1000000 | 173.571 | 108.225 | 12721.2 | 1.60x | FAIL |
| nbody | 200000 | 30.492 | 21.658 | 2338.8 | 1.41x | FAIL |
| bintree | 14x2 | 2.821 | 4.470 | 30.5 | 0.63x | PASS |
| bintree | 16x4 | 26.977 | 39.043 | 243.0 | 0.69x | PASS |
| collection | 20000 | 0.574 | 0.350 | 2.7 | 1.64x | FAIL |
| collection | 50000 | 1.502 | 0.933 | 6.8 | 1.61x | FAIL |
| collection | 1000000 | 26.185 | 18.005 | 157.3 | 1.45x | FAIL |
| collection | 100000 | 2.463 | 1.729 | 13.7 | 1.42x | FAIL |
| collection | 200000 | 5.029 | 3.500 | 27.6 | 1.44x | FAIL |
| string-parts | default | 1.266 | 0.319 | 19.2 | 3.97x | FAIL |
| map-set | default | 833.459 | 500.739 | 3210.8 | 1.66x | FAIL |

**Wall clock, the pass mark, and the run these came from.** Every row is the median of the
interleaved rounds of `benchmarks/results/20261224T123712Z.csv`, taken on 24 December at
`ba3337b` (`bench-suite.sh --reps 3`, C built by `clang-23` with the suite's own flags, CPython 3.14.10), 1-minute load 2.27 to 3.88 through the pass, package 58 to 64 °C. A row is
**PASS at 1.00x**: Tandem's median time at or under C's. Two of the twenty-two pass —
`bintree` depth 14 x2 at 0.63x and depth 16 x4 at 0.69x. Tandem's own clock is the nanosecond
monotonic one (`os.hrtime`, case 2160), so every row resolves to microseconds and the small
rows read like 0.574 ms instead of rounding to 1.000. Every instruction count for the same
twenty-two rows is in the second table below.

**How to read it.** The suite runs Tandem, C and Python back to back inside one round on the
same input and repeats the round, and every row in the CSV carries the CPU share each side held
and the load average before and after: at load under 2.5 and a share of 0.9 or more the ratio is
a measurement. In this pass the C side of `levenshtein-rows` 512x1 read a share of 0.67 and the
Tandem sides of `levenshtein-batch` and `bintree` 14x2 read 0.83: those four are a direction
rather than a number. Tandem is this tree's compiler; C is `clang-23` with the suite's flags; Python is
CPython 3.14.10, no third-party packages. `x N` after a Levenshtein size is the
round count: the same pair measured N times so that a short string is still a
measurable amount of work. All three languages get the same N in a given row.

`tandem/Python` below 1.0 means Tandem is faster.

**`string-parts` is a ratio against a program, not a shape.** The 3.97x row above is Tandem
against `benchmarks/string-parts.c`, which never builds an array: one `malloc` of the result
and a 4-byte `memcpy` per piece. The suite also carries `benchmarks/string-parts-push.c`, the
same program written the way the Tandem twin is written -- a piece per allocation in a growing
pointer vector, sized once and copied in at the end -- and in the same run it measured **9.980 ms**
(`string-parts,default,c-push` in that CSV). Tandem at 1.266 ms is **0.13x** of that C twin: 8x
faster than the C program with its own shape. Read it as a ceiling rather than a win, because the C
twin allocates a copy of every piece where Tandem pushes a constant literal. Both numbers are true
and they are about different programs, which is why the row is on the exceptions list: what the
3.97x costs is a language whose strings cannot be appended to in place.

### `string-parts` now passes (0.82x), and the benchmark program changed

The row above (1.266 ms, 3.97x) was measured with the old Tandem program:
200,000 strings pushed into an array and joined once. On 25 December the
Tandem twin was rewritten to use the new built-in growable text buffer
(`Builder`), which is **the same shape as `benchmarks/string-parts.c`**: append
every piece into one buffer, take the string once. The old array-push program
measured at the same compiler after the counted-push fix (`701145f`) is
0.721 ms against 0.263 ms = **2.74x**; that number stays on record beside the
new one so the two are not read as the same program getting faster.

At `84d4630` (and its parent `b8e75dc` read 0.219 ms / 0.83x; `bench-suite.sh
--reps 3 --only string-parts`, beasted, i7-7600U, clang-23, CPU share 1.00 on
both sides, load 7.31 at start):

| workload | size | tandem ms | C ms | tandem/C | at 1.00x |
|---|---|---:|---:|---:|:--:|
| string-parts | default | 0.218 | 0.265 | 0.82x | PASS |

This is **not the same program getting faster**: `benchmarks/string-parts.tdm`
changed from array push + join to `Builder.append` + `take`, because the
language now has the text buffer the old row was missing. The old program's
numbers remain above (1.266 ms = 3.97x at `ba3337b`; 0.721 ms = 2.74x at
`701145f`), and `benchmarks/string-parts-push.c` still measures the old shape
in C (7.2 ms in this run, so the new program is 0.03x of it).

## The same rows in instructions, at `141aecc`

This is the same twenty-two rows measured with **retired instructions** through
`perf_event_open`, which do not move with load, at `141aecc`, kept as diagnostic
history: the timed table at the top is the verdict, and an instruction count here
explains a row rather than passing it.

Load was 10.9 to 12.8 through this pass, which is exactly why the column is
instructions and not time; one process at a time, no suite or build alongside it.

| workload | size | tandem | C -O2 | Python 3 | tandem/C | tandem/Python |
|---|---|---|---|---|---|---|
| levenshtein-matrix | 8 x4000 | 30.1M | 5.5M | 501.7M | 5.42x | 0.06x |
| levenshtein-matrix | 32 x300 | 20.3M | 5.2M | 490.0M | 3.86x | 0.04x |
| levenshtein-matrix | 128 x20 | 18.1M | 5.3M | 504.8M | 3.40x | 0.04x |
| levenshtein-matrix | 512 | 14.1M | 4.3M | 489.6M | 3.30x | 0.03x |
| levenshtein-matrix | 2048 | 249.8M | 63.4M | 8,438.6M | 3.94x | 0.03x |
| levenshtein-rows | 8 x4000 | 20.5M | 5.8M | 444.1M | 3.55x | 0.05x |
| levenshtein-rows | 32 x300 | 17.6M | 5.2M | 472.4M | 3.38x | 0.04x |
| levenshtein-rows | 128 x20 | 17.7M | 5.3M | 495.7M | 3.33x | 0.04x |
| levenshtein-rows | 512 | 14.5M | 4.3M | 476.9M | 3.37x | 0.03x |
| levenshtein-rows | 2048 | 209.1M | 63.4M | 8,027.1M | 3.30x | 0.03x |
| levenshtein-batch | one run | 29.6M | 8.4M | 771.8M | 3.53x | 0.04x |
| nbody | 200,000 | 149.9M | 122.4M | 12,853.2M | 1.22x | 0.01x |
| nbody | 1,000,000 | 746.7M | 611.2M | 64,100.9M | 1.22x | 0.01x |
| bintree | depth 14 x2 | 22.1M | 22.3M | 208.0M | 0.99x | 0.11x |
| bintree | depth 16 x4 | 171.6M | 177.1M | 1,411.5M | 0.97x | 0.12x |
| collection | 20,000 | 9.7M | 2.8M | 128.4M | 3.45x | 0.08x |
| collection | 50,000 | 23.3M | 6.8M | 265.3M | 3.43x | 0.09x |
| collection | 100,000 | 45.7M | 13.3M | 490.1M | 3.44x | 0.09x |
| collection | 200,000 | 91.0M | 26.5M | 946.4M | 3.43x | 0.10x |
| collection | 1,000,000 | 450.6M | 131.1M | 4,548.9M | 3.44x | 0.10x |
| string-parts | one run | 137.3M | 6.3M | 2,271.0M | 21.83x | 0.06x |
| map-set | one run | 2,834.7M | 1,385.1M | 14,458.3M | 2.05x | 0.20x |

**Geomean tandem/C over the twenty-two rows is 3.05x.** No row is at or below
0.75x: the best is `bintree` at depth 14 x2 with 0.99x, and the only rows under
1.0x are both bintree sizes.

### `string-parts` at current main: 7.53x, not 21.83x

One row above is out of date by a factor of three. The table was taken at
`141aecc`; the same program at `496c2ec` costs **47,087,863 instructions against
C's 6,251,170 — 7.53x** — measured with `icount`, three reps agreeing to 0.01%, load
5.1 to 6.5. Most of the difference is one change: the character read in the row's
hash loop is inline now (`irgen: an ASCII charCodeAt is a tag test, a bounds test
and a byte load`, 8881d12), so the loop carries no call — its IR holds `ccafast36`
and no `tandem_str_method`.

Two things belong beside that number. **Part of the ratio is the benchmark's
shape and not the language's**: C writes 200,000 four-byte pieces into one
preallocated buffer, while the Tandem program keeps 200,000 separate strings and
joins them, so the same row asks two programs for different work. And **the row is
not a string-building row**: the pushes and the join are 18.7% of it (11.0
instructions a piece and 8.25 a byte), and 79.9% is the final hash loop over
800,000 characters at 47.0 instructions each — of which 22.25 is the read and the
multiply-accumulate and 23.8 is the `% 4294967296` and the double handling around
it.

The other twenty-one rows were not re-measured for this line: a full pass is its
own unit, once the numeric lane's work lands.

Two things this pass says that the wall-clock table cannot. **The three landings
since the previous instruction pass are invisible in these rows**: measured at
`40a0212` and again here, every one of the twenty-two moved by less than 0.6% —
`string-parts` is the largest at −0.58%, and `map-set` at −0.31%. The workloads
that gained most (the fill idiom, the length hoist, the owned-flag exemption) are
not shapes any of these twenty-two contain, so this table is a statement about the
gap to C on these programs and not about the year's progress. And the gap is
concentrated: `map-set` alone accounts for 1.45 billion instructions of it,
`collection` at a million elements for 320 million, and `levenshtein-matrix` at
2048 for 186 million.

**The eleven Levenshtein rows were replaced on 16 December, and the numbers they
held for two days were wrong by up to 300x.** The old rows were measured on 14
Dec at 21:06, a minute before #45 gave strings an O(1) index and twenty minutes
before #47 stopped materialising two one-character strings per comparison. They
were never re-measured, so the table went on reporting 35.8x to 5,336x C for a
workload that had become 6.2x to 12.8x slower than C. What the old rows said is
kept in "Why Tandem loses on Levenshtein" below, with the cause: a table is only
evidence until the code under it changes, and nothing in this file noticed.

The `nbody`, `bintree` and `string-parts` rows above are the 14 December run;
their 16 December re-run is in "Re-measured 16 December: the capability rows"
below, where `bintree` and `nbody` differ because **both** columns moved, neither
program changed, and this box cannot separate the two — see "What this box can
resolve".

**The `map-set` row is 17 December, and it is the first row on this page that a
change of this week's made stale.** `benchmarks/results/20261217T094714Z.csv`,
three repetitions, load 0.79, package 61 °C, Tandem at `1474e7b`, gcc 16.2.1,
CPython 3.14.10, every share 0.99: 1.12 s against C's 455.3 ms and Python's
2.60 s, **2.47x C and 0.43x Python**. The previous row (1.97 s, 3.11x) was
measured before `1474e7b` put the key's fingerprint in the Map's index slot, and
both of its columns moved in this run, so the two numbers are not a before and
after — the change's own measurement is below. The five `collection` rows are neither: they
are the 16 December night run, `benchmarks/results/20261215T233428Z.csv`, nine
repetitions, load 4.6, package 76 °C, Tandem at `dc8cac9` — the first run in
which the suite produced them itself, at every size the table shows. They
replace the 60,000, 100,000, 200,000 and 1,000,000 rows this page carried from a
by-hand measurement, and the million-element row they replace was the most wrong
number on the page: **6.7x C where three runs now measure 2.23x, 2.36x and
2.39x**.

How these ratios were taken, and how far to trust them: the table above is
`benchmarks/bench.sh` on this tree's compiler, `cc -O2` for C, and the fastest
of seven runs, which keeps a scheduling hiccup out of a row but says nothing
about the machine's load. A ratio is the most load-sensitive kind of number
here, because Tandem and the C reference are not scheduled alike, and measuring
the capability benchmarks on a *busy* box makes the gap look **smaller** than it
is: on `beasted` at load 6.6, `nbody` measured 2.0x and `bintree` 1.4x, while at
load 3.0 the same pairs measure **2.24x** and **1.70x** on medians of nine
interleaved runs (`onCpu` 99% and 94% of wall, so neither row was descheduled).
Both figures sit above the stated C bars of 1.2x and 1.1x, so those bars are
aspirational at these sizes rather than met, and any future row should carry the
load average and the CPU share beside it.

## The same rows again, at `974e725`

The instruction pass above was taken at `141aecc`, which is four landings old:
#354, #358, #360 and the owned-flag clear all changed code under it. This is the
same twenty-two rows, three reps each, one process at a time with no suite or
build alongside it, at **`974e725`**, measured with **retired instructions**
through `perf_event_open`. Load was **1.84 to 2.36** through the pass and is
recorded per rep in `~/.capy/work/ms/pass2.tsv`; each cell is the median of three
reps, and the reps agree to **0.016% or better for Tandem and 0.19% for C**
(medians 0.002% and 0.001%). Python's column is the noisy one — up to 6.8% on
`string-parts`, where the interpreter's allocator warm-up is part of the run — so
read the Python ratios as one significant figure.

| workload | size | tandem | C -O2 | Python 3 | tandem/C | tandem/Python | tandem since `141aecc` |
|---|---|---|---|---|---|---|---|
| levenshtein-matrix | 8 x4000 | 27.5M | 5.5M | 501.8M | 4.96x | 0.05x | -8.6% |
| levenshtein-matrix | 32 x300 | 16.6M | 5.2M | 490.2M | 3.16x | 0.03x | -18.2% |
| levenshtein-matrix | 128 x20 | 14.0M | 5.3M | 504.9M | 2.64x | 0.03x | -22.5% |
| levenshtein-matrix | 512 | 10.8M | 4.3M | 489.7M | 2.53x | 0.02x | -23.1% |
| levenshtein-matrix | 2048 | 151.2M | 63.4M | 8.44B | 2.39x | 0.02x | -39.5% |
| levenshtein-rows | 8 x4000 | 17.0M | 5.8M | 444.2M | 2.95x | 0.04x | -16.9% |
| levenshtein-rows | 32 x300 | 13.0M | 5.2M | 472.4M | 2.49x | 0.03x | -26.4% |
| levenshtein-rows | 128 x20 | 12.6M | 5.3M | 495.8M | 2.38x | 0.03x | -28.7% |
| levenshtein-rows | 512 | 10.3M | 4.3M | 477.0M | 2.41x | 0.02x | -28.6% |
| levenshtein-rows | 2048 | 145.9M | 63.4M | 8.03B | 2.30x | 0.02x | -30.2% |
| levenshtein-batch | one run | 21.3M | 8.4M | 771.9M | 2.54x | 0.03x | -27.9% |
| nbody | 200,000 | 149.9M | 122.4M | 12.85B | 1.22x | 0.01x | -0.0% |
| nbody | 1,000,000 | 746.7M | 611.2M | 64.10B | 1.22x | 0.01x | -0.0% |
| bintree | depth 14 x2 | 22.1M | 22.3M | 208.0M | 0.99x | 0.11x | -0.2% |
| bintree | depth 16 x4 | 171.6M | 177.1M | 1.41B | 0.97x | 0.12x | +0.0% |
| collection | 20,000 | 7.2M | 2.8M | 128.4M | 2.59x | 0.06x | -25.4% |
| collection | 50,000 | 17.2M | 6.8M | 265.4M | 2.53x | 0.06x | -26.3% |
| collection | 100,000 | 33.5M | 13.3M | 488.9M | 2.52x | 0.07x | -26.7% |
| collection | 200,000 | 66.5M | 26.5M | 945.6M | 2.51x | 0.07x | -27.0% |
| collection | 1,000,000 | 328.8M | 131.1M | 4.55B | 2.51x | 0.07x | -27.0% |
| string-parts | one run | 47.1M | 6.3M | 2.17B | 7.49x | 0.02x | -65.7% |
| map-set | one run | 2.18B | 1.39B | 14.49B | 1.57x | 0.15x | -23.1% |

**Geomean tandem/C over the twenty-two rows is 2.32x**, down from 3.05x at
`141aecc`. **No row is at or below 0.75x**: the two bintree rows are the only
ones under 1.0x, at 0.99x and 0.97x, and both are single-digit percentages from
parity, which is inside what this box can order for a pair that close.

**Four groups of rows moved, and the two that did not are the check on the
instrument.** `nbody` at both sizes and `bintree` at both sizes are unchanged to
the digit — 149.9M, 746.7M, 22.1M, 171.6M at `141aecc` and again here — which is
what a retired-instruction count should do across a day and a half of other work
when nothing lands on those programs. The rows that moved are the ones the
landings were aimed at:

- **`string-parts` -65.7%** (137.3M to 47.1M), from the phase split and the
  inline character read; its tandem/C fell from 21.83x to **7.49x**, and this is
  the row the phase split was taken on.
- **`levenshtein` -17% to -39%** across eleven rows, the largest at the 2048
  sizes, where the comparison stopped materialising strings per character.
- **`collection` -25% to -27%** at every size, which is a constant factor and
  therefore one cost per element rather than a threshold.
- **`map-set` -23.1%** (2,834.7M to 2,180.9M), of which 138M is #360's key build
  and the rest is the Map's own call path.

**The three largest remaining gaps, with what they are:**

| row | gap to C | where it sits |
|---|---|---|
| `map-set` | **792.1M** | 47% key-string building (ours: format, allocate, collect), 21% the Map's own `set` and `has`, 18% the Set's, 10% the loop and LCG (item 11 of the register) |
| `collection` 1,000,000 | **197.8M** | the array/object row: the same per-element cost at every size, so it is a cost per element and not a threshold — see "The collection cliff" below, and the allocator's free-list and the owned-flag clear |
| `nbody` 1,000,000 | **135.5M** | numeric boxing and the field loads the physics loop makes: the register's B.6-B.8 (unboxed aggregates) territory, not a small diff |

`map-set`'s share of the total gap has halved since `141aecc` (1.45 billion
instructions then, 792 million now), so the three gaps are now of comparable
size rather than one row dominating.

## `map-set`'s key build, one pass over the digits

The row above is at `974e725`. What moved it since is the key a `Map.set` is
given: `"k" + n` builds two million of them, and each one was paying for its
digits twice -- extract a digit at a time backwards, then copy them out in
reverse -- with a `memcpy` call for the one-byte text half around them.

**Where the 232.3 instructions a key that were left after #360 went**, read
at `6dd9266` (this pass's last code commit) with `callgrind` per function and
per line on a one-million-key probe (`p_key`, `~/.capy/work/mapset`; the total
agrees with `icount` to 0.006%):
76.6 extracting a digit at a time, 26.5 copying the digits back, 63.0 the
allocation, 26.9 the collector, 34.0 the concatenation's dispatch and tag
tests, 16.0 `memcpy`, 26.0 the range and integrality preamble. Three changes
came out of that, each measured against the previous commit on `beasted` with
`icount`, three reps, before and after interleaved:

| change | key-build probe, per key | `map-set` |
| --- | --- | --- |
| digits counted first, then written forwards two at a time | 447.6 -> 373.3 | 2,198.6M -> 2,049.8M |
| the text half as one load and one store | -> 358.3 | -> 2,019.8M |
| the emitter names the string-and-number case | -> 337.3 | -> 1,973.8M |

**`map-set` 2,198,568,564 -> 1,973,844,758 instructions, -224.7M (-10.2%),
1.587x C -> 1.425x** against C's 1,385,081,606 (`cc -O2 benchmarks/map-set.c`).
The reps agree to 0.005% within an arm and the load was 9.5 to 11.4 through the
pass, recorded beside each rep in this table. The two concatenation orders were
measured separately on the same runtime so that only the emitter differed:
`"k" + n` 358,267,290 -> 337,267,027 and `n + "k"` 377,268,797 -> 351,267,531.

What is left in a key is the allocation (63) and the collector's 27 on a key
that dies immediately, both priced and declined earlier in the register, plus
the loop that produces the number. The row is not at 1.0 and cannot be by this
route: C formats into a reused stack buffer and copies into a bump arena, and a
language whose `Map` retains the key has to allocate one.

## The twenty-two rows at `27cbd4c`, and the row that went backwards

The table above is at `974e725` and is four days of landings old. This is the
same twenty-two rows at **`27cbd4c`**, three reps of Tandem and three of the C
reference, both built from this tree in the same pass, one process at a time with
no suite or build alongside it. Load was **4.85 to 9.61** and is recorded per rep
in `~/.capy/work/ms2/rows.tsv` (median per cell: `rows.clean.tsv`).

| workload | size | tandem | C -O2 | tandem/C | tandem since `974e725` |
|---|---|---|---|---|---|
| levenshtein-matrix | 8 x4000 | 25.5M | 5.5M | 4.60x | -7.2% |
| levenshtein-matrix | 32 x300 | 14.2M | 5.2M | 2.70x | -14.7% |
| levenshtein-matrix | 128 x20 | 11.4M | 5.3M | 2.15x | -18.5% |
| levenshtein-matrix | 512 | 8.8M | 4.3M | 2.04x | -19.0% |
| levenshtein-matrix | 2048 | 117.8M | 63.4M | 1.86x | -22.1% |
| levenshtein-rows | 8 x4000 | 15.3M | 5.8M | 2.66x | -9.9% |
| levenshtein-rows | 32 x300 | 10.8M | 5.2M | 2.08x | -16.6% |
| levenshtein-rows | 128 x20 | 10.3M | 5.3M | 1.95x | -17.9% |
| levenshtein-rows | 512 | 8.5M | 4.3M | 1.99x | -17.3% |
| levenshtein-rows | 2048 | 116.6M | 63.4M | 1.84x | -20.1% |
| levenshtein-batch | one run | 17.7M | 8.4M | 2.12x | -16.7% |
| nbody | 200,000 | 147.7M | 122.4M | 1.21x | -1.4% |
| nbody | 1,000,000 | 735.7M | 611.2M | 1.20x | -1.5% |
| bintree | depth 14 x2 | 20.4M | 22.3M | 0.91x | -7.9% |
| bintree | depth 16 x4 | 157.5M | 177.1M | 0.89x | -8.2% |
| collection | 20,000 | 7.2M | 2.8M | 2.56x | -0.2% |
| collection | 50,000 | 16.9M | 6.8M | 2.49x | -1.6% |
| collection | 100,000 | 33.0M | 13.3M | 2.48x | -1.5% |
| collection | 200,000 | 65.4M | 26.5M | 2.47x | -1.7% |
| collection | 1,000,000 | 323.1M | 131.1M | 2.47x | -1.7% |
| string-parts | one run | 50.9M | 6.3M | 8.10x | **+8.2%** |
| map-set | one run | 1.97B | 1.39B | 1.43x | -9.5% |

**Geomean tandem/C over the twenty-two rows is 2.090x** -- the geomean of that
one pass at `27cbd4c`, not a standing number for this tree, and it moves with the
tree -- from 2.32x at `974e725`. **No row is at or below 0.75x**; the two bintree rows are the closest,
at 0.91x and 0.89x, where they were 0.99x and 0.97x. **The worst row is
`string-parts` at 8.10x.**

The C column is the instrument's own check: every cell equals its `974e725`
value within the three significant figures that table was printed at, so the box
and `cc` are the same as then and the two passes are comparable. Two cells of the
new table need their spread carried with them. `map-set`'s reps agree to 0.39% for
Tandem but only **1.34% for C** — that program's count depends on the alignment
its `strcmp` and `memcmp` read at, so its ratio carries about ±0.7% and 1.43x is
one significant figure past the decimal. `string-parts`' reps agree to 0.001% on
both sides, which is what makes the regression below a measurement and not a
scheduling accident. Three C reps were dropped as `icount` fork failures (2,838
and 2,840 instructions, the wrapper's own start-up) and measured again.

Python is not in this table. Its column is the interpreter's own instruction
count, roughly ten times the work per row, and this pass is about the ratio to C;
the `974e725` Python values are still on the page above and are four days old.

### The row that went backwards: `string-parts` +8.2%

**`string-parts` is 50,946,497 at `27cbd4c` against 47,087,301 at `974e725`,
+3.86M, and it is the only row above the 0.05% band in the upward direction.**
It was bisected by building the compiler at each candidate and counting the row
with `icount`: the first bad commit is **`2b670cc` "runtime: a character read
above ASCII is one decode, not a method call"** (21 December, the string lane's
work), and it is nearly all of the movement — its parent `d7bc6bb` measures
47,144,814 and the commit itself 50,344,086, **+3.20M (+6.8%)** in one step, on
three reps that agree to 0.002%.

The mechanism is the *guard*, not the read. That commit added a wide arm to the
emitter's `charCodeAt`, and the guard that chooses between the arms changed shape
in the generated code as a result: where the old build emitted two
`ucomisd`/`jbe` pairs and a flag test — eleven instructions before the byte load —
the new build emits the comparisons as packed SSE selects (`cmpltsd`, `andpd`,
`movd`, `testb`) and reloads the `-1.0` constant with `movsd` instead of comparing
against memory, which is thirteen. The rest of the four instructions a character
that the row pays is layout: the read's block is no longer the fall-through out of
the guard. `string-parts` reads 800,000 characters in its final loop, so four a
character is 3.2M.

The commit's own measurements were about the non-ASCII arm and were right about
it: `utf8-validate` at 2,000,000 fell 6.7% and the accented read 20% a character.
The row it hurt is the all-ASCII one, whose guard it did not intend to touch —
and the two rows live in different lanes' tables, which is how a trade like this
goes unseen.

### Repaired after the pass

The two range tests are branches in the emitted IR again, with the wide arm
hanging off the point where the index is already inside the string; nothing is
reverted and the wide read still answers a character above ASCII in one decode.
Measured on `beasted` at the repair's head, `icount`, three reps of each of the
three arms interleaved in one pass, load 6.49-6.71, identical answers on every
probe:

| probe | before the wide read | at `27cbd4c` | repaired |
| --- | --- | --- | --- |
| `string-parts`, 800,000 ASCII characters | 47,144,473 | 50,946,063 | **47,746,274** |
| the same loop alone, 800,000 | 43,537,375 | 46,738,465 | **43,538,568** |
| `utf8-validate`, 2,000,000 | 1,604,290,518 | 1,463,294,683 | **1,453,295,374** |
| the accented read, 2,000,000 code points | 673,179,641 | 527,180,729 | **519,180,983** |

The ASCII loop is back to where it was (+0.003%, 1,193 instructions on 43.5M)
and `string-parts` recovered 3.20M of the 3.80M, so the row stands at **7.59x**
against the same C at 6,291,356. The 0.60M it keeps is layout in the join half of
that program, which the emitter does not touch. Both wide probes are now 0.7% and
1.5% *better* than the arm that caused the regression, because the wide arm no
longer re-tests a range it was handed.

**The table above is still the pass at `27cbd4c` and its geomean is still
2.090x.** This repair was measured on the three probes it was aimed at, not on
all twenty-two rows, so it is not folded into that number; several rows read
characters in their inner loops and would move with it.

## What the numbers say

**Tandem is close to C on loops that do not allocate, and falls away wherever the
inner loop touches a string per iteration or allocates per element.**

- `nbody` is Tandem's best result: 289.2 ms against C's 141.2 ms over a million
  steps, 2.05x, and 56x faster than Python, measured in a round where both sides
  held 0.94 and 0.99 of a CPU — so this one is a measurement, not a direction.
  The inner loop is arithmetic on class fields with one `Math.sqrt`; nothing is
  boxed and nothing is allocated.
- `bintree` was 1.6x C and 6x Python at depth 16. In the interleaved table it is
  0.90x C at 0.86 against C's 0.98 share — Tandem's side is the inflated one, so
  its true ratio is at most 0.90 and the honest statement is parity, not a win.
  The shape it was optimised to is measured by `benchmarks/bench.sh`, whose
  interleaving predates the suite's: **0.73x C** on the default shape, 54.2 ms
  against C's 73.8 ms on medians of nine interleaved runs at load 5.24, with
  `onCpu` 98% of wall for Tandem and 81% for C, so 54.2 ms against C's 73.8 ms on medians of nine
  interleaved runs at load 5.24 (`onCpu` 98% of wall for Tandem, 81% for C, so
  neither side was descheduled and the same protocol at load 2.5 gave 53.3
  against 71.6 ms, so the ratio does not depend on which load it was taken at.
  Two things went, in this order. The allocator's free-list walk was two instructions
  doing 25 empty-list probes per node, and removing them with a non-empty-class
  mask took 29% off the benchmark, 116.4 ms to 85.9 ms. Then the constructor
  stopped re-checking the parameters its call sites had already proved -- two
  `tandem_is` calls per node, 2.1M per run -- for a further 1.6x, 86.6 ms to
  54.2 ms. One node per element is a chain of correlated allocations the
  collector handles well, unlike a million independent strings.

- `levenshtein-batch` is 0.06x Python — Tandem is 16x faster — and 7.76x C at
  1.00 against C's 0.62 share, which makes the C side look better than it is: the
  row DP itself was never the problem.
- At 8 and 32 characters Tandem beats Python by 15x and 21x on the rows
  implementation (0.06x and 0.05x, both at a 1.00 share on both sides). There is
  no crossover left to find: after #45 and #47 Tandem is ahead of Python at every
  size in the suite, and the Python side of those old rows was dominated by
  pre-fix string indexing.
- At 2048 characters Tandem is 0.07x (matrix) and 0.05x (rows) Python — 14x and
  20x faster — and 12.89x and 9.13x slower than C, both at 0.86 or better share. That last ratio is the
  instruction-level gap that remains once the algorithm is the same in both:
  about 20 ns per DP cell against C's 1.2 ns.

The constructor check is worth a note on method. The profile put `tandem_is` at
19% of `bintree`'s samples, and removing it bought 38% of the wall time; the same
thing happened to the allocator mask the day before. **A sample share is a lower
bound on what removing a cost buys**, because the instruction being removed is
also in the way of the code around it: a check in an inlined prologue splits the
hot block and costs more than its own cycles. The rule the change implements is
all-or-nothing per program, which is the honest price of not walking construction
sites: a constructor's parameter checks are dropped only when no construction
anywhere in the program went through a callee the checker could not resolve, so
one `new cls(v)` on an `any` keeps every constructor's prologue check. A large
application that decodes JSON, and so constructs through a value, will most
likely keep all of them. That is the safe side of the trade, not a bug.

One benchmark moved the other way and it is not work: `objects` measured 27.6 to
30.5 ms, but a copy of it with one unused function added -- built with the same
compiler -- runs faster than both at 24.9 ms, so that benchmark is layout
sensitive by more than the size of this change.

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

That is what landed: a34169f (#45) gives a string an O(1) index and the cached
seek described above, 1da450a (#47) compares subscripts as code points without
rescanning, and 48e3cd0 (#50) caches the code-point count. The Levenshtein rows
and the ns/cell table above are the *pre-fix* measurement and are kept as the
record of why the work was worth doing; the collection rows below were
re-measured afterwards.

### Re-measured on 16 December, and what the old rows said

The rows in the table above now come from a run on this box on 16 Dec:
`benchmarks/bench-suite.sh --only levenshtein`, three repetitions (five for the
batch row), minimum reported, load 10.8 to 12.7 recorded beside each row in the
CSV. The C column reproduces the pre-fix C column to within 16% on nine of the
eleven rows — the matrix 512 and 2048 rows differ by 27% and 39% C against C,
which is this box's noise floor at load 12 — so the conditions are comparable and
the Tandem columns are what moved.

What the eleven rows said for two days, and the ratios a reader took from them:

| workload | size | tandem then | tandem/C then | tandem now | tandem/C now |
|---|---|---|---|---|---|
| levenshtein-rows | 8 x4000 | 14.4 ms | 35.8x | 2.61 ms | 6.24x |
| levenshtein-rows | 32 x300 | 43.5 ms | 129x | 2.94 ms | 7.91x |
| levenshtein-rows | 128 x20 | 140.9 ms | 382x | 2.67 ms | 7.13x |
| levenshtein-rows | 512 | 412.8 ms | 1,501x | 2.15 ms | 7.01x |
| levenshtein-rows | 2048 | 27.49 s | 5,336x | 48.4 ms | 8.91x |
| levenshtein-matrix | 8 x4000 | 20.8 ms | 57.6x | 4.57 ms | 11.6x |
| levenshtein-matrix | 32 x300 | 45.0 ms | 123x | 3.78 ms | 10.9x |
| levenshtein-matrix | 128 x20 | 121.9 ms | 304x | 4.17 ms | 8.97x |
| levenshtein-matrix | 512 | 356.5 ms | 512x | 2.92 ms | 3.30x |
| levenshtein-matrix | 2048 | 20.83 s | 1,921x | 84.3 ms | 12.8x |
| levenshtein-batch | 32 pairs x128 | 233.4 ms | 411x | 4.10 ms | 7.03x |

Cost per DP cell, from that run: Tandem 20 to 26 ns at every length from 8 to
2048 against C's 1.2 ns. Flat, which is what the fix was for; the remaining gap
is per-instruction (boxed doubles, bounds tests, arithmetic the optimiser cannot
fold), not algorithmic. A second run on the same box at load 2.3 to 4.4 agreed
within 10% on every Tandem row. The O(n) per cell that the pre-fix table shows
is gone: `s[i]` no longer walks the string, and `a[i-1] === b[j-1]` on two ASCII
strings is one byte load and an integer compare emitted inline, so the DP never
calls the runtime at all — instrumented over a 2048-character run, the
`tandem_str_char_eq` and `cp_to_byte` counters read zero.

## Re-measured 16 December: the capability rows

**Superseded by the interleaved table above, and kept for its analysis.** These
rows were measured in blocks — one language after another, minutes apart — which
is the method the CPU-share column exists to replace. What is still worth reading
here is the explanation of what the fixes bought, not the ratios; the two
`bintree` ratio cells are marked noise below for that reason.

`benchmarks/bench-suite.sh`, 16 Dec 03:58-04:06, Tandem at `ba7bc81`, five
repetitions, minimum reported, load 7.3 to 8.1 per row in
`benchmarks/results/20261215T225111Z.csv`. Load that high flatters Tandem — the
note above says a busy box makes the gap look smaller — so these ratios are
lower bounds.

| workload | size | tandem | C -O2 | C push | Python 3 | tandem/C | tandem/C push | tandem/Python |
|---|---|---|---|---|---|---|---|---|
| nbody | 200,000 steps | 60.4 ms | 29.0 ms | - | 3.52 s | 2.08x | - | 0.02x |
| nbody | 1,000,000 steps | 315.8 ms | 195.1 ms | - | 15.85 s | 1.62x | - | 0.02x |
| bintree | depth 14 x2 | 4.02 ms | 5.07 ms | - | 46.5 ms | 0.79x (noise) | - | 0.09x |
| bintree | depth 16 x4 | 34.9 ms | 40.6 ms | - | 420.5 ms | 0.86x (noise) | - | 0.08x |
| string-parts | 200,000 | 7.14 ms | 0.529 ms | 14.61 ms | 26.0 ms | 13.5x | **0.49x** | 0.27x |
| map-set | 1,000,000 | 2.02 s | 712 ms | - | 4.80 s | 2.84x | - | 0.42x |

Three things in that table are worth more than the numbers.

**`bintree` and `nbody` moved, and this box cannot say why.** The `bintree` C
column is 21.5 ms and 2.4 ms in the December table, 40.6 ms and 5.07 ms here and
27.2 ms in a third run, for the same `cc -O2` and the same `bintree.c`. Tandem's
column moved too: 34.7, 34.9 and 22.2 ms. So this row has read 1.61x, 0.86x and
0.82x against C without a line of either program changing, and the next section
measures how large that spread is. **The `bintree` ratio in this table is not
evidence of anything**, and neither is `nbody`'s at a million steps; the
interleaved 0.73x figure further down is a different measurement and is held to
a different standard.

**`string-parts` is the largest ratio on the page and it is not a codegen gap.**
Against the best-case C twin it is 13.5x; against the C twin written the way the
Tandem program has to be written — allocating per piece rather than growing one
buffer — Tandem is 2x **faster** (7.14 ms against 14.61 ms). The workload is a
shape difference, and a row for it should say which baseline it is quoting.

**`collection` above 50,000 had an owner-shaped hole, and it is filled.** Until
16 December the suite ran `collection` at 20,000 and 50,000 only, so the 60,000,
100,000, 200,000 and 1,000,000 rows were hand-measured and nothing in the repo
could re-check them — including the 6.7x at a million, the largest documented gap
after Levenshtein. `sizes_for` now produces all five sizes, and the hand-measured
million-element row did not survive being made reproducible: **2.23x C, not
6.7x** (3 runs: 2.23x, 2.36x, 2.39x). The 60,000 row is dropped rather than
kept — no runner size produces it and it carried no C or Python number.

The rule that fell out of both repairs: **do not publish a row the runner cannot
produce.** A number with no command behind it has no owner, and the next
afternoon it is wrong with nobody to notice.

## A string's length, once per loop

`for (let i = 0; i < s.length; i++)` asked the runtime for the string's
code-point count on every pass. On a one-million-character string that is a
million `tandem_str_cp_length` calls, and each loop test paid for one.

Measured with `icount` (`perf_event_open` retired instructions, which do not move
with load) on `beasted`, 17 December 2026, at `df4fee0` and at the head that
hoists the length. Both numbers are for a whole program run:

| probe | before | after | per iteration |
| --- | --- | --- | --- |
| `for (let i = 0; i < s.length; i++) h += i;` | 34,435,450 | 29,436,319 | 34.4 -> 29.4 |
| `for (let i = 0; i < s.length; i++) h = (h * 131 + s.charCodeAt(i)) % 4294967296;` | 138,436,203 | 130,436,466 | 138.4 -> 130.4 |

The probes are ten lines each and are reproduced here so the count can be taken
again:

```tdm
fn hashText(text: string): number {
  let h = 0;
  for (let i = 0; i < text.length; i++) {
    h = (h * 131 + text.charCodeAt(i)) % 4294967296;
  }
  return h;
}
const s = "7".repeat(1000000);
const h = hashText(s);
println("len=" + s.length + " hash=" + h);
```

```tdm
const s = "7".repeat(1000000);
let h = 0;
for (let i = 0; i < s.length; i++) h += i;
println("len=" + s.length + " h=" + h);
```

**The saving is 5 to 8 instructions an iteration, not the order of magnitude the
first reading suggested**, and saying so is part of the record: the length load
was one call and a convert, while what remains is the loop's own scaffolding --
the counter and the accumulator live in allocas and every test goes through a
tagged-boolean `select`/`icmp` pair. 29 instructions an iteration against C's
4.15 is unboxing work, and it is somebody's next unit rather than this one.

## An append inside a loop that also counts

`s = s + x` grows in place when nothing else refers to the buffer, and the
emitter enforces "nothing else" by clearing the string's owned flag before any
read of an append-mode variable: a callee could keep the pointer, so after a read
the next append has to allocate and copy the prefix. That is correct, and it is
quadratic the moment a loop observes the string it is building. Twenty thousand
appends of one digit plus twenty thousand `s.length` reads cost **346,708,539
instructions** with the clear and **5,794,582** without it, which is **59.85x**.

The count is the one reader where the clear is unnecessary: `tandem_str_cp_length`
reads the header and returns a double, so it cannot store the pointer. Only that
reader is exempt, and the exemption is a call site rather than a rule -- a read
that goes through an ordinary function still clears the flag:

| probe, 20,000 appends of `i % 10`, `icount`, module-scope heap | before | after |
| --- | --- | --- |
| `total += s.length` | 346,708,539 | 5,794,582 (**59.85x**) |
| `total += capture(s)`, an ordinary function | 347,604,802 | 347,604,982 (unchanged) |

Both numbers are from `perf_event_open` retired instructions, which do not move
with load, and each was taken twice with the same answer. The second row is the
guard: a call that could capture keeps the copy, so the change cannot turn a
missed capture into a use-after-free. Cases 1250 and 1251 pin both shapes.

## An append of a short literal, written inline

`s = s + "x"` on a local that only ever receives appends called
`tandem_str_append` on every one of them: a call, two header loads the callee
redid, a byte scan to learn that a literal is ASCII, and a return. The literal's
length and ASCII-ness are compile-time facts and a literal cannot alias the buffer
being written, so the emitter now writes the bytes, the terminator, the length and
the code-point count itself when the slot holds an owned string with room, and
falls back to the call otherwise.

Per append, `icount`, 20,000 iterations, string at module scope, the loop's own
cost (759,231 before, 759,970 after) subtracted:

| probe | before | after |
| --- | --- | --- |
| `s = s + "5"` — one byte | **100.1** | **27.2** |
| `s = s + "5555555555"` — ten bytes | 114.1 | 29.1 |
| `s = s + (i % 10)` — a number | 239.8 | 239.7 |
| `s + "5"` plus a `s.length` read each iteration | 115.1 | 38.2 |

**A literal append is 73 instructions cheaper and the formatted one is
untouched**, which is the honest shape of this change: the call was most of a
literal append, and almost none of a number append, whose cost is the formatting
it still calls out for. Case 1260 pins the answers on both sides of the 32-byte
limit and on a non-ASCII literal, which takes the call; case 1261 pins the slow
arm's copy: a string handed to a function that could capture it must still be
copied on the next append, and a second name taken before that must keep its own
text.

## What this box can resolve

`beasted` is an i7-7600U: **two cores, two threads per core, four CPUs**, a 15 W
mobile part. Load 3 to 6 from other threads is normal here, which means every
wall-clock row on this page is a measurement of how much of the clock the process
got, not only of what it did with it. That is measurable, and it was measured.

Fifty samples of `bintree` at depth 16 inside one process, timing each round
separately, run from 3.9 ms to 25 ms with a median of 6.6 ms — and they *drift*:
the first rounds of a 3,000-round run are around 4 ms and the last are around 13
ms. It is a continuum that moves within a single process, not two clusters, so it
is not a codegen difference between two builds.

Timing the same rounds on `CLOCK_PROCESS_CPUTIME_ID` beside `CLOCK_MONOTONIC`
says where the rest of the wall clock goes: over 1,500 rounds the mean wall time
was **6.35 ms** and the mean CPU time **0.98 ms**, a ratio of **0.15**, with
1,391 of the 1,500 rounds between 0.1 and 0.2. The process held a CPU for a
seventh of the wall clock it was being timed on.

The obvious culprits are excluded. All four CPUs held 2855 to 3200 MHz
throughout (`scaling_governor=powersave`, `intel_pstate/no_turbo=0`), the package
sat at 74 to 78 °C, and `/proc/stat` reports **steal 0.0**, so this is not a
shared hypervisor or a throttled CPU. Transparent huge pages are `always` but
`AnonHugePages` stayed at 0 kB in every run, so page-size luck is not it either.
It is contention: a single-threaded 20 ms benchmark on an SMT sibling of a box
carrying load 3.5 gets preempted, and a run measured a few minutes apart can
differ by the whole factor.

So the page states its own resolution limit:

- **The suite interleaves now, and that is what changed.** The rows in the table
  at the top were all measured inside rounds, so their ratios are comparisons of
  three numbers taken under the same contention. What remains is that even an
  interleaved round can be unlucky, which is why every row prints the share of
  the clock each side got: `levenshtein-matrix` at 128 x20 reads 26.09x with both
  sides under 0.31, and that ratio is worthless — the same code one size down
  reads 8.61x at 1.00 on both sides.
- **Rows in seconds** — `map-set` at 1.97 s, the 2048-character Levenshtein rows
  — average the preemption out over many more slices and hold their share better
  (0.94/0.98 and 0.86-0.97), so they are the steadiest numbers on the page.
- **The `bintree` figures in "What the numbers say"** come from
  `benchmarks/bench.sh`, which has interleaved and reported `onCpu` since before
  the suite did; they are held to the same standard and meet it.
- **A bisect that builds inside its own measurement session measures the build.**
  Two attempts to attribute the collection pipeline's speedup that way named a
  test-tooling commit and a JSON-parser commit, neither of which can change how
  fast this program runs: eight `make` runs in ninety seconds moved the two fixed
  reference programs from 43 and 29 ms up to 60-122 ms, so a probe measured early
  in the session looked fast and a probe measured late looked slow. Build every
  candidate first, let the box cool until load is under 3, then measure all of
  them in one interleaved session with both endpoints among the candidates.

## The collection cliff: a string walk that looked like a threshold

The first version of this table said `collection` was walled off. At 20,000 and
50,000 elements Tandem was *faster than Python* — 1.14 ms and 3.50 ms against
4.38 ms and 8.48 ms — and somewhere between 50,000 and 60,000 elements it
stopped finishing: 60,000 did not complete in 30 seconds, 100,000 not in 90, and
the million-element case not in 13.9 minutes. That read exactly like a threshold
near 65,536 (2^16): a capacity boundary in the array growth, the free list, or
the collector's heap growth, costing minutes instead of milliseconds to whoever
crossed it.

It was none of those. It was the workload's own hash of the joined string, at the
end of `benchmarks/collection.tdm` and outside the timed region:

```
for (let i = 0; i < text.length; i++) h = (h * 131 + text.charCodeAt(i)) % 4294967296;
```

Both halves of that loop were linear *per access*: `charCodeAt` walked the
string from byte zero to the requested code point on every call, and `.length`
recounted every code point on every call. A single pass over a string of L
characters therefore cost O(L^2). L is 1.09x the element count, so 60,000
elements put the joined string at 65,503 characters — 2^16 was a coincidence, and
the "cliff" was the runner's own 30-second cap landing on a smooth quadratic.
The 50,000 row never looked slow because the table records the timed region
alone: the pipeline was 3.50 ms while the process around it already took 21
seconds.

Two commits removed the quadratic, both now merged: a34169f (#45) indexes a
string in O(1) and caches the last code-point offset it resolved; 48e3cd0 (#50)
caches the code-point count. The workload is linear end to end — a million
elements took 98.3 ms of pipeline in a 260 ms process when the quadratic was
removed, and 4,000,000 elements take 2.15 s.

The 98.3 ms was itself a contended measurement. The same commit, `2400137`,
compiled today and run on a quiet box measures **43.2 ms**: median of 21
interleaved rounds, load 1.84, every CPU share between 0.95 and 1.00. So most of
the distance to the 38.2 ms row above was the box rather than the code. What is
left is real and now has a name:

| compiler | median | minimum |
|---|---|---|
| `2400137` — the tree that recorded 98.3 ms | 43.2 ms | 39.6 ms |
| `3f876d3` — the commit before #69 | 39.8 ms | 34.2 ms |
| `6da5388` — #69, the array grows in the arena | **29.7 ms** | 28.4 ms |
| `47a83d0` — the commit before #169 | 33.3 ms | 30.5 ms |
| `2b2759c` — #169, the allocator bitmask | **28.5 ms** | 26.8 ms |
| `d6e9e89` — main at the time of measuring | 29.0 ms | 26.0 ms |

**43.2 ms to 29.0 ms is 1.49x, and it arrives at two commits.**

`6da5388` — *"runtime: grow an array in the arena when it is the newest block"*
(#69) — is the larger half: **39.8 ms to 29.7 ms, about 1.3x**, and it is the
commit that owns the array a million pushes go into. `2b2759c` — *"alloc: skip
empty free lists with a class bitmask"* (#169) — is the other: **33.9 to 28.5 ms,
1.19x**. A small allocation that missed its exact-size bin fell back to the
power-of-two classes, and `free_take` probed every class from the 1 KiB cutover to
31, one empty list at a time; the mask of non-empty classes removed that walk.

Between those two gains this pipeline gets **about 12% slower**, spread across the
commits from `6da5388` to `47a83d0` (29.7 to 33.3 ms) rather than concentrated in
one: the two commits that step furthest, `18eba12`'s object hash index and
`bc01699`'s GC size-class bit scan, each cost 2-7% here, which is at the edge of
what this box resolves and both are wins elsewhere. That drift is the honest
remainder: measured, not attributed, and not worth chasing at this resolution.

Each row was measured in a session where every candidate ran in rotation with
the others, 21 rounds, load between 1.1 and 2.4, every CPU share 0.90 or better;
`2400137` to `6da5388` and `6da5388` to `47a83d0` are same-session pairs, as are
`47a83d0` to `2b2759c`, so every ratio quoted above is a comparison of numbers
taken minutes apart on the same box.

The column above is re-measured after those commits, on the same shared box at
load 2.6 to 6.5 and reported as the minimum of the runs, as everywhere else. The
C and Python columns are from the original quiet run and have not been touched:
they never showed the cliff, which was the point. If anything that makes the
Tandem ratios pessimistic.

Case `600-string-walk-is-linear` now holds this: it walks 131,072 code points
that are two bytes each, so the ASCII shortcut cannot answer them and the cached
seek has to, and fails if the walk takes longer than two seconds. The per-access
form needs several minutes for that string; the current one takes 3.8 ms.

C and Python stay flat throughout: C takes 0.71 ms at 20,000, 4.34 ms at 100,000
and 14.6 ms at a million; Python 4.38 ms, 32.1 ms and 134.7 ms. Python's earlier
757 ms at a million was measured while the machine was at load 12 — 134.7 ms is
the number from a quiet box.

## The search for the next O(n) — a negative result, and one fix it did find

Every speed regression this project has had was one shape: an operation that
walked its input on every call, so a loop over it became quadratic. After the
string walk was fixed, the next one was hunted the same way — by measuring cost
against input size before touching any code. Three shapes, each the one its own
benchmark exercises, each measured on `beasted`:

| shape | sizes | cost per operation | verdict |
|---|---|---|---|
| `s += x` in a loop (`string-build`) | 50k → 400k appends | 40, 30, 35, 30 ns per append | **flat** |
| one Levenshtein cell (`levenshtein-rows`) | 64 → 1024 characters | 9.8, 10.2, 11.4, 15.3, 10.5 ns per cell | **flat** |
| one `Map`/`Set` operation (`map-set`) | 125k → 2M parts | 187, 236, 307, 375, 376 ns per op | **follows memory, then plateaus** |

The first two are flat, so there is nothing left to fix there: appending to a
string does not copy it, and a DP cell neither walks a string nor allocates
(`ascii_char` caches the 128 single-byte strings and `tandem_str_char_eq`
compares code points with a `memcmp`). Tandem's remaining distance to C on those
rows is a constant factor per operation, which is codegen, not an algorithmic
defect.

The third is real but bounded: Tandem is **1.66x C while the table is
cache-resident and 2.5x once it is not**, and C's own cost rises over the same
range (112 → 146 ns), so the growth is memory traffic, not complexity. That is
what `1474e7b` fixed, and its own measurement — old and new built as separate
programs and run in rotation so drift hits both, quiet box, every share 0.97 or
better — is:

| parts | before | after | |
|---|---|---|---|
| 50,000 | 30.0 ms | 26.0 ms | 1.15x |
| 100,000 | 79.0 | 67.0 | 1.18x |
| 150,000 | 125.0 | 96.0 | 1.30x |
| 200,000 | 154.0 | 137.0 | 1.12x |
| 500,000 | 519.0 | 452.0 | 1.15x |
| 1,000,000 | 1269.0 | 1041.0 | **1.22x** |
| 2,000,000 | 2471.0 | 2146.0 | 1.15x |
| 125,000 | 81.0 | 83.0 | level |

`1474e7b` puts the top half of the key's hash in the index slot beside the
position, so a probe that landed on the wrong slot is rejected without reading
`keys[]` at all: one random read per probe where there were two, at the price of
four more bytes a slot. The 125,000 row is why that price is stated: it is level
rather than better there, and that size is where the index array changes which
cache it lives in.

## Coroutine, await and timer costs

Measured on 2026-12-15 on `beasted`, by `benchmarks/coro-cost.sh`: **one shape per
process**, three runs each, load average 18.5 on a 4-core box. Every row is a
per-operation cost divided by a plain function call measured the same way.

| operation | iterations | microseconds per op (min - max of 3) | x plain call |
|---|---|---|---|
| plain function call | 2,000,000 | 0.003 | 1 |
| generator `yield` + resume | 200,000 | 0.043 - 0.111 | ~24 |
| `async` call + `await` on a resolved result (spawn and join) | 50,000 | 0.332 - 0.353 | ~115 |
| `await delay(0)` inside a coroutine | 2,000 | 1.51 - 1.59 | ~520 |
| 10,000 coroutines spawned and joined, ten times | 100,000 | 1.06 - 1.84 | ~420 |
| one shadow-stack push and pop, as two calls | 2,000,000 | 0.006 - 0.017 | ~2.7 |
| zero-delay timer awaited from the top level | 2,000 | 4.33 - 5.24 | ~1,570 |
| `setTimeout` callback, batched 2,000 at a time | 2,000 | 5.62 - 5.97 | ~1,990 |
| `setInterval` at 1 ms | ~440 per 500 ms | 1,150 - 1,191 | clock-bound |

### The row that is the finding: a burst slows the timer path afterwards

`burst-effect` measures the same timer loop twice in one process, with a 10k
coroutine burst between:

| | min | max |
|---|---|---|
| timer round trip before a burst | 1.86 us | 4.71 us |
| timer round trip after a burst | 75.0 us | 207.3 us |

**A 10k coroutine fan-out leaves the process 20-110x slower on the timer path**,
in the same process, from nothing but the burst, and it does not recover between
two consecutive post-burst loops. This is the finding that came out of the first
version of this benchmark being wrong, and it is issue #143. Two candidate mechanisms are worth testing
first, and both are cheap: per-allocation work that walks a chunk list the burst
made long (`block_of`, `chunk_holding`), or a free list the burst made long
(`free_take`). The measurements that separate them are whether the slowdown
scales with the number of coroutines in the burst, and whether a collect or an
idle before the timer loop removes it.

### What the numbers say about the questions that prompted them

**Suspension is the cost, not spawning.** In order: `yield`+resume is **~24
plain calls**, an `async` call and its join **~115**, and a scheduler suspension
(`await delay(0)` in a coroutine) **~520**. Creating a coroutine and running it to
completion is cheap; leaving the scheduler and coming back is what costs, by a
factor of four over the spawn it cancels out. Anyone writing server-shaped code
should read that ordering as where to look, and it would have been invisible in
the first version of this table, where the contaminated timer row dominated
everything.

**A burst is not per-coroutine expensive.** 10,000 coroutines spawned and joined,
ten times over, cost 1.06-1.84 us each — three to five times a single spawn, not
the hundred my contaminated first table claimed. Whatever the burst costs, it is
paid later, by the timer path, which is the row above.

**Always-on shadow-stack frames, measured as shipped.** A frame is five words on
the coroutine's stack written by `tandem_frame_push` and cleared by
`tandem_frame_pop`, two calls per named function. Interleaved runs of the same
benchmark on the same loaded box, minimum of six:

| shape | without frames | with frames | difference |
|---|---|---|---|
| recursive `fib(35)`, 14.9M calls | 0.0079 - 0.0136 us/call | 0.0120 - 0.0203 us/call | +4.5 ns/call, 1.3 - 1.7x |
| `async` spawn + `await`, 50,000 per run | 0.172 - 0.247 us | 0.158 - 0.306 us | inside run-to-run noise |

So the cost per call is about 4.5 ns, which is **under 3% of an async round trip
but 1.3-1.7x of a plain call** whose absolute cost is 8-13 ns. Call-heavy
compute code is where that ratio is visible; the async path, which is what the
feature is for, cannot see it.

The two call-heavy capability benchmarks do not move, which is the number that
decides whether the per-call cost is affordable:

| benchmark | baseline | with frames | ratio to C, before -> after |
|---|---|---|---|
| `bintree` | 116.4 ms | 114.3 ms | 1.4x -> 1.4x |
| `nbody` | 367.8 ms | 367.5 ms | 2.0x -> 2.0x |

Their hot loops allocate nothing and their calls dominate, so if the frame were
going to cost anything visible it would show here. It does not: both changes are
inside the run-to-run noise of this box. The five words per frame therefore stay
on the stack and there is no need to emit the stores inline instead of calling
`tandem_frame_push` and `tandem_frame_pop` — that remains the option to reach for
if a future benchmark does move.

**The estimate this replaced.** One push and one pop,
measured as two calls into a global, is 0.006-0.017 us: about **11% of a generator
yield+resume round trip** (0.072 us) and about **2.3% of an async spawn-and-await**
(0.344 us). That is an upper bound twice over — a real prologue can inline both
stores, and it would push per call rather than per resume — so read it as a range:
between ~0 and those percentages, with them measured.

### One correction kept on the record

The first version of this section reported a zero-delay timer awaited from the
top level at 1.5 **ms** against 4 us inside a coroutine, and called it a property
of the caller. It was not: the benchmark measured every shape in one process and
put the timer rows after a 10k fan-out, so they inherited the burst's aftermath.
In a fresh process the same loop is 4.3 us. The file is now one shape per process
so that cannot recur, and `burst-effect` exists to measure the effect on purpose.
The trap is worth naming: **a row is only valid if it is measured in the same
state as the row it is compared to — conditions, allocation history and pool
state included.** These rows were in the same process and still measured
different states.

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
- The `collection` rows were re-measured after the string walk was made linear
  (see "The collection cliff" above). Against the pre-fix runtime on the same
  box the workload took 3.06 s of process time at 20,000 elements, 20.9 s at
  50,000 and more than 60 s at 60,000 — the figures this table used to report as
  "did not complete".
- The eleven `levenshtein` rows are the same kind of figure and have *not* been
  replaced: they are the pre-fix measurement of a quadratic the runtime no
  longer has, and they are kept as the record of why the fix was worth making.
  Their current numbers are in "Why Tandem loses on Levenshtein".

## Paired measurement: integer loop arithmetic and branchless select (27 December 2026)

This pass measures the codegen pair — a guard-proved loop counter carried as
`i64` through condition, step and subscripts, and a numeric ternary or
min/max conditional assignment lowered to a bit-select of the two doubles —
against clean main at `46e0933e9ef1018bf1fb50fb4495bd533af2d3d8345fabf9b898eb8c6a1fd0bb`,
never against the branch it was written on. Candidate head measured:
`f7389a4b7b18d00c605427cbe9b76737a0090458b92cc13a5315a61f1bfdb914`
(the later commits add tests and documentation only).

Method: beasted (x86-64, 4 threads), 27 December 2026 09:30-09:39Z, 1-minute
load 3.13-9.48 beside each round, 15 rounds per row with the arm order rotated
every round, one core (`taskset -c 0`), each binary built by its own tree's
compiler with `TANDEM_CC=/usr/bin/clang-23` and the `benchmarks/` harness
untouched. `repeat` multiplies the workload's own loop argument, or passes
`BENCH_REPEAT` where the program reads it, so each timed region is about
150 ms; the figures are the measured region divided by that repeat. C is the
`benchmarks/<row>.c` twin at `clang-23 -O2 -lm`, median of three runs at the
same size and repeat. `base ms` and `candidate ms` are the medians of the 15
paired arm samples; the paired median is the median of the 15 per-round
`(candidate/base - 1)` values, with its quartiles. Retired instructions are the
median of three one-run `perf stat -e instructions:u` counts. The load was
high enough that the wall-clock medians carry the stated spread; the
instruction column is the exact diagnostic beneath them.

GATE.md row readings: the two passing rows, `bintree` 14 x2 and 16 x4, came
out at -3.70% (IQR -14.20% to +0.42%) and -7.67% (IQR -14.63% to +10.29%),
neither more than 2% slower. The target rows did not all improve: the
`levenshtein-rows` 32 x300, 128 x20 and 512 rows are 84.73%, 81.08% and 25.47%
slower on the paired median, while the `levenshtein-matrix` 512 and 2048 rows
are faster (-32.84% and -17.03%). Retired instructions rose on every touched
row (+0.91% to +6.20%) and are flat on every row the change does not touch.
On `levenshtein-rows` 2048, branch misses fell from 1,258,332 to 1,093,629
(median of three) while instructions rose from 67,698,025 to 71,898,396: the
branchless select removes the mispredicted min-of-three branches but the
widened loop arithmetic costs more instructions than it saves. This is a
mixed result, not a claim that the target row is faster.

| workload | size | repeat | base ms | candidate ms | C ms | paired median delta | IQR | retired instructions base | candidate | delta |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| levenshtein-matrix | 8 4000 | 54 | 7.316 | 6.686 | 0.995 | -1.14% | -11.73% / +9.68% | 21,839,760 | 22,039,347 | +0.91% |
| levenshtein-matrix | 32 300 | 63 | 6.778 | 6.428 | 1.489 | -5.74% | -16.53% / +2.26% | 10,787,728 | 11,076,964 | +2.68% |
| levenshtein-matrix | 128 20 | 75 | 2.856 | 2.856 | 0.975 | -5.34% | -17.34% / +14.61% | 7,720,094 | 8,047,762 | +4.24% |
| levenshtein-matrix | 512 1 | 126 | 2.390 | 1.558 | 0.868 | -32.84% | -39.34% / -26.57% | 5,873,258 | 6,142,488 | +4.58% |
| levenshtein-matrix | 2048 1 | 9 | 46.586 | 38.508 | 17.550 | -17.03% | -25.27% / -8.63% | 68,916,629 | 73,111,775 | +6.09% |
| levenshtein-rows | 8 4000 | 87 | 2.698 | 2.754 | 1.109 | +9.53% | -10.43% / +13.37% | 10,183,260 | 10,467,216 | +2.79% |
| levenshtein-rows | 32 300 | 99 | 1.489 | 2.773 | 1.013 | +84.73% | +62.01% / +94.84% | 6,926,405 | 7,236,198 | +4.47% |
| levenshtein-rows | 128 20 | 165 | 1.419 | 2.624 | 1.152 | +81.08% | +63.83% / +101.84% | 6,546,446 | 6,879,237 | +5.08% |
| levenshtein-rows | 512 1 | 183 | 1.679 | 2.055 | 1.014 | +25.47% | +16.43% / +34.96% | 5,622,951 | 5,892,372 | +4.79% |
| levenshtein-rows | 2048 1 | 9 | 29.301 | 30.653 | 15.593 | +7.66% | -14.44% / +23.25% | 67,698,025 | 71,898,396 | +6.20% |
| levenshtein-batch | one run | 108 | 3.578 | 3.602 | 2.519 | +12.09% | -8.62% / +38.46% | 12,253,338 | 12,778,669 | +4.29% |
| nbody | 200000 | 9 | 44.905 | 46.018 | 42.012 | +2.65% | -6.52% / +9.98% | 129,948,371 | 129,948,978 | +0.00% |
| nbody | 1000000 | 3 | 225.240 | 232.652 | 173.755 | +7.25% | -3.69% / +10.13% | 645,949,723 | 645,948,896 | -0.00% |
| bintree | 14 2 | 72 | 5.903 | 5.652 | 9.436 | -3.70% | -14.20% / +0.42% | 21,725,732 | 21,725,703 | -0.00% |
| bintree | 16 4 | 9 | 58.780 | 56.049 | 76.106 | -7.67% | -14.63% / +10.29% | 167,151,925 | 167,153,231 | +0.00% |
| collection | 20000 | 441 | 0.892 | 0.819 | 0.508 | -12.41% | -25.63% / +15.53% | 5,801,745 | 5,801,810 | +0.00% |
| collection | 50000 | 195 | 1.907 | 2.015 | 1.831 | +0.01% | -8.48% / +16.13% | 13,177,436 | 13,178,881 | +0.01% |
| collection | 100000 | 84 | 4.245 | 4.029 | 2.680 | -9.00% | -22.94% / -2.30% | 25,300,527 | 25,302,885 | +0.01% |
| collection | 200000 | 48 | 7.758 | 7.967 | 6.285 | +7.19% | -3.13% / +32.59% | 49,779,433 | 49,779,333 | -0.00% |
| collection | 1000000 | 9 | 46.385 | 46.436 | 26.875 | -0.87% | -12.28% / +10.19% | 244,442,655 | 244,442,029 | -0.00% |
| string-parts | one run | 576 | 0.393 | 0.390 | 0.070 | +3.30% | -4.02% / +8.83% | 38,742,657 | 38,741,400 | -0.00% |
| map-set | one run | 1 | 1281.453 | 1296.876 | 806.261 | +1.08% | -11.96% / +10.17% | 1,968,827,099 | 1,968,827,458 | +0.00% |


## The wasm target: four rows, wall time and instructions (evidence, not a gate)

This table is a separate measurement of the **wasm32 build** at the tree that
added the GC chunk recycling (`c16831d` era; head `24f3836` plus the args and
`os.hrtime`/`os.getenv` bridge), not part of the 22-row verdict above and not a
pass/fail gate. It was taken on 27 December 2026 on the same **beasted** box
(Intel Core i7-7600U, 15 GiB, 1-minute load 11.75-17.26 while other lanes
shared it), with **node v26.15.0 (V8 14.6.202.34-node.58)** and
`playground/wasi-shim.js` at this head. Each wasm row is the median of **5**
runs of the timers inside the program (`os.hrtime` inside the timed region);
the native column is `./bin/tandem run` measured the same session, median of 5,
and its instruction count is `perf stat -e instructions:u`. The wasm
instruction column is the whole `node` process (`instructions:u`), which
includes V8 startup and module instantiation — a hello-world Tandem module
costs about **316,500,000** instructions on this node — so the net figure is
shown in parentheses. The wasm module is compiled with the same runtime as the
playground: it is **not** an optimizing comparison; the runtime and generated
program are built `-O0` because the conservative GC stack scan needs values in
linear-memory stack slots (see `docs/wasm-playground.md`), and wasm runs on
V8's JIT, not clang-23's native `-O3`/`-O2` pipeline.

| workload | size | native ms | wasm ms | wasm/native | native instr | wasm instr (node process) | wasm instr minus node baseline |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| nbody | 200000 | 40.671 | 1862.000 | 45.8x | 137,543,185 | 1,301,257,834 | ~985M |
| bintree | 14 x2 | 5.994 | 44.000 | 7.3x | 30,246,878 | 440,104,316 | ~124M |
| collection | 1000000 | 27.799 | 332.000 | 11.9x | 252,014,241 | 1,440,387,890 | ~1,124M |
| levenshtein-rows | 2048 | 28.504 | 219.000 | 7.7x | 75,401,810 | 1,080,303,944 | ~764M |

**What the comparison does and does not mean.** It is evidence that the wasm
target can run these rows and how far it is from native right now under the
GC-safe `-O0` build. It is not a performance verdict on wasm as an engine:
node startup and V8's tiering are outside the program timer, the box was
loaded, the sample is 5 runs, and the instruction count is whole-process with
an approximate node baseline subtracted (only the two right columns' relative
picture is meaningful). It also does not compare against the native table's
numbers from `838b800d`; those were measured under different load and a
different compiler setting. `benchmarks/bench-wasm.sh` reproduces the table's
median times.

## Paired measurement: Builder literal fill (27 December 2026)

The largest remaining wall gap was `string-parts` (8.86x, 0.505 ms against C
0.057 ms at `838b800d`). The loop there is `for (let i = 0; i < N; i++)
parts.append("abcd")`, which the emitter already recognized but still ran one
appending iteration per piece (fourteen instructions a piece, with an `f64`
counter and its NaN guard). This pass answers that counted literal append in
one runtime call: `tandem_builder_lit_fill` computes the trip count, reserves
the buffer once, and fills the repeated 1/2/4/8-byte pattern a qword at a time.
The generic loop remains as the fallback when the count is too large or the
buffer cannot be grown. A separate bug found by the new tests is fixed in the
same unit: a heap-backed builder handed out by `toString()` was not detached
before an append that still fit in its capacity, so the handed-out string
changed under the caller.

Base: clean `main` `c16831dd2b33cd5293c1c034ca10b5c0ed9f833912ff1d7518e1c82c770cc754`.
Candidate codegen head measured: `4cf2a07c9f6b563e1ed0768195235145e5581e4f0747b3d5067d450fab631f1b`
(the later commits are the runtime detach fix, tests and documentation;
current head `d0b20abe82eb753f1b116d52b3bcd3553d3f03f13ce25295a22a2a3d35038710`).
Machine: beasted x86-64, 4 threads, 27 December 2026, 15 alternating rounds
per row on `taskset -c 0`, load 7.72-13.74 beside each row; `repeat` scales
the workload's loop argument or `BENCH_REPEAT` to roughly 150 ms per region.
C is the `benchmarks/<row>.c` twin at `clang-23 -O2 -lm` (median of three).
The table includes the untouched rows as well as the target; the two passing
rows were re-measured separately with 31 alternating rounds because the
15-round pass put them inside the load scatter: `bintree` 14 x2 **-8.26%**
(IQR -19.97%/+8.99%) and 16 x4 **-0.78%** (IQR -7.49%/+7.82%), neither more
than 2% slower. Every row the change does not touch has retired instructions
flat to two decimal places.

| workload | size | repeat | base ms | candidate ms | C ms | paired median delta | IQR | instructions base | candidate | delta |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| levenshtein-matrix | 8 4000 | 54 | 10.691 | 9.060 | 1.089 | -3.99% | -36.26% / +16.94% | 22,042,462 | 22,042,875 | +0.00% |
| levenshtein-matrix | 32 300 | 63 | 21.172 | 18.890 | 1.316 | -10.50% | -28.24% / +29.40% | 11,079,321 | 11,077,598 | -0.02% |
| levenshtein-matrix | 128 20 | 75 | 3.485 | 3.697 | 1.952 | -3.72% | -22.79% / +26.96% | 8,047,542 | 8,048,348 | +0.01% |
| levenshtein-matrix | 512 1 | 126 | 2.263 | 3.214 | 0.825 | +25.39% | -30.63% / +108.34% | 6,142,514 | 6,142,572 | +0.00% |
| levenshtein-matrix | 2048 1 | 9 | 74.089 | 64.232 | 19.641 | -9.60% | -41.21% / +32.38% | 73,112,793 | 73,112,523 | -0.00% |
| levenshtein-rows | 8 4000 | 87 | 4.478 | 4.669 | 2.345 | -21.40% | -33.40% / +28.92% | 10,468,244 | 10,467,568 | -0.01% |
| levenshtein-rows | 32 300 | 99 | 3.652 | 3.904 | 0.986 | +6.23% | -41.30% / +43.19% | 7,237,499 | 7,239,343 | +0.03% |
| levenshtein-rows | 128 20 | 165 | 4.618 | 4.194 | 2.063 | -2.94% | -11.21% / +16.32% | 6,880,432 | 6,880,422 | -0.00% |
| levenshtein-rows | 512 1 | 183 | 2.899 | 2.614 | 1.631 | -7.45% | -22.16% / +3.59% | 5,893,365 | 5,891,984 | -0.02% |
| levenshtein-rows | 2048 1 | 9 | 45.644 | 30.739 | 14.804 | -14.00% | -36.00% / -0.15% | 71,899,810 | 71,900,875 | +0.00% |
| levenshtein-batch | one run | 108 | 3.923 | 4.471 | 2.815 | +4.25% | -13.13% / +55.68% | 12,779,747 | 12,781,346 | +0.01% |
| nbody | 200000 | 9 | 41.048 | 38.852 | 38.696 | -6.90% | -15.64% / +2.97% | 129,948,112 | 129,948,551 | +0.00% |
| nbody | 1000000 | 3 | 181.196 | 201.006 | 147.356 | +7.39% | -3.81% / +14.99% | 645,949,195 | 645,949,766 | +0.00% |
| bintree | 14 2 | 72 | 6.050 | 6.021 | 9.063 | +3.43% | -12.56% / +15.36% | 21,725,594 | 21,724,624 | -0.00% |
| bintree | 16 4 | 9 | 38.280 | 40.069 | 85.946 | +6.89% | -5.06% / +13.85% | 167,152,699 | 167,151,400 | -0.00% |
| collection | 20000 | 441 | 0.548 | 0.595 | 0.367 | +3.16% | -6.73% / +17.93% | 5,801,846 | 5,801,768 | -0.00% |
| collection | 50000 | 195 | 2.379 | 2.648 | 1.302 | +9.49% | +3.50% / +34.06% | 13,177,785 | 13,180,837 | +0.02% |
| collection | 100000 | 84 | 9.887 | 10.158 | 6.651 | +2.67% | -24.83% / +48.79% | 25,303,268 | 25,303,627 | +0.00% |
| collection | 200000 | 48 | 11.415 | 9.084 | 12.758 | -4.38% | -38.37% / +11.01% | 49,779,442 | 49,779,359 | -0.00% |
| collection | 1000000 | 9 | 77.302 | 72.836 | 29.375 | +2.75% | -31.98% / +31.23% | 244,446,036 | 244,446,730 | +0.00% |
| string-parts | one run | 576 | 0.881 | 0.255 | 0.061 | -66.70% | -78.82% / -43.00% | 38,742,095 | 37,542,129 | -3.10% |
| map-set | one run | 1 | 1597.614 | 1837.628 | 839.487 | +4.94% | -10.70% / +24.36% | 1,968,827,358 | 1,968,826,771 | -0.00% |

The target row: **`string-parts` -66.70%** paired median (IQR -78.82% to
-43.00%), 0.881 ms -> 0.255 ms against C 0.061 ms, retired instructions
38,741,400 -> 37,542,000 (-3.10%). It is much closer to C than before but
still fails the 1.00x line; it remains an exception in the verdict above.

## Paired measurement: Builder fill in 32-byte blocks (27 December 2026)

The `string-parts` fill from the previous commit left the row still above C.
A breakdown of its time at new main (`aa2117b`) on beasted, each measurement a
timed loop over 576 repetitions of the 200,000-piece builder:

| shape | ms per repetition |
| --- | ---: |
| new Builder, append loop, take | 0.112 |
| one Builder, clear, append loop | 0.111 |
| new Builder and take, no append | 0.000 |
| clear only | 0.000 |

So the remaining gap was the fill loop itself, not the Builder allocation or
`take` (~0.001 ms a repetition). `builder_fill_pattern` now builds a 32-byte
pattern block once and writes it with 32-byte moves, with 16/8/4/2/1-byte
tails; the old path wrote a qword at a time. The paired measurement at
`aa2117b` against the previous fill (61 alternating rounds on `taskset -c 0`,
`BENCH_REPEAT=576`, beasted, load 7.2-11.1) is:
**string-parts 0.1435 ms -> 0.1371 ms, paired median -7.62%** (IQR -15.46% to
+4.69%), retired instructions 37,544,412 -> 37,172,845 (-0.99%). The row still
fails against the C twin (about 0.03 ms median at the same repeat). The old
`tandem_builder_lit_begin/cursor/end` cursor helpers are now unused and were
removed; the emitter calls `tandem_builder_lit_fill` only.


## Paired measurement: arena limit out of the allocation fast path (28 December 2026)

The re-time above left `bintree` 16 x4 as the one passing row with a delta
above the 2% gate: +10.0% against `b5281b97` (IQR +5.4% to +15.5%) on the
31-round re-measurement. Bisecting the landings between `b5281b97` and
`d2f9356` with `icount` on `benchmarks/bintree.tdm` (depth 16, 4 rounds)
traced it to #706 (`lang/nostd-heap-cost`): the arena-limit code was inlined
into `tandem_alloc`, so every allocation carried a wider prologue and a stack
canary. Retired instructions:

| tree | retired instructions | delta |
| --- | ---: | ---: |
| `b5281b97` | 167,154,207 | base |
| #704 and #705 | 167,161,418 | +0.0% |
| #706 (`lang/nostd-heap-cost`) | 179,741,095 | +7.5% |
| current main `d2f9356` | 179,748,656 | +7.5% |
| fix | 166,105,507 | -0.6% vs `b5281b97`, -7.6% vs `d2f9356` |

The fix keeps `arena_limit_bytes`, `arena_new_chunk`, `arena_limit_oom` and the
whole slow allocation path out of line, keeps `free_take` inlined, and lets the
fast path match its pre-#706 shape; the slow path still runs the
collection-and-retry on the arena budget as documented in `docs/no-std.md`.
Paired wall check of the fixed binary against `d2f9356` on `taskset -c 0`,
501 alternating rounds, load 12.17-12.91: **40.847 ms -> 39.202 ms, paired
median -4.11% (IQR -8.04% to -0.13%)**. Against `b5281b97` the fixed build
retires 0.63% fewer instructions; the 1001-round wall run under load 13.10-19.23
read +3.49% (IQR +0.61% to +7.08%), inside the box's scatter. The row remains
a pass.
## Paired measurement: edit-distance matrix, packed small arrays and the mismatch weight (28 December 2026)

Branch `perf/levenshtein-matrix-parity` at `1708cb7` against clean main
`2c16aec`, 25 interleaved rounds per row, `taskset -c 0`, load 6.5-11.0,
beasted. Every row runs `BENCH_REPEAT=<repeat>` around its usual
arguments, so the timed region is the median millisecond figure
divided by the repeat; the C twin is `clang -O2` of the same `.c`.

| row | size | repeat | base ms | branch ms | C ms | base/C | branch/C | delta |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| levenshtein-matrix | 32 300 | 37 | 3.959 | 4.169 | 0.969 | 4.086 | 4.302 | +5.3% |
| levenshtein-matrix | 128 20 | 48 | 2.912 | 3.045 | 1.074 | 2.711 | 2.835 | +4.6% |
| levenshtein-matrix | 512 1 | 46 | 1.843 | 1.640 | 0.849 | 2.171 | 1.932 | -11.0% |
| levenshtein-matrix | 2048 1 | 3 | 46.170 | 39.782 | 18.437 | 2.504 | 2.158 | -13.8% |
| levenshtein-rows | 8 4000 | 67 | 2.603 | 2.304 | 1.029 | 2.530 | 2.239 | -11.5% |
| levenshtein-rows | 32 300 | 76 | 4.922 | 2.653 | 1.722 | 2.858 | 1.541 | -46.1% |
| levenshtein-rows | 128 20 | 73 | 4.918 | 2.554 | 1.761 | 2.793 | 1.450 | -48.1% |
| levenshtein-rows | 512 1 | 59 | 3.891 | 1.891 | 1.334 | 2.917 | 1.418 | -51.4% |
| levenshtein-rows | 2048 1 | 4 | 63.605 | 30.676 | 24.646 | 2.581 | 1.245 | -51.8% |
| levenshtein-batch | one run | 33 | 6.333 | 3.264 | 2.661 | 2.380 | 1.227 | -48.4% |
| nbody | 200000 | 3 | 66.940 | 68.868 | 54.409 | 1.230 | 1.266 | +2.9% |
| nbody | 1000000 | 1 | 326.143 | 332.309 | 239.996 | 1.359 | 1.385 | +1.9% |
| bintree | 14 2 | 26 | 9.704 | 9.405 | 14.748 | 0.658 | 0.638 | -3.0% |
| bintree | 16 4 | 3 | 67.398 | 71.444 | 121.232 | 0.556 | 0.589 | +5.9% |
| collection | 20000 | 215 | 1.343 | 1.501 | 1.042 | 1.289 | 1.440 | +11.7% |
| collection | 50000 | 79 | 2.407 | 2.510 | 1.874 | 1.284 | 1.339 | +4.3% |
| collection | 100000 | 34 | 8.426 | 8.474 | 5.653 | 1.491 | 1.499 | +0.5% |
| collection | 200000 | 20 | 14.179 | 15.581 | 10.989 | 1.290 | 1.418 | +9.9% |
| collection | 1000000 | 3 | 86.166 | 88.858 | 58.984 | 1.461 | 1.506 | +3.1% |
| string-parts | one run | 212 | 0.209 | 0.209 | 0.092 | 2.272 | 2.272 | +0.0% |
| map-set | one run | 1 | 2138.430 | 2051.954 | 1332.345 | 1.605 | 1.540 | -4.0% |

The five matrix rows the unit targets, in the same run: `8 4000`
-21.2% (5.225 -> 4.116 ms, 4.79x C), `32 300` +5.3% (3.959 -> 4.169,
4.30x), `128 20` +4.6% (2.912 -> 3.045, 2.84x), `512 1` -11.0% (1.843 ->
1.640, 1.93x), `2048 1` -13.8% (46.170 -> 39.782, 2.16x). None of the
five reaches the 1.00x line, and the two shortest-row deltas sit inside
the run-to-run scatter of this box: the same gate one head earlier, at
`af9405e`, read +3.1%, +3.4%, +17.4%, +21.8% and -4.6% for the same five,
and the untouched `collection` rows swung by 25% between the two passes
(load 6.4-11 and 6.5-11). The deterministic diagnostic is the retired
count: on `levenshtein-matrix 512 46` the branch cut branch misses from
339,459 to 40,784 and instructions from 215.4M to 232.9M (+8%), the
load from the 256-entry mismatch table costing two instructions more a
cell than the `cmp`/`je` it replaces.

The neighbouring rows that share the cell: `levenshtein-rows` -46% to
-52% on the four longer shapes, `levenshtein-batch` -48.4%. Passing
rows: `bintree 14 2` -3.0% and `bintree 16 4` +5.9% in this pass, the
latter against -0.1% in the pass before, with no commit between them
touching that benchmark; the scatter on this box is larger than the
effect, and the gate is reread once quiet before merge.

### Quiet reread, 100 interleaved rounds (28 December 2026)

Same head (`f057dd2`) against clean main `2c16aec`, 100 interleaved rounds per
row on `taskset -c 0`; the matrix rows ran at load 0.30-1.13 and the rest at
0.84-11.0. Medians in ms with the interquartile range.

| row | size | repeat | base med | branch med | C med | base IQR | branch IQR | base/C | branch/C | delta |
| --- | --- | ---: | ---: | ---: | ---: | --- | --- | ---: | ---: | ---: |
| levenshtein-matrix | 8 4000 | 22 | 3.279 | 2.865 | 0.467 | 2.818..4.793 | 2.720..4.884 | 7.021 | 6.135 | -12.6% |
| levenshtein-matrix | 32 300 | 37 | 2.332 | 2.388 | 0.427 | 2.294..2.419 | 2.361..2.499 | 5.461 | 5.593 | +2.4% |
| levenshtein-matrix | 128 20 | 48 | 1.482 | 1.508 | 0.460 | 1.471..1.575 | 1.491..1.623 | 3.222 | 3.278 | +1.7% |
| levenshtein-matrix | 512 1 | 46 | 0.912 | 0.917 | 0.368 | 0.900..0.923 | 0.901..0.930 | 2.478 | 2.492 | +0.6% |
| levenshtein-matrix | 2048 1 | 3 | 16.240 | 14.811 | 6.664 | 16.117..16.472 | 14.617..14.974 | 2.437 | 2.223 | -8.8% |
| levenshtein-rows | 8 4000 | 67 | 1.201 | 1.205 | 0.488 | 1.167..1.405 | 1.150..1.405 | 2.461 | 2.469 | +0.3% |
| levenshtein-rows | 32 300 | 76 | 2.277 | 1.398 | 0.725 | 1.510..3.229 | 0.811..1.815 | 3.141 | 1.928 | -38.6% |
| levenshtein-rows | 128 20 | 73 | 1.550 | 0.892 | 0.491 | 1.456..1.849 | 0.845..1.038 | 3.157 | 1.817 | -42.4% |
| levenshtein-rows | 512 1 | 59 | 2.416 | 1.223 | 0.862 | 2.242..2.784 | 1.141..1.299 | 2.803 | 1.419 | -49.4% |
| levenshtein-rows | 2048 1 | 4 | 35.241 | 19.497 | 13.280 | 32.515..39.088 | 18.090..20.364 | 2.654 | 1.468 | -44.7% |
| levenshtein-batch | one run | 33 | 4.567 | 2.660 | 1.879 | 4.219..5.159 | 2.474..3.043 | 2.431 | 1.416 | -41.8% |
| nbody | 200000 | 3 | 49.759 | 49.525 | 39.595 | 46.576..54.744 | 46.288..53.467 | 1.257 | 1.251 | -0.5% |
| nbody | 1000000 | 1 | 244.111 | 246.163 | 197.129 | 238.522..261.727 | 239.438..261.569 | 1.238 | 1.249 | +0.9% |
| bintree | 14 2 | 26 | 7.429 | 7.344 | 11.284 | 7.035..7.938 | 6.944..8.052 | 0.658 | 0.651 | -1.1% |
| bintree | 16 4 | 3 | 25.928 | 25.908 | 35.769 | 25.057..28.151 | 24.815..28.649 | 0.725 | 0.724 | -0.1% |
| collection | 20000 | 215 | 0.407 | 0.412 | 0.252 | 0.388..0.443 | 0.395..0.437 | 1.615 | 1.635 | +1.2% |
| collection | 50000 | 79 | 0.978 | 0.989 | 0.621 | 0.964..1.097 | 0.976..1.073 | 1.575 | 1.593 | +1.1% |
| collection | 100000 | 34 | 1.961 | 1.968 | 1.222 | 1.937..2.017 | 1.946..2.077 | 1.605 | 1.610 | +0.3% |
| collection | 200000 | 20 | 3.899 | 3.957 | 2.564 | 3.850..4.493 | 3.872..4.543 | 1.521 | 1.543 | +1.4% |
| collection | 1000000 | 3 | 34.769 | 35.018 | 24.448 | 28.356..39.001 | 29.868..38.807 | 1.422 | 1.432 | +0.7% |
| string-parts | one run | 212 | 0.101 | 0.102 | 0.044 | 0.096..0.110 | 0.096..0.110 | 2.295 | 2.318 | +1.0% |
| map-set | one run | 1 | 1043.125 | 1043.990 | 661.935 | 943.496..1108.144 | 859.860..1112.470 | 1.576 | 1.577 | +0.1% |

At quiet load the five matrix rows read `8 4000` -12.6%, `32 300` +2.4%,
`128 20` +1.7%, `512 1` +0.6%, `2048 1` -8.8%; the passing `bintree` rows
read -1.1% and -0.1%, and every other row is inside 1.4%. Still no matrix row
reaches 1.00x (6.14x, 5.59x, 3.28x, 2.49x, 2.22x).

## Paired measurement: the flat numeric matrix build (29 December 2026)

Branch `perf/flat-numeric-matrix` against clean main `6a95650`, 100 interleaved
rounds per row on `taskset -c 0` at load 1.88-10.42 (the matrix rows at
1.88-2.29). Each row runs `BENCH_REPEAT=<repeat>`; the C twin is `clang -O2` of
the same `.c`.

| row | size | repeat | base med | branch med | C med | base IQR | branch IQR | base/C | branch/C | delta |
| --- | --- | ---: | ---: | ---: | ---: | --- | --- | ---: | ---: | ---: |
| levenshtein-matrix | 8 4000 | 22 | 2.738 | 2.426 | 0.474 | 2.686..2.865 | 2.392..2.499 | 5.776 | 5.118 | -11.4% |
| levenshtein-matrix | 32 300 | 37 | 2.393 | 1.885 | 0.449 | 2.357..2.593 | 1.848..2.056 | 5.330 | 4.198 | -21.2% |
| levenshtein-matrix | 128 20 | 48 | 1.551 | 1.368 | 0.477 | 1.505..1.641 | 1.337..1.481 | 3.252 | 2.868 | -11.8% |
| levenshtein-matrix | 512 1 | 46 | 0.991 | 0.971 | 0.404 | 0.981..1.029 | 0.947..1.122 | 2.453 | 2.403 | -2.0% |
| levenshtein-matrix | 2048 1 | 3 | 25.234 | 16.130 | 8.109 | 22.133..27.189 | 15.059..18.270 | 3.112 | 1.989 | -36.1% |
| levenshtein-rows | 8 4000 | 67 | 1.386 | 1.347 | 0.633 | 1.244..1.777 | 1.235..1.697 | 2.190 | 2.128 | -2.8% |
| levenshtein-rows | 32 300 | 76 | 0.815 | 0.813 | 0.445 | 0.806..0.845 | 0.802..0.841 | 1.831 | 1.827 | -0.2% |
| levenshtein-rows | 128 20 | 73 | 0.847 | 0.841 | 0.464 | 0.838..0.866 | 0.834..0.857 | 1.825 | 1.812 | -0.7% |
| levenshtein-rows | 512 1 | 59 | 0.665 | 0.667 | 0.356 | 0.654..0.674 | 0.657..0.671 | 1.868 | 1.874 | +0.3% |
| levenshtein-rows | 2048 1 | 4 | 10.893 | 10.903 | 6.003 | 10.570..11.821 | 10.595..12.165 | 1.815 | 1.816 | +0.1% |
| levenshtein-batch | one run | 33 | 1.475 | 1.469 | 0.810 | 1.403..1.624 | 1.424..1.641 | 1.821 | 1.814 | -0.4% |
| nbody | 200000 | 3 | 31.229 | 32.405 | 26.389 | 26.256..36.756 | 25.551..37.396 | 1.183 | 1.228 | +3.8% |
| nbody | 1000000 | 1 | 119.115 | 120.936 | 94.237 | 113.720..130.498 | 114.793..130.145 | 1.264 | 1.283 | +1.5% |
| bintree | 14 2 | 26 | 3.267 | 3.292 | 4.335 | 3.066..3.800 | 3.007..3.892 | 0.754 | 0.759 | +0.7% |
| bintree | 16 4 | 3 | 27.779 | 27.174 | 43.393 | 25.474..31.014 | 25.340..30.788 | 0.640 | 0.626 | -2.2% |
| collection | 20000 | 215 | 0.458 | 0.450 | 0.375 | 0.379..0.575 | 0.368..0.544 | 1.221 | 1.200 | -1.7% |
| collection | 50000 | 79 | 1.150 | 1.100 | 0.947 | 0.959..1.508 | 0.939..1.492 | 1.214 | 1.162 | -4.3% |
| collection | 100000 | 34 | 2.986 | 2.995 | 2.400 | 2.246..3.343 | 2.445..3.396 | 1.244 | 1.248 | +0.3% |
| collection | 200000 | 20 | 4.010 | 3.896 | 3.084 | 3.730..4.819 | 3.665..4.638 | 1.300 | 1.263 | -2.8% |
| collection | 1000000 | 3 | 20.991 | 20.258 | 17.055 | 19.243..23.943 | 19.090..23.276 | 1.231 | 1.188 | -3.5% |
| string-parts | one run | 212 | 0.083 | 0.084 | 0.033 | 0.078..0.093 | 0.078..0.098 | 2.515 | 2.545 | +1.2% |
| map-set | one run | 1 | 1049.865 | 1065.014 | 704.465 | 883.535..1288.575 | 837.200..1308.876 | 1.490 | 1.512 | +1.5% |

The five matrix rows move: `8 4000` -11.4%, `32 300` -21.2%, `128 20` -11.8%,
`512 1` -2.0%, `2048 1` -36.1%. Retired instructions: `levenshtein-matrix 8 4000`
16,748,767 -> 14,044,435 (-16.2%), `512 46` 231,888,274 -> 225,681,024 (-2.7%).
The passing `bintree` rows read +0.7% and -2.2%; every other row is flat within
the load scatter (`collection` -4.3% to +0.3%, `nbody` +1.5% to +3.8% at a higher
load than the matrix rows). Still no matrix row reaches 1.00x: 5.12x, 4.20x,
2.87x, 2.40x, 1.99x against C.

### Re-measured after the S3/S4 backend landings (main `c474826`, 29 December 2026)

Same head, 100 interleaved rounds per row on `taskset -c 0`; the matrix rows ran
at load 1.39-4.25 and the rest at 0.69-7.73.

| row | size | repeat | base med | branch med | C med | base IQR | branch IQR | base/C | branch/C | delta |
| --- | --- | ---: | ---: | ---: | ---: | --- | --- | ---: | ---: | ---: |
| levenshtein-matrix | 8 4000 | 22 | 4.020 | 3.199 | 0.750 | 3.325..4.564 | 2.533..3.814 | 5.360 | 4.265 | -20.4% |
| levenshtein-matrix | 32 300 | 37 | 2.552 | 1.982 | 0.467 | 2.330..3.203 | 1.833..2.411 | 5.465 | 4.244 | -22.3% |
| levenshtein-matrix | 128 20 | 48 | 1.490 | 1.340 | 0.469 | 1.465..1.579 | 1.312..1.432 | 3.177 | 2.857 | -10.1% |
| levenshtein-matrix | 512 1 | 46 | 1.265 | 1.211 | 0.681 | 1.057..1.403 | 1.052..1.425 | 1.858 | 1.778 | -4.3% |
| levenshtein-matrix | 2048 1 | 3 | 27.416 | 22.833 | 16.509 | 24.807..31.793 | 20.192..27.811 | 1.661 | 1.383 | -16.7% |
| levenshtein-rows | 8 4000 | 67 | 2.227 | 2.496 | 1.096 | 1.561..2.591 | 1.538..2.807 | 2.032 | 2.277 | +12.1% |
| levenshtein-rows | 32 300 | 76 | 0.866 | 0.912 | 0.469 | 0.836..0.924 | 0.868..1.044 | 1.846 | 1.945 | +5.4% |
| levenshtein-rows | 128 20 | 73 | 0.847 | 0.870 | 0.465 | 0.837..0.860 | 0.857..0.888 | 1.822 | 1.871 | +2.7% |
| levenshtein-rows | 512 1 | 59 | 0.685 | 0.719 | 0.376 | 0.667..0.747 | 0.687..0.815 | 1.822 | 1.912 | +4.9% |
| levenshtein-rows | 2048 1 | 4 | 10.729 | 10.967 | 5.871 | 10.605..10.963 | 10.749..11.293 | 1.827 | 1.868 | +2.2% |
| levenshtein-batch | one run | 33 | 1.406 | 1.385 | 0.740 | 1.377..1.468 | 1.371..1.445 | 1.900 | 1.872 | -1.5% |
| nbody | 200000 | 3 | 17.673 | 17.742 | 15.485 | 17.522..17.902 | 17.543..18.124 | 1.141 | 1.146 | +0.4% |
| nbody | 1000000 | 1 | 88.228 | 88.822 | 78.084 | 87.429..91.153 | 87.634..92.766 | 1.130 | 1.138 | +0.7% |
| bintree | 14 2 | 26 | 2.852 | 2.914 | 3.601 | 2.828..2.958 | 2.884..2.994 | 0.792 | 0.809 | +2.1% |
| bintree | 16 4 | 3 | 22.634 | 22.729 | 31.555 | 22.335..22.969 | 22.470..23.229 | 0.717 | 0.720 | +0.4% |
| collection | 20000 | 215 | 0.378 | 0.327 | 0.232 | 0.375..0.382 | 0.324..0.330 | 1.629 | 1.409 | -13.5% |
| collection | 50000 | 79 | 0.965 | 0.836 | 0.608 | 0.954..0.978 | 0.828..0.847 | 1.587 | 1.375 | -13.4% |
| collection | 100000 | 34 | 1.942 | 1.696 | 1.220 | 1.925..1.970 | 1.681..1.719 | 1.592 | 1.390 | -12.7% |
| collection | 200000 | 20 | 3.900 | 3.418 | 2.520 | 3.859..3.933 | 3.385..3.466 | 1.548 | 1.356 | -12.4% |
| collection | 1000000 | 3 | 20.929 | 18.368 | 13.345 | 20.557..21.605 | 18.127..18.926 | 1.568 | 1.376 | -12.2% |
| string-parts | one run | 212 | 0.072 | 0.073 | 0.027 | 0.072..0.075 | 0.072..0.076 | 2.667 | 2.704 | +1.4% |
| map-set | one run | 1 | 700.443 | 606.457 | 427.777 | 688.237..714.667 | 596.561..631.556 | 1.637 | 1.418 | -13.4% |

The win holds on the new main: `8 4000` -20.4%, `32 300` -22.3%, `128 20`
-10.1%, `512 1` -4.3%, `2048 1` -16.7%. The two passing rows, re-measured
with 100 rounds at load 0.69-0.92, read `bintree 14 2` 2.806 -> 2.844 ms (+1.4%,
IQR 2.770..2.882 vs 2.811..2.916) and `bintree 16 4` 22.510 -> 22.656 ms (+0.7%).
