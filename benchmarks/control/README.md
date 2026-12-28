# The C-control harness

Every row below is **the same workload written twice**, once in Tandem and once
in C, both built `-O2`, run interleaved five times, compared by median, and
published as a ratio. The purpose is narrower than `benchmarks/bench.sh`: that
table answers "how fast is Tandem compared to whatever C I happen to have
written"; this one answers **"is the runtime's implementation of this job faster
than the C a person would write for it?"**, one row at a time, and it is where
every optimization claim in this repository's register has to appear before it
is believed.

    make bench                       # the whole table, 5 rounds
    ./benchmarks/control/bench-control.sh sort-1m hashmap   # just those rows
    BENCH_REPS=7 ./benchmarks/control/bench-control.sh      # more rounds
    BENCH_ARGV_SIZE... see "Sizes" below

`BENCH_CC` chooses the C compiler (default `clang`), `BENCH_CSV` where the CSV
lands (default `benchmarks/control/results.csv`), `BENCH_BUILD_DIR` where the
binaries go (default `benchmarks/control/.build`).

## Current table

Measured on **Giorno** (Intel i5-3320M, Ivy Bridge: SSE4.2 and AVX, **no
AVX2**), 4 cores, **load 29 falling to 21** from other work, `clang 22.1.8`,
`tandem 4.12.0`, five rounds per row, medians. Both sides built `-O2` — the
level is passed, not inherited, because Tandem's own default is `-O3` and a row
where one side was optimised harder than the other is not a comparison. Ratio is
**tandem / C**, so under 1.00 means Tandem is faster. Reproduce with
`make bench`; the numbers move with the machine, the shape of the table does not.

| row | tandem | C | ratio | verdict | what the C is |
|---|---:|---:|---:|---|---|
| `str-search` | 410 ms | 671 ms | 0.61 | **1.64x faster** | `memmem` loop |
| `utf8-validate` | 768 ms | 78 ms | 9.85 | 9.85x slower | byte-wise validator |
| `json-parse` | 1111 ms | 284 ms | 3.91 | 3.91x slower | recursive descent + arena |
| `hashmap` | 1961 ms | 1039 ms | 1.89 | 1.89x slower | open addressing, FNV-1a |
| `sort-1m` | 1384 ms | 865 ms | 1.60 | 1.60x slower | `qsort` |
| `array-reduce` | 652 ms | 281 ms | 2.32 | 2.32x slower | triple-pass `double` loop |
| `field-access` | 386 ms | 134 ms | 2.88 | 2.88x slower | struct array |
| `string-concat` | 567 ms | 478 ms | 1.19 | 1.19x slower | `snprintf` + `malloc` |
| `alloc-1m` | 292 ms | 330 ms | 0.88 | **1.14x faster** | `malloc`/`free` per node |
| `regex-match` | 1410 ms | 135 ms | 10.44 | 10.44x slower | POSIX `regexec` |
| `matmul` | 2882 ms | 665 ms | 4.33 | 4.33x slower | plain `i-j-k` loop |

`str-sort` was added with the runtime's string-array sort path (28 December,
beasted, `clang 23.1.7`, three rounds, load 12 at start, both sides `-O2`):
before the change Tandem measured **461 ms** against C's 231 ms (**2.00x
slower**); after it **187 ms** against C's 248 ms (**0.75, 1.33x faster**). The
other rows run in the same session — `sort-1m` 554 -> 521 ms, `string-concat`
161 -> 179, `hashmap` 371 -> 399, `array-reduce` 150 -> 179 — moved with the
load on both sides rather than with the change, and none of them takes the
string-array path (`sort-1m` compares numbers through a comparator).

Two rows are Tandem wins, both for the same reason and both worth stating
plainly rather than hiding:

- **`alloc-1m`** — Tandem allocates a million two-field objects faster than
  `malloc`/`free` does, because the runtime's collector hands out from a bump
  region and `malloc` has to maintain the free lists. This is the arena claim
  measured where it is true. It read 2.04x faster at `-O3` on a quieter box and
  1.14x at `-O2` on this one, which is the honest range for the row rather than
  the better of the two numbers.
- **`str-search`** — 1.6x faster than `memmem`, **and this one needs the caveat
  in the same breath**: `memmem` is glibc's two-way algorithm, which is not the
  algorithm a needle-at-a-time search uses. A hand-written C loop over
  `memchr` + `memcmp` — the algorithm Tandem actually runs — measured 394 ms
  and 450 ms on the same box in the same session, against Tandem's 292-532 ms.
  So the win is over the library's generic path, not over C as such, and the
  honest reading of this row is **parity with a hand-written C scanner and
  1.6-3x over the library**.

The losses are honest too and they are the work: `regex-match` (8.55x) is a
backtracking matcher against glibc's DFA; `utf8-validate` (7.93x) is a per-code
point method call against a byte loop; `json-parse` (4.93x) is a general parser
against a fixed-shape one; `matmul` (4.42x) is an array index with a bounds check
and a tag test against a raw pointer; `field-access` (3.02x) is a property load
through the object model against a struct offset.

## What is measured, and what is deliberately not

- **the workload only.** Each program fills its input *outside* the timer and
  prints `elapsed: <ms>` from its own monotonic clock around the work. Process
  start-up is excluded from both sides, so the row is not measuring how long a
  dynamic runtime takes to boot.
- **the same input, byte for byte.** Every generator is the same Park-Miller LCG
  (`s = s * 16807 % 2147483647`, from `s = 12345`) in both languages, and each
  program prints a result line — `found=`, `hits=`, `valid=`, a checksum — which
  the harness compares across languages *and across rounds*. A row whose two
  sides disagree fails the run instead of producing a ratio, and a program that
  answers differently on round 3 than round 1 fails it too. A fast wrong answer
  is not a benchmark result.
- **interleaved, not blocked.** One round runs tandem then C back to back, and
  the round repeats. A suite that measures one language for a minute and then
  the other for a minute is comparing two different machines.
- **the median of five**, printed beside the minimum and each side's CPU share
  in the CSV. On a shared box the minimum is the round least disturbed by other
  work and the median is the robust centre; when they are far apart the row is a
  range and the CSV says so.
- **not tuned to lose, and not tuned to win.** The C is the ordinary C for the
  job — `memmem`, `qsort`, `malloc`, POSIX `regexec` — including where the
  ordinary C is the fast one. `matmul` is the plain triple loop at `-O2` with no
  blocking, because that is what the source says and what `-O2` does with it.
- **not a comparison of language features the C cannot have.** Nothing here
  measures start-up, compilation, or a JIT warm-up: Tandem compiles ahead of
  time, so the two binaries are the same kind of artifact.

## The rows

| row | shape | argv |
|---|---|---|
| `str-search` | find every non-overlapping occurrence of a 16-byte needle in a 4 MB haystack, 256 passes | `n reps` |
| `utf8-validate` | walk 2M code points of mixed-width UTF-8 and check each is a scalar | `n` |
| `json-parse` | parse a document of 120,000 three-field objects into a DOM, then checksum | `n` |
| `hashmap` | insert 800k string keys, then look up all of them | `n` |
| `sort-1m` | sort a million integers | `n` |
| `str-sort` | sort 300k words built from a 12-word vocabulary with the default compare | `n` |
| `array-reduce` | sum and max over 4M doubles, 16 passes | `n passes` |
| `field-access` | ten passes over 1M two-field objects, then a sum | `n` |
| `string-concat` | build 500k fresh strings, fold each length into a hash, drop it | `n` |
| `alloc-1m` | allocate a million linked nodes, walk them, free them | `n` |
| `regex-match` | test 200k lines against `^([ab]+)c[0-9]{3}$` | `n` |
| `matmul` | 384x384 double matrix multiply, `i-j-k` | `n` |

Sizes are each row's own `argv`, printed in the table, and chosen so the slower
side takes a few hundred milliseconds: long enough that a program's 1 ms clock
is not the measurement's precision. Override one without editing the script:

    BENCH_ARGV_SORT_1M=200000 ./benchmarks/control/bench-control.sh sort-1m

## Where the blocks come from

A row says how long a job takes; the block census says where its allocations are,
which is what a runtime change aimed at a row needs first. The census is compiled
out of every ordinary build — `-DTANDEM_BLOCK_CENSUS` on the runtime, then
`TANDEM_BLOCK_CENSUS=1` at run time — because a counter that perturbs what it
measures is worse than no counter: the same table behind a run-time flag cost
2.3% of this row with the census off.

    zig cc -O2 -DTANDEM_BLOCK_CENSUS -c runtime/*.c   # runtime objects, not the compiler
    TANDEM_BLOCK_CENSUS=1 ./json-parse 120000         # table to stderr at exit

The first run, on `json-parse 120000`, attributed 90.5% of the row's 2,520,234
blocks:

| site | blocks | payload bytes |
|---|---:|---:|
| `string_concat` | 1,080,009 | 29,716,656 |
| `str_new` | 480,001 | 1,568,895 |
| `objmap` key copies | 360,001 | 1,200,006 |
| `objmap` arrays | 240,002 | 15,360,128 |
| `objmap` | 120,001 | 6,720,056 |
| `array_grow` | 29 | 2,097,288 |
| `str_alloc` | 1 | 4,565,762 |
| `cell` / `array_new` / `inst` / `closure` | 11 | 240 |

**Read that table beside a build-only control.** A row builds its own input
outside the timer, and in this row the largest constructor — `string_concat`,
1,080,009 blocks — is entirely the benchmark's *own* builder. A table sorted by
mass without the control points the next change at the harness. With the control,
the parse itself is 1.2M blocks and the 360,001 copied keys are 30% of it, which
is the unit that came next: one interned copy of a key per process instead of one
per object, measured at 1,440,047 blocks for the same parse before it and
1,080,035 after.

## Notes on individual rows

- **`str-search`** — Tandem's `indexOf` runs `tandem_find_bytes`, a `memchr` +
  `memcmp` scan. C's `memmem` is a different algorithm (two-way with a shift
  table), which is why the row separates: see the caveat above. The two-sided
  comparison is what makes the row worth keeping.
- **`utf8-validate`** — the two sides are the same *property* and not the same
  instructions, and that is stated rather than glossed: Tandem strings are UTF-8
  bytes and `charCodeAt` hands back a decoded code point, so the Tandem pass
  checks scalar ranges while the C pass checks lead/continuation bytes, overlong
  forms, surrogates and the 0x10FFFF ceiling. Tandem's runtime has already
  validated when the string was built, so the C is doing strictly more work per
  byte than the Tandem loop is. Read this row as "the cost of a validation-shaped
  pass", not as "C validates 8x faster".
- **`json-parse`** — Tandem parses into real objects; the C parses into a
  fixed-shape DOM with a bump arena. Both are honest implementations of "parse
  this document and give me the data".
- **`hashmap`** — keys are built *outside* the timer on both sides, so the row
  measures the table and not key construction. What it does not equalise: the
  C stores pointers into one prebuilt key buffer and Tandem's `Map` retains a
  string per key, so part of the gap is key representation rather than probing.
- **`alloc-1m`** — the C deliberately uses `malloc` per node rather than an
  arena: an arena would beat Tandem here and would measure nothing.
- **`matmul`** — C at `-O2` does not block or reorder the `i-j-k` loop, so this
  is the loop the source says. A tuned BLAS would beat both.

## Care and feeding

- The harness refuses to run without a built `bin/tandem` and a C compiler, and
  it fails the whole run on a result-line mismatch rather than printing a ratio
  from a wrong answer.
- The C rows define `_GNU_SOURCE` for `memmem` and `clock_gettime`, and are
  compiled `-std=c11`; anything the row needs beyond C11 is named in the row's
  own comment.
- A row that is added must have both files, a `default_argv` entry, and a row in
  the table above. A row with no entry in `default_argv` runs with no arguments
  and prints `?` for its size.
