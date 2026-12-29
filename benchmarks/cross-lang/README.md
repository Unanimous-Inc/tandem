# Cross-language benchmark: Tandem vs Bun, Node, Deno, Go and C

Same four workloads written in Tandem, JavaScript, Go and C, each run as the
binary its toolchain produces. The timing is **startup-to-exit wall clock**
(`fork`/`exec` through exit, output included), so `hello` measures process start
and the other three include their run time. Medians of 11 interleaved rounds,
load average recorded on every run, binary size beside every row.

## The recorded pass

- **Tandem**: `83787321` (main, 29 December 2026), compiler built by `make -j2`
  with `cc -O2`; default LLVM path and `--backend=own`. Runtime compiled by the
  compiler through its own cache (clang 23.1.7).
- **Box**: `beasted`, x86-64, Intel Core i7-7600U (2 cores / 4 threads), 15 GiB,
  Linux 6.x. Other lanes shared the box: 1-minute load average **3.58 to 4.72**
  across the pass. Median CPU share is printed with every row; all rows are
  0.91 to 0.98 except `hello` (0.71 to 0.92), so the ratios come from the
  programs, not from queueing.
- **Toolchains**: gcc 16.2.1 `-O2` (C), go 1.27.5 (Go), bun 1.4.5 (`bun run`
  and `bun build --compile`), node v26.15.0, deno 2.9.9, clang 23.1.7 (Tandem's
  runtime). Sizes for the interpreted runtimes are the runtime binary's own
  size; the script size is under 2 KiB in every case.
- **Sizes** (arguments to the workloads): hello none, nbody 1,000,000 steps,
  string-parts 2,500,000 pieces (10,000,000 chars), collection 1,000,000
  elements. Sizes are passed as `argv` identically to every language.
- **Result lines are compared**: every variant prints the same first line for a
  workload (the `elapsed:` line of the Tandem/C twins is ignored); a mismatch
  fails the harness.

## Results

Times in milliseconds, 11 rounds, median (min-max) and CPU share in parentheses.

### hello — process start + write

| implementation | median ms | min-max ms | CPU share | binary bytes | vs fastest |
| --- | ---: | ---: | ---: | ---: | ---: |
| C gcc -O2 | **0.84** | 0.74-3.34 | 0.71 | 15,968 | 1.00x |
| Go | 2.05 | 1.31-5.07 | 0.74 | 2,407,430 | 2.44x |
| Tandem own | 2.01 | 1.72-3.81 | 0.84 | 2,120,112 | 2.39x |
| Tandem LLVM | 2.31 | 1.71-5.54 | 0.83 | 2,230,936 | 2.75x |
| Bun compile | 6.34 | 4.40-15.81 | 0.91 | 109,209,776 | 7.55x |
| Bun run | 7.38 | 5.88-16.39 | 0.92 | 107,394,952 | 8.79x |
| Deno | 27.44 | 24.79-54.70 | 0.94 | 142,941,488 | 32.67x |
| Node | 48.00 | 40.77-81.93 | 0.97 | 58,757,440 | 57.14x |

### nbody — 1,000,000 five-body steps

| implementation | median ms | min-max ms | CPU share | binary bytes | vs fastest |
| --- | ---: | ---: | ---: | ---: | ---: |
| C gcc -O2 | **98.79** | 88.60-170.36 | 0.95 | 16,504 | 1.00x |
| Tandem LLVM | 115.60 | 100.67-155.93 | 0.97 | 2,228,640 | 1.17x |
| Go | 125.08 | 110.83-212.19 | 0.98 | 2,440,114 | 1.27x |
| Deno | 229.88 | 190.49-437.36 | 1.03 | 142,941,488 | 2.33x |
| Node | 230.88 | 198.04-397.65 | 1.00 | 58,757,440 | 2.34x |
| Bun run | 231.15 | 204.25-389.76 | 1.05 | 107,394,952 | 2.34x |
| Bun compile | 237.18 | 200.00-400.88 | 1.05 | 109,209,776 | 2.40x |
| Tandem own | **build failed** | — | — | — | — |

`tandem build --backend=own` on nbody fails at the own assembler:
`tandem: own assembler: line 2676: line 1: expected an integer after '$'`.

### string-parts — 2,500,000 `abcd` pieces, then a rolling hash over 10,000,000 chars

| implementation | median ms | min-max ms | CPU share | binary bytes | vs fastest |
| --- | ---: | ---: | ---: | ---: | ---: |
| C gcc -O2 | **21.03** | 17.62-49.65 | 0.94 | 16,336 | 1.00x |
| Go | 27.63 | 22.71-37.29 | 0.91 | 2,438,531 | 1.31x |
| Tandem LLVM | 94.93 | 87.68-159.37 | 0.96 | 2,234,688 | 4.51x |
| Bun run | 353.14 | 319.03-697.33 | 1.04 | 107,394,952 | 16.79x |
| Node | 388.56 | 344.20-538.49 | 1.05 | 58,757,440 | 18.48x |
| Deno | 398.14 | 333.05-535.66 | 1.05 | 142,941,488 | 18.93x |
| Bun compile | 445.51 | 370.83-669.34 | 1.14 | 109,209,776 | 21.18x |
| Tandem own | 1483.33 | 1211.43-2394.29 | 0.98 | 2,139,312 | 70.53x |

### collection — 1,000,000 elements, map / filter / map-to-string / join

| implementation | median ms | min-max ms | CPU share | binary bytes | vs fastest |
| --- | ---: | ---: | ---: | ---: | ---: |
| Go | **22.24** | 17.69-31.17 | 0.98 | 2,433,535 | 1.00x |
| C gcc -O2 | 37.42 | 23.15-42.68 | 0.94 | 16,472 | 1.68x |
| Tandem LLVM | 54.12 | 43.34-78.98 | 0.96 | 2,232,224 | 2.43x |
| Bun run | 167.08 | 147.66-223.91 | 1.26 | 107,394,952 | 7.51x |
| Bun compile | 170.54 | 149.12-290.58 | 1.24 | 109,209,776 | 7.67x |
| Deno | 200.39 | 183.72-329.41 | 1.07 | 142,941,488 | 9.01x |
| Node | 218.56 | 181.57-414.73 | 0.99 | 58,757,440 | 9.83x |
| Tandem own | 405.30 | 335.23-568.17 | 0.97 | 2,161,000 | 18.22x |

The C twin formats each integer with `snprintf` while Go uses
`strconv.FormatInt`, so this is the ordinary C and the ordinary Go; the gap
that exercises the allocation and the call path is the same on both.

## Named gap per row

Tandem is not first on any of the four rows. Each gap, its size, and where it
lives:

- **hello, 2.31 ms against C 0.84 ms (2.75x, +1.47 ms).** Process start, not
  code: Tandem's binary is 2.23 MB dynamically linked and initialises the
  runtime/GC before `main`; the C twin is 16 KB. Tandem own is 2.01 ms, so only
  0.30 ms of the 2.31 is the LLVM-emitted code itself. This is startup/runtime
  library cost.
- **nbody, 115.60 ms against C 98.79 ms (1.17x, +16.81 ms).** Floating point
  and value representation: the five-body inner loop pays NaN-tag masking on
  each class/array pointer and `cvttsd2si`/`cvtsi2sd` index conversions because
  class fields and indices are boxed values, where C holds raw doubles and an
  `int` induction variable. Own backend: the program does not assemble at all
  (`expected an integer after '$'`).
- **string-parts, 94.93 ms against C 21.03 ms (4.51x, +73.9 ms).** String
  representation and the per-character loop: the Tandem twin has to hash
  10,000,000 characters, and each `charCodeAt` read carries range and ASCII
  checks the C byte load does not (`docs/optimization-register.md` item 13,
  ~130 instructions per character). Go sits at 27.63 ms, so the gap is not the
  builder or the join. Own backend: 1483.33 ms, 15.63x its own LLVM path.
- **collection, 54.12 ms against Go 22.24 ms (2.43x, +31.9 ms) and C 37.42 ms
  (1.45x, +16.7 ms).** GC and runtime call path: three closure callbacks per
  element go through the array builtins' generic callback arm and each element
  allocates a heap `Str`, exactly the `collection` exception in
  `docs/benchmark-results.md` (199 instructions per element vs C; three calls
  are to first order the whole gap). Own backend: 405.30 ms, 7.49x LLVM.

## The top three gaps and the unit that closes each

1. **Own-backend codegen** (string-parts 15.63x LLVM, collection 7.49x LLVM,
   nbody does not assemble; tandem#832). This is the frame-slot x86-64 backend
   before its optimisation stage (S9); its binaries are otherwise 100-200 KiB
   smaller than the LLVM path. Unit: one fix for the `$` immediate the assembler
   refuses in the f64 path (nbody), then the S9 pass chain (local promotion,
   folding, leaf inline, DCE, bounds-check elision, counter narrowing) measured
   against the own/LLVM ratio on these four rows.
2. **String per-character loop** (string-parts 4.51x C, +73.9 ms; tandem#833).
   Unit: remove the checked `charCodeAt` read from the tight character loop
   (ASCII path with a single bounds test, hoist the ASCII flag and the
   code-point dispatch out of the loop), measured on this row and the 22-row
   string rows.
3. **Collection allocation and closure callbacks** (collection 2.43x Go,
   1.45x C, +31.9 ms; tandem#834). Unit: specialise the array builtins'
   callbacks (the B1-B5 proposal in `docs/tagged-values.md`) and cut the heap
   `Str` per element in the map-to-string join, measured on this row and the
   22-row `collection` and `map-set` rows.

The other two named gaps have their own rows above: nbody floating point
(+16.8 ms, S9/S3 typed-loop representation; tandem#835) and startup (hello,
+1.47 ms, runtime library init; tandem#836).

## Reproducing

```sh
# builds (Tandem compiler already built at bin/tandem)
flock -w 1800 /tmp/capy-heavy.lock ./benchmarks/cross-lang/build.sh
# the measured pass (11 interleaved rounds, writes benchmarks/cross-lang/results.json)
flock -w 1800 /tmp/capy-heavy.lock env BENCH_ROUNDS=11 \
    python3 benchmarks/cross-lang/bench.py
```

`build.sh` builds Tandem (LLVM and own), C (`gcc -O2`), Go and Bun-compile; the
JavaScript sources are run by Node, Deno and Bun without a build step. A build
the tree refuses (today the own-backend nbody) is printed and that variant is
skipped in `bench.py`, not given a number. The full per-run samples, load
averages and CPU times of the recorded pass are in
[`results-2026-12-29.json`](results-2026-12-29.json).
