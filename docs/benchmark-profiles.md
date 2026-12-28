# Benchmark profiles: where each row's instructions go

Measured at `e0981f0` on **archlinux** (4 hardware threads), Tandem built with
`TANDEM_CC=.../clang-23` and the C twin built with the box's own `cc -O2`
(clang 22.1.8). Retired instructions come from `perf_event_open`
(`PERF_COUNT_HW_INSTRUCTIONS`, user-only), taken as the median of **ten
interleaved ABBA reps** with the stdout result line compared between the two
sides before any number is accepted. Every row carries the load average the
pass ran under.

**Wall clock is not quoted on this page.** The pass ran at load 27 to 53 and
this project's own rule is that a timing read above load 6 measures the queue,
not the code. Instructions retired did not move: the median equalled the
minimum to the digit on every row at two reps and at ten, and that is the only
metric the table reports.

Every row was taken with the box's own `cc` (clang 22.1.8) for the C twin; the
first pass left four rows on a different C compiler and those four were
re-measured in the same way. Read every ratio on a row as a ratio against the
same C source at `-O2` on the same box.

## The table

| row | tandem (M instr) | C -O2 (M instr) | ratio | recoverable (M) |
|---|---|---|---|---|
| string-parts | 46.19 | 3.31 | 13.95x | 42.9 |
| levenshtein-matrix 8x4000 | 27.02 | 5.49 | 4.93x | 21.5 |
| levenshtein-rows 8x4000 | 16.83 | 5.99 | 2.81x | 10.8 |
| collection 20k | 7.78 | 2.60 | 2.99x | 5.2 |
| collection 50k | 18.35 | 6.31 | 2.91x | 12.0 |
| collection 100k | 35.79 | 12.32 | 2.90x | 23.5 |
| levenshtein-matrix 32x300 | 14.74 | 5.20 | 2.83x | 9.5 |
| levenshtein-matrix 128x20 | 11.77 | 5.28 | 2.23x | 6.5 |
| levenshtein-matrix 512 | 8.89 | 4.27 | 2.08x | 4.6 |
| levenshtein-rows 32x300 | 11.31 | 5.48 | 2.06x | 5.8 |
| levenshtein-batch | 17.96 | 8.85 | 2.03x | 9.1 |
| levenshtein-rows 512 | 8.59 | 4.54 | 1.89x | 4.0 |
| levenshtein-matrix 2048 | 118.93 | 63.33 | 1.88x | 55.6 |
| levenshtein-rows 128x20 | 10.50 | 5.62 | 1.87x | 4.9 |
| levenshtein-rows 2048 | 116.71 | 67.53 | 1.73x | 49.2 |
| collection 200k | 70.91 | 24.57 | 2.89x | 46.3 |
| collection 1M | 350.63 | 121.40 | 2.89x | 229.2 |
| map-set | 1976.55 | 1437.86 | 1.38x | 538.7 |
| nbody 200k | 147.79 | 117.79 | 1.26x | 30.0 |
| nbody 1M | 735.79 | 588.19 | 1.25x | 147.6 |
| bintree 14x2 | 20.40 | 26.24 | 0.78x | — |
| bintree 16x4 | 157.56 | 209.19 | 0.75x | — |

Geomean over all **22 rows**: **2.195x tandem/C** (every row at the box's own `cc -O2`, ten reps, load 23.8-29.2 printed per row).

## Where the instructions go, per row

Taken with `perf record -e instructions:u`, symbol-sorted, top symbols by share
of the whole process (input generation included, so `t_fn_1` in `collection` is
the untimed generator).

| row | top three |
|---|---|
| levenshtein-rows 2048 | `t_fn_2` 98.3% — the emitted `distanceRows` |
| levenshtein-matrix 2048 | `t_fn_2` 97.6% — the emitted matrix loop |
| nbody 1M | `t_fn_4` 98.5% — one emitted numeric kernel |
| bintree 16x4 | `t_fn_3` 41.7%, `t_fn_4` 34.3%, `tandem_alloc` 23.5% |
| map-set | `gc_collect` 20.8%, `tandem_entry` 20.2%, `tmap_put` 15.4%, then `concat_text_number` 12.6%, `tmap_find` 12.5% |
| string-parts | `tandem_entry` 87.8% (the join), `array_join_with` 10.7% |
| collection 1M | `t_fn_1` 24.3% (makeInts), `tandem_arr_method` 20.4%, `t_fn_6` 18.1% (`String(x)` per element), `t_fn_2` 14.6%, `tandem_str_from_double` 4.4% |

## What each gap is, in the emitter's terms

- **Levenshtein (ten rows, ~169M).** The fast version of the inner loop
  (`forfast19` in `tandem ir`) already elides the per-access bounds tests the
  generic path emits. What is left per cell: the checked character read is two
  range tests plus the ASCII-flag test (8 instructions) because `i - 1` and
  `j - 1` are not proven in range; three `fptosi` conversions of a double
  induction variable into an array index; and the double-valued loop counters.
  Closing it needs value-range facts that carry `j >= 1`, `j <= n`,
  `n = b.length` and `prev.length = n + 1` into the subscript — the loop
  versioning analysis recorded in `docs/optimization-register.md`, not a new
  pass. The guard now also proves the invariant outer string subscript and
  both ASCII flags, and a whole counter carries an integer mirror for its
  subscripts (see the register's shipped entry at `80bc3e8`): `levenshtein-rows
  2048` reads 67.48M against the C twin's 67.53M. What remains is the double
  induction counter itself. The row fill that pushes into both rolling rows now
  reserves both arrays once and stores without a capacity test (register entry
  after 4.13.0): against its parent `69dc64a`, `levenshtein-rows 8 x4000`
  14.28M -> 12.13M (-15.1%, 2.40x -> 2.04x C), `rows 32 x300` -7.0% and
  `rows 128 x20` -1.6%; the large rows are unchanged because the fill is fixed
  per call (80.41M at that parent, 1.19x C). The small-row remaining cost is
  the two `number[]` allocations, the two `length` calls and the per-outer
  inner-loop guard. An empty `number[]` now starts at 16 slots (register entry
  after 4.13.0): `rows 8 x4000` 12.13M -> 11.05M (-8.9%, 2.04x -> 1.86x C),
  with the larger rows unchanged.
- **collection (flat 2.86x at every size).** Three callbacks per element
  through `tandem_arr_method`, each a boxed `i64 f(i64, i32, i64...)` call,
  plus `String(x)` allocating a `Str` per element. The fast `call3` direct arm
  is already taken; the cost is the boxed ABI of the callbacks and the
  per-element string. **Stage split at 200000 (28 December):** map 1.20 ms
  against C's 0.24, filter 2.90 against 0.56, string build plus join 2.80
  against 3.80 -- the string half is already faster than the C twin's
  `snprintf`, and the whole gap is the boxed callback ABI in the two numeric
  passes. The numbers and the two neutral experiments are in
  `docs/optimization-register.md`.
- **string-parts.** The join rebuilds the result; a string representation that
  does not rebuild on join is the only route to parity here. That route is now
  `Builder` (runtime/builder.c): the row's Tandem twin appends into one buffer
  and takes it, the shape `benchmarks/string-parts.c` has, and measures 0.83x
  (0.218 ms against 0.265 ms) at `84d4630` — the old array-push program's 2.74x
  at `701145f` is kept beside it in `docs/benchmark-results.md`.
- **map-set.** GC (21%), the hash table's put/find (28%), and key text
  building, whose digit writer already went from 447.6 to 337.3 instructions
  per key.
- **nbody.** The boxed ABI: a numeric kernel cannot inline.
- **bintree.** Already ahead of C at 0.75–0.78x.
