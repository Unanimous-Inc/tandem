# Optimization register: status

The register is a review, not a measurement. Each line below records what was
verified and what happened. "Done" means code + test + docs in this tree.

## Priority order

| # | Item | Status |
|---|------|--------|
| 1 | Cap and validate HTTP/2 + HPACK input (E2) | **Done.** HPACK table clamped to the advertised 4 KiB, header block/list and field-count caps, received frame size, stream count, stream body, HTTP/1 line/head/body caps. Tests 182-183. |
| 2 | Default timeouts and per-connection error isolation (E4, F) | **Done for the controllable part.** 30 s default per read/write on connections, resets/timeouts read as EOF, server TLS handshake failures drop the connection, malformed requests drop it, async handlers awaited, HEAD/204/304 bodiless. An in-flight libc call still cannot be cancelled. Tests 184-185. |
| 3 | MX/TXT/SRV on the worker pool (D6) | **Done.** `res_query` runs as a BLOCKING job; test 186. Answer parsing covered offline by 187-189. |
| 4 | Public-suffix check and RFC 6265 cookie defaults (E6) | **Done for the local rules.** Default-path, host-only matching, Secure only over TLS, oversized fields rejected, conservative public-suffix guard. Expired entries are still not pruned (the jar has no delete operation). Test 191. |
| 5 | Keep-alive / connection pool / TLS context reuse (E1) | **Partial.** Plain-HTTP requests now reuse a pooled keep-alive connection (one per origin, capped, liveness-peeked, one retry on a dead idle socket) and client `SSL_CTX`s are cached by option key. Still missing: TLS connection pooling/session resumption and a concurrent accept loop on the server. Test 193. |
| 6 | WebSocket UTF-8 and close-handshake validation (E3) | **Done.** Strict UTF-8 for reassembled text, close-code validation and echo, 1007/1002 responses. Test 192. |
| 7 | Callback specialization, unboxed ABI, HOF fusion (B1-B5) | **Not implemented.** See `docs/tagged-values.md` and `docs/dynamic-dispatch.md` for the staged proposal. This is backend work across the ABI and cannot be a small diff. |
| 8 | epoll scheduler and O(1) waiter removal (D1) | **Partial.** Waiter removal is now O(1) with an intrusive doubly-linked list. `poll` itself is still O(n) per turn; an epoll/kqueue backend is a separate scheduler change. |
| 9 | Adversarial corpus and fair benchmarks (H) | **Partial.** The suite now has limit, malformed-input, isolation and timeout cases; `generator.c` and `array-pipeline.c` are semantic translations instead of a plain loop and a fused loop. A fuzz corpus and a performance gate are still missing. |
| 10 | A string's length, loaded once per loop (B.7) | **Done.** `tandem_str_cp_length` was called on every pass of `for (let i = 0; i < s.length; i++)`. A string cannot be changed in place, so the count only moves if the *name* is rebound, and the hoist is refused exactly then: an assignment or increment of the name, or any closure in the function. A method call on the string does not refuse it. **Measured** with `icount` on a one-million-character probe: an empty loop 34.4M -> 29.4M instructions (**34 -> 29.4 per iteration**, -5.0) and the rolling-hash loop 138.4M -> 130.4M (**138 -> 130**, -8.0, -5.8%). The remaining 29 per iteration is the loop's own machinery -- an alloca-backed counter and a tagged-boolean `select`/`icmp` per test -- which is unboxing work, not this. Case 1170. **The literal case (18 December).** The hoist keys on a name, and constant propagation replaces a reference to a module-scope `const` string with the literal itself, so `for (let i = 0; i < s.length; i++)` over such a binding reached irgen with an `N_STR` object, missed the hoist at its first test, and called `tandem_str_cp_length_at` on every pass. A literal's code-point count is now folded at compile time; a name keeps the hoist, and a global that a call could rebind keeps the refusal -- which is why this is a fold and not a wider hoist. **Measured** with `icount` on an 800,000-character literal, three reps, load 2.7: 70,280,671 -> 34,280,983 instructions (**87.9 -> 42.9 per character**, -45.0). No row in the suite has the shape -- its own loops hoist correctly, `string-parts` 47,087,301 vs 47,087,762 and `levenshtein-batch 512 512` 5,293,528,821 vs 5,293,529,801, both unchanged -- so the win is for user programs that hash a module-scope string constant. Case 1291. |
| 11 | Where `map-set`'s gap goes: collector, allocation, or the table (B.9) | **Measured, open.** At N=1,000,000 `map-set` is now **1,973.8M instructions against C's 1,385.1M: 1.43x, a 588.7M gap** (the twenty-two-row pass at `27cbd4c` in `docs/benchmark-results.md`; the key build's digit writer, its text half and the emitter's named case took 224.7M of it). When this item was opened it was 2,318.8M against C's 1,385.1M (`cc -O2 benchmarks/map-set.c`): **1.67x, a 934M gap**, and the 2.05x / 2,585.7M figure recorded below is 262M stale. Of the 2,318.8M, key-string building is 1,095.2M (47.2%), the Map's own `set` 352.9M and `has` 131.7M (20.9% together), the Set's `add` 216.3M and `has` 198.9M (17.9%), the LCG loops 232.7M (10.0%), and 91.1M of residual marking on a retained million-entry Map. The collector is **495.6M, 21.4%**, measured with `TANDEM_GC_OFF=1` (2,318.8M -> 1,823.2M) rather than inferred from a residual. Per operation: **353 an insert, 132 a lookup**, 216 a Set `add`, 199 a Set `has`, and **~426 to build the key that a lookup or an insert needs** -- so the largest single item in the program is our key construction, not their table. A key's cost is not the same work in the two programs: C formats into a reused stack buffer and copies the bytes into a bump arena, so it never allocates a key, while Tandem must allocate a `Str` per key because the Map retains it. The row's ratio therefore cannot reach 1.0 on our side of that difference, and none of these numbers is a promise about the row. Probes: `q0`, `q_str`, `q_conv`, `q_1digit`, `q_drop`, `q1`-`q4` in `~/.capy/work/ms`, each with the collector on and off. |
| 12 | Every call of a user function is a generic dispatch (B.10) | **Measured, priced, not started.** `const g = (x) => x; g(i)` emits `tandem_call(fn, argc, argv)` into `tandem_invoke`, because the language has no function declarations -- `function f` and `export function f` both fail to parse -- so a callee is always a value, and the analyzer sets a direct call target only for `SYM_FN` (module imports) and for methods. The value is **not** heap-boxed: the IR carries the double bitcast into an i64 from the caller through the callee and back, so the tax is the dispatch and the argv scratch, not a box. **Measured** with `icount`, one million elements, three reps at load 5.41, reps agreeing to 1,000 instructions: a loop that pushes `i % 97` costs **70.0 an element**, the same loop pushing `g(i % 97)` costs **160.0** (**+90** a call, of which 3 is moving the modulo inside the callee), and a `.map(g)` pipeline costs **+36 an element** against the same loop written inline. `collection` makes **three closure calls per element** -- `map`, `filter`, `map` -- and its entire gap to C is **198 an element**, 197.8M in total: to first order **the row's gap to C is the cost of three generic calls per element**. A direct call, using the `emit_direct_call` the emitter already has, would cost perhaps 15 rather than 70; the ceiling is the whole gap, `collection` 2.51x -> **about 1.25x**. The change is to resolve a `const`-bound arrow that is never reassigned to its `FnNode` at the call site, and it must refuse every shape the direct path cannot honour: default or rest parameters, a spread call, optional chaining, generics, `async`, generators, and any symbol whose value escapes. **What the suite would not catch:** it has no case for default parameters or rest arguments on an arrow call, none that calls a closure with fewer arguments than it declares, and none that pins `f === g` for two closures bound to the same function -- so a direct path that skipped argv normalization would pass every case and break the first user who writes `const f = (x, y = 2) => x + y` and calls `f(1)`. **Shipped, and what it did:** a `const` bound to an arrow now resolves to its `FnNode`, so `g(i)` takes the emitter's existing direct-call path. Measured, one million elements, three reps at load 2.36: a by-name closure call 160.68M -> **83.68M (-77 a call)**, a closure doing its own work 163.68M -> **82.68M (-81)**. **It moves no row of the twenty-two**, because `xs.map(g)` hands the closure to a builtin and the call inside `map` is the runtime's callback arm, not a call site the emitter can see -- `collection` is unchanged at 328.81M and the other four rows measured are identical to the digit. The half that row needs is callback specialisation inside the array builtins (B1-B5), which is a different change in a different place. Cases 1295 (defaults, an explicit undefined, a spread call, a per-call default), 1296 (identity, a `let` rebound, a closure through an array and an object field) and negative 956 (fewer arguments than declared, with its positive twin). **The report had to move with it:** taking the direct path moved the argument type check from the value-call arm, which names the identifier the caller wrote, to `check_call_args`, which named the parameter and the function -- so `g("x")` on `const g = (a: number) => a` said `parameter 'a' of anonymous function expects number but got string` where negative 940 pins `argument 1 of 'g' expects number but got string`. The check now uses the caller's name for a value call and keeps `parameter 'a' of 'f'` for a declared function, which 902 pins; both cases pass. |
| 13 | The `charCodeAt` guard the wide read added to the ASCII arm | **Done.** `string-parts` was the only row of the twenty-two that went backwards between `974e725` and `27cbd4c`: **50,946,497 against 47,087,301, +8.2%**, bisected to `2b670cc`, the string lane's wide character read — its parent `d7bc6bb` measures 47,144,814 and it measures 50,344,086, **+3.20M (+6.8%) in one step**. That commit was measuring the non-ASCII arm and was right about it; what went wrong is that the ASCII arm's guard was an `and` chain, and with a third arm hanging off the same value clang computed the chain as packed selects — `cmpltsd`, `andpd`, `movd`, `testb` and a `movsd` reload of the constant in place of two `ucomisd`/`jbe` pairs — so the byte load stopped being the fall-through. **The two range tests are branches in the emitted IR now, the wide arm hanging off the point where the index is already in range, and nothing is reverted.** Measured on beasted, `icount`, three reps of each arm interleaved in one pass, load 6.49-6.71, identical answers on all four probes: `ascii-read` 46,738,465 -> **43,538,568** (against 43,537,375 before the wide read, +0.003%), `string-parts` 50,946,063 -> **47,746,274** (3.20M of the 3.80M recovered; the 0.60M left is layout in the join half of the program, which the emitter does not touch -- that half is split by phase and priced under "The join half of `string-parts`, priced by phase" below), `utf8-validate` 1,463,294,683 -> **1,453,295,374** and `acc-read` 527,180,729 -> **519,180,983** — both wide probes 0.7% and 1.5% better than the arm that caused the regression, because the wide arm no longer re-tests the range it was handed. Case 1803. |

## Remaining register items

- **B.6-B.8** (escape analysis, wider unboxing, unboxed aggregates): see
  `docs/tagged-values.md`, options A and C.
- **C.1-C.6** (HOF loops, dispatch, string costs, context switches, GC,
  ObjMap): the GC and string items have notes (`docs/gc-evolution.md`,
  `docs/string-semantics.md`); ObjMap hashing and HOF fusion are unimplemented.
- **B.7 is closed** -- the string-length hoist, item 10 above. Names hoist, a module-scope
  name that a call could rebind is refused, and a module-scope `const` string is folded at
  compile time instead (constant propagation turns it into a literal, so the member's object
  reaches irgen as `N_STR`; case 1291). The width was derived three times, so it is recorded
  once here: **no row of the twenty-two pays a length-read tax now.** `string-parts:18`
  hoists because `joined` is function-local -- `needsGlobal` is 0 for a script's top-level
  binding, which is why a module-scope `const` in the *main* module is not a global at all;
  `collection:51` reads the length of a module-scope **array**, where `hoist_array_headers`
  refuses a mutable aggregate and is right to; every other row reads a length on a parameter
  or a local, or does not read one in a loop. The only shape that paid was the
  constant-propagated literal, and it is folded. Do not reopen this seam without a row that
  measures it.

  | shape | row | pays? |
  | --- | --- | --- |
  | `x.length` on a parameter or local `const` | most rows, `string-parts:23` | no, the hoist fires |
  | `x.length` on a module-scope `const` string | none in the suite | folded at compile time now (was 41 a character) |
  | `x.length` on a module-scope array | `collection:51` | no, and the refusal is correct: the array can grow |
  | no length in the loop bound | the rest | not applicable |

- **D.2** timeout table: **Done** (fd-indexed, O(1)).
- **D.3** stack sizes: see `docs/coroutine-stacks.md`.
- **D.4** cooperative-only: a design property, not a defect.
- **D.5** CPU class unused: unchanged.
- **D.8** shutdown drains instead of dropping: unchanged.
- **D.9-D.10** pool hand-off and spin-then-park: unchanged.
- **E1/E5/E7/E8/E9**: E1 is item 5 above; E5 linear scans remain; gzip and TLS
  have their documented gaps.
- **F** remaining: panics on protocol-internal errors, fixed parsing buffers,
  global mutable state.
- **G** portability: unchanged (Linux + x86-64).
- **H**: doc drift fixed for counts, runtime source list, line counts and the
  case ranges; benchmark fairness partly fixed; fuzzing and a perf gate remain.

## Shipped and measured

- **Leaf-function inlining at the own-IR level** — 30 December 2026.
  `compiler/opt_inline.c` clones a small leaf function (no `IR_CALL` or
  `IR_CALLI` in its body, non-variadic, body at most `OPT_INLINE_MAX_COST`
  instruction slots, default 24) into every direct call site. Each clone maps
  its parameters to the call's arguments, hoists its allocas to the caller's
  entry block, remaps branch targets and joins multiple returns through a phi
  in a continuation block; the verifier runs again after the rewrite. The knob
  is `TANDEM_OPT_INLINE`: unset keeps the default threshold, `0` turns the pass
  off (the `-O0` column), and `N > 0` sets that threshold. Unit tests are in
  `tests/opt_inline_test.c` (24 checks), the IR-level fixture is
  `tests/cases/2762-leaf-inline-calls.tdm`, and `tests/tooling.sh own-ir`
  checks the `tandem ir` text with the pass on and off.

  **Measured on beasted** (i7-7600U, load 1.36-4.79, own backend, clang-23):
  a runtime-call-heavy probe that calls a 9-instruction leaf `id(acc)` plus the
  runtime `+` three million times measures **1,213,183,549 -> 1,192,184,852
  instructions (-20,998,697; 7.0 per iteration, -1.73%)** across five
  interleaved reps (`perf stat -e instructions:u`), with identical output.
  Ten interleaved wall reps on `taskset -c 0` gave a median **329.5 -> 284.5
  ms** under load 2.10, noisy. The five call-heavy benchmark rows built on this
  tree (`collection`, `string-parts`, `levenshtein-rows`, `map-set`; `nbody`
  fails to build on the own backend at this main for an unrelated assembler
  `$` issue) are **byte-identical with the pass on and off**, because their
  hot functions contain runtime calls and are not leaf: no row changes and no
  row regresses.

- **A fused text-and-number key path for Map and Set** — 28 December 2026.
  `irgen.c` now emits a direct call for `m.has("k" + n)`, `m.set("k" + n, v)`
  and numeric `has`/`add` when the static shape is known. The runtime helper
  builds the key bytes into a stack buffer and hashes them as they are written:
  a lookup allocates no `Str` it will throw away, an insert hashes the digits
  once, and a numeric `Set.add` or `Map.has` skips the tag tests in
  `tmap_hash`. The exact native class is checked inside the helper; every
  other receiver keeps the ordinary method call, and the fallback still covers
  a statically string expression that is `undefined` at run time.

  Measured on beasted at N=1,000,000 (`perf stat -e instructions:u`, same
  clang-23 build for both sides and C at `clang-23 -O2 -lm`): map-set
  **1,989.00M -> 1,697.95M instructions (-291.1M, -14.6%)**, against C's
  1,398.02M, **1.42x -> 1.21x**. The wall pass is 15 interleaved rounds on one
  core (`taskset -c 0`, load 6.54-10.11): **806.908 ms -> 772.648 ms, paired
  median -10.08%**, C 503.793 ms, **1.60x -> 1.53x**. The full 22-row table
  against clean main `86e557d` is in the PR body; only the `map-set` binary
  differs from the base compiler, and the two passing `bintree` rows are
  byte-identical and carry no codegen change. Cases 2500-2504 cover the fused
  path, the user-method and Set cases, the runtime fallback, retained keys
  after repeated lookups, and numeric SameValueZero.

- **Keep the arena-budget limit out of the `tandem_alloc` fast path** — 28
  December 2026. #706 added the arena budget and, with it, inlined the env
  parse and the collection-and-retry path into `tandem_alloc`; every allocation
  then paid a wider prologue and a stack canary. That was the +10.0% on the
  passing `bintree` 16 x4 row (paired 31-round delta against `b5281b97`).
  Bisecting with `icount` put the regression at #706, not #704 or #705: both of
  those retire 167,161,418 instructions on `benchmarks/bintree.tdm` (depth 16,
  4 rounds), #706 retires 179,741,095, and current main `d2f9356` 179,748,656.
  Moving `arena_limit_bytes`, `arena_new_chunk`, `arena_limit_oom` and the whole
  slow allocation path out of line, with `free_take` always inlined, restores
  the fast path to 166,105,507 instructions (-0.63% against `b5281b97`, -7.59%
  against `d2f9356`). Paired wall check against `d2f9356`, 501 alternating
  rounds on `taskset -c 0`, load 12.17-12.91: **40.847 ms -> 39.202 ms, median
  -4.11% (IQR -8.04% to -0.13%)**; the arena limit still collects and retries
  the free list before the OOM message. Cases 2350 and 2351.

- **nbody passes C only with the opt-in host target; the loop mirrors are the
  default-side gain** — 29 December 2026. The default build is generic and
  keeps the whole-counter mirror (one subscript, and in the loop condition with
  exact `ceil`/`floor` bounds), but skips it when the guard already carries the
  counter as i64. In the 25-round default gate at `be8af375` (clean main
  `e9156a6b`, load 3.19-11.59), `nbody 200000` is 1.113x C (base 1.284x;
  24.113 vs 21.658 ms, IQR 22.601-30.497 ms) and `nbody 1000000` is 1.198x C
  (base 1.300x; 132.392 vs 110.545 ms, IQR 113.680-170.718 ms). With
  `TANDEM_NATIVE=1`, the earlier 25-round gate at `91c3bce2` put the pair at
  0.960x and 0.964x (base 1.270x / 1.358x). The host target stays strictly
  opt-in so the harness compares like with like; the loop changes are the
  default. `bintree 14 2` reached +5.4% in the noisy 25-round gate, but its
  generated IR is identical to main except for the path constant and a focused
  101-round paired run gave +0.3% (6.079 -> 6.097 ms, IQR 5.626-6.938 to
  5.740-7.082). Case 2560 pins the single-subscript counter.
- **A single-subscript whole loop counter keeps its integer mirror** — 27
  December 2026. The whole-counter mirror was kept only when the counter
  appeared in at least two subscripts; nbody's outer loop uses it in one, so
  the threshold is now one. The mirror steps beside the double counter and the
  subscript reads the i64, removing a conversion per address; it is skipped
  when the loop already runs the counter as i64 from a guarded range. Case 2560 pins
  the sum, an in-place update, nested loops, a fractional limit and the final
  value. **Measured** with the host target in place: instructions 98.95M ->
  99.95M, cycles ~82.5M -> ~81.8M against C's ~81.0M; a 21-round direct
  comparison at `200000` put the branch at 157.6 ms against C's 148.3 ms and
  at `1000000` at 229.3 ms against C's 245.5 ms. The mirror's trade is one
  extra induction step per outer iteration for fewer conversions in the
  address.
- **Generated programs can opt into the host CPU** — 27 December 2026.
  `TANDEM_NATIVE=1` passes `-march=native`, `-ffp-contract=off` and the loop
  unroll flags, so clang can use the host's AVX/SSE4 forms for the kernel and
  runtime. It stays off by default: the C twin is plain `clang -O2`, so a
  native default would tilt the 22-row harness and ship host-specific binaries. **Measured** on beasted at `200000` steps: instructions 129.95M ->
  98.95M (-23.9%), cycles ~101M -> ~82.5M (-18.3%), against C's 118.79M and
  ~81.0M. A direct paired wall check gave 118.4 ms against C's 110.1 ms
  (1.075x) at `200000` and 180.2 ms against 173.5 ms (1.039x) at `1000000`, so
  the flag closed most of the instruction gap but the 200k row was still not
  under C by itself.
- **`nbody` was the last pair above C: its profile before this unit** (27
  December 2026). On clean main `aa2117b7` the `nbody 200000` row ran 129.95M
  instructions and ~101M cycles against C's 118.79M and ~81.0M, and the 1M row
  ran in the same ratio: the pair's loop is dominated by the interaction
  arithmetic and the array header reads in the kernel, while the C twin takes
  plain pointers and `-O2` scalar operations. Two seams were left: the
  generated code never asked for the host CPU target, and a whole loop counter
  needed two subscripts before an integer mirror was kept, so nbody's outer
  `for (let i = 0; i < n; i++)` still converted the counter for each address.
- **Packed small arrays: the header and its payload live in one block** — after
  4.13.0. An array with capacity at most 16 now allocates `sizeof(Arr) + cap *
  sizeof(Value)` bytes in one block; `Arr.flags` marks the payload as following
  the header. It is one allocation and one collector block instead of two. GC
  stays correct: a numeric packed block is `BLOCK_KIND_NUMBERS` and is skipped; a
  non-numeric packed block is zeroed once and scanned; when a packed array grows
  past its capacity, the payload moves to its own block, the header's block is
  marked `BLOCK_KIND_BYTES` so its `data` pointer is traced, and the old payload
  words are cleared for string/mixed arrays so the collector does not retain
  them. `array_block()` is the one place that chooses header block vs payload
  block for the kind reads and writes. Case 2333.
  **Measured** on `levenshtein-matrix 8 x40000` against clean main at
  `63ebe8c2`: instructions 208.673M -> 181.078M (**-13.2%**), branch misses
  295,051 -> 96,588 (**-67.3%**), cycles 157.0M -> 140.8M (**-10.3%**). A
  direct 15-round paired check of `collection 1000000` gave base mean 170.1 ms
  vs branch mean 150.6 ms (-11.5%). The 25-round 22-row gate against clean main
  at `63ebe8c2` (load 9.5-12.4) gave **-19.3%** on `levenshtein-matrix 8 x4000`
  and **-15.7% / -12.4%** on the two passing rows (`bintree 14 2` /
  `bintree 16 4`). Rows that do not build small arrays still scatter with load;
  the two `levenshtein-rows` rows that the Captain named were checked directly
  in 15 paired rounds: 128 x20 base mean 157.9 ms vs branch 141.2 ms (faster),
  2048 base mean 155.1 ms vs branch 158.8 ms (+2.4%, instructions identical
  263.165M vs 263.164M, branch misses 2.70M vs 2.54M). The full 22-row table is
  in the PR body.
- **Pricing the two representation fixes for the same row: a flattened matrix
  and cheap small-array allocation** (27 December 2026). Both were priced from
  the 8 x40000 profile, which records 208.7M Tandem instructions against C's
  51.8M; the DP function itself is 90.7M (43.5%) and the other 118.0M (57%) is
  array construction, allocation and collection. The wall bound below assumes
  removed instructions scale proportionally into time, which the row's 6.36x
  time ratio makes a ceiling, not a promise.
  - **Flattened 2-D numeric matrix.** One allocation and one contiguous buffer
    per matrix instead of ten array objects and ten payloads per round. It can
    remove the 31.6% of instructions in `tandem_alloc` + `gc_collect` and the
    2.4% in `tandem_array_push`, but still has to zero the flat buffer (the
    12.0% `tandem_array_fill_loop` stays unless the representation also stops
    initialising interior cells). The ceiling is therefore about 34% of
    instructions (about 71M), leaving ~138M against C's 51.8M (2.66x) and a
    timed ratio near 4.2x from 6.36x. Even removing the fill too leaves the
    90.7M DP floor (1.77x instructions, roughly 2.7x time). It reaches only the
    matrix rows -- five of the twenty-two -- and changes the type's layout and
    every index path; not worth opening alone for a row that still cannot pass.
  - **Cheap small-array allocation (packed header and payload).** An `Arr` and
    its small payload share one block, so a small array is one allocation and
    one GC block instead of two; the representation is otherwise the same. It
    reaches every row that builds small arrays (matrix, rows, collection), not
    just the matrix rows. The ceiling is the allocation and collection share,
    31.6% of the row (65.9M): halving the block count saves about half of that,
    ~33M instructions (15.8%), taking 208.7M -> ~176M (3.4x C) and the time
    ratio from 6.36x toward ~5.4x. Cost on a passing row: the bintree rows do
    not build arrays in their timed loop and retire the same instructions; the
    array rows need an embedded-buffer flag in the header, and rows that grow
    past the packed capacity still fall back to a separate buffer. **This
    is the larger reach per unit of risk and the next representation unit if
    the row is re-opened.**
- **An empty `number[]` starts with room for sixteen elements** — after
  4.13.0. `let prev: number[] = []` asked `tandem_array_new_numbers` for four
  slots, and the Levenshtein row fill immediately needed `n + 1`: for n = 8
  that meant growing one rolling row from 4 to 16, and because the second
  array's blocks sat between the first one's payload and the arena tail, the
  growth moved and copied the payload instead of extending it in place. An
  empty literal the checker proved holds numbers now asks for 16 slots, which
  covers that fill with no growth; larger sizes grow as before.
  **Measured** on beasted at `1b9831a` vs this change (clang 23.1.7, both sides
  `-O2`, three interleaved reps): `levenshtein-rows 8 x4000` 12,127,321 ->
  11,045,609 (**-8.9%**, 2.04x -> 1.86x C); the larger rows are unchanged
  (the fill is fixed per call and both sides grow anyway). The memory cost is
  96 bytes per live empty numeric array; the collector's number flag still
  skips its payload.
- **Forced inlining is limited to single-call-site leaf functions** — after
  4.13.0. #624 gave every leaf user function under 800 IR lines
  `alwaysinline`. The Levenshtein DP function has seven call sites (the assert
  probes and the timed loop), so it was copied into the entry function and
  clang spilled two loop invariants to the stack -- `movsd 0x20(%rsp)` and
  `mov 0x38(%rsp)` inside the inner loop, two extra loads per cell. That raised
  `levenshtein-rows 2048` from 67,413,998 to 80,407,669 instructions (+19.3%,
  1.00x -> 1.19x C). The rule now forces the inline only when the function has
  a single call site; `nbody`'s `advance` (one call site) still inlines and
  keeps its 15,980,181 -> 14,065,357 (-12.0%) at 20,000 steps. **Measured** on
  beasted (clang 23.1.7, both sides `-O2`, three interleaved reps) against
  `025476d`, the last main before #626: `levenshtein-rows 2048` 67.35M (1.00x
  C's 67.53M). The TBAA half of #624 is neutral on this row at 67,414,354.

- **A counted loop that fills two arrays reserves both before it starts** —
  after 4.13.0. `for (let j = 0; j <= n; j++) { prev.push(j); cur.push(0); }`
  is the Levenshtein row fill, and the reservation that already covered a
  single-receiver loop only recognized a body of one `push`. A body of up to
  eight side-effect-free pushes now reserves every receiver once, checks
  `tandem_array_reserve_loop` for all of them in one test, and the fast arm
  emits every store with no capacity test; a slow arm keeps the original push
  loop for the one case a count above 16M refuses. Numeric receivers also skip
  the all-strings clear on the generic push path, since their payload was
  flagged numbers at creation and the clear is a no-op. **Measured** on beasted
  against the branch's parent `69dc64a` (clang 23.1.7, both sides `-O2`, three
  interleaved reps): `levenshtein-rows 8 x4000` 14,281,315 -> 12,126,234
  (**-15.1%**, 2.40x -> 2.04x C), `rows 32 x300` 8,512,616 -> 7,914,374
  (-7.0%), `rows 128 x20` 7,672,337 -> 7,547,229 (-1.6%), `rows 512`
  6,448,830 -> 6,419,087 (-0.5%), `rows 2048` 80,411,290 -> 80,333,919
  (-0.1%); `batch` 11,803,790 -> 11,626,367 (-1.5%). The matrix rows use a
  single `push` and change by under 0.2% (the numeric clear skip). The large
  rows read 80.41M at the parent (they were 67.47M at `85fdd57`, before the
  main merges in between); this change leaves them alone. The remaining
  small-row overhead is the two array allocations, the per-outer-iteration
  inner guard, and the two `length` calls, each measured and left for its own
  change. Case 2311 pins an existing buffer, `<=`, a fractional bound, no
  iterations, three receivers, the same receiver twice, and the all-strings
  join.

- **The Levenshtein cell stops paying a guard test and two conversions per
  character** — after 4.13.0. The emitted cell reads `a[i - 1] === b[j - 1]`.
  The loop guard that proved array subscripts never saw either string, because
  the scan that collects them stopped at a nested loop; it now walks into them.
  The outer index (`a[i - 1]`) does not depend on the inner counter, so it is
  tested once when the inner loop starts and its byte is loaded there; the
  inner index (`b[j - 1]`) is proved by the inner loop's range, and both ASCII
  flags are proved with it. The cell therefore pays one compare and one byte
  load, not a domain test and an ASCII-flag test on every character. A whole
  loop counter used in at least two array subscripts also carries an i64 mirror,
  stepped with the double counter, so subscripts use it and both `fptosi`
  conversions per cell disappear. **Measured** at `80bc3e8` on beasted
  (clang 23.1.7, both sides `-O2`, three interleaved reps, load 1.31-1.37):
  `levenshtein-matrix 2048` 118,027,000 -> 68,614,000 (**-41.9%**, 1.86x ->
  1.08x C), `levenshtein-rows 2048` 116,870,000 -> 67,475,000 (**-42.3%**,
  1.73x -> 1.00x C), `levenshtein-batch` 18,130,000 -> 11,892,000
  (**-34.4%**, 2.05x -> 1.34x C); the smaller Levenshtein sizes move -13% to
  -37% in instructions. Controls are unchanged (`nbody` 147.72M -> 147.72M;
  `string-parts`, `bintree`, `collection`, `map-set` within 0.05%). Case 2310
  pins non-ASCII code-point comparison, unequal lengths, a fractional counter
  and a counter the body assigns. The remaining cell cost is the double
  induction counter itself: the loop adds and compares a double beside the
  integer mirror where C increments one int. An integer loop counter is a
  language-representation decision and is proposed separately.

Changes that landed with a number behind them, so the register says what each one
was worth rather than only that it happened. Each entry names the version it
first appears in; the release note follows the tag.
- **A number's digits are written one pair at a time, into the string they belong
  to** — after 4.12.0. `map-set` builds two million keys as `"k" + n`, and after
  #360's number-into-string path each key still paid for its digits twice: they
  were written backwards into a scratch buffer and copied out in reverse, and the
  one-byte text half went through a call to `memcpy` around them. **Where the
  232.3 a key that were left after #360 actually went**, by `callgrind` per
  function and per line
  (`p_key` in `~/.capy/work/mapset`, 1M keys, agreeing with `icount` to 0.006%):
  extracting a digit one at a time 76.6, copying the digits back in reverse 26.5,
  `tandem_alloc` 63.0, the collector 26.9, the concatenation's own dispatch and
  tag tests 34.0, `memcpy` 16.0, and a preamble of range and integrality tests
  26.0. **Three changes, each measured on its own against the previous commit**,
  `icount`, three reps, before and after interleaved, load 9.5-11.4:
  the count is now asked for before the block exists (`__builtin_clzll` corrected
  both ways against the powers of ten) and the digits go straight into the
  allocated string two at a time from a 200-byte pair table (**447.6 -> 373.3 a
  key**); the text half is one load and one store rather than a `memcpy` call
  (**-15.0**); and the emitter names the string-and-number case instead of
  leaving the general concatenation to discover it (**-21.0** text first,
  **-26.0** number first). **`map-set` 2,198.6M -> 1,973.8M, -224.7M, -10.2%,
  1.587x C -> 1.425x**, against C at 1,385.1M. What is left of the build is the
  allocation (63 + 27 of collector), which the register has already priced twice
  and declined, and the loop around it. Cases 1800 (every power of ten on both
  sides, both operand orders), 1801 (three families of built key round-tripping
  through a map, which is what a stray byte behind a terminator would fail) and
  1802 (`String`, a template and an empty text half through the same writer).
- **A truthiness test on an untyped value is decided inline** — 4.12.0.
  `to_cond` sent every condition whose type it did not know — `if
  (map.has(k))`, a flag handed back by a closure — through `tandem_truthy`.
  The immediate kinds are decided by the value's own bits (true is code 1, every
  host object is 16 and up, false, null and undefined are 0, 2 and 3), so those
  branch inline now and only numbers and pointers still reach the call, which
  keeps the zero, NaN and empty-string rules in the one place they are written
  down. **Measured** with `icount`, one tree, a pre-change and a post-change
  compiler in the same session, three reps agreeing to 400 instructions: a
  million `map.has` calls on a one-entry map 142,684,576 -> 139,684,330
  (**-3.0 instructions a conditional**), `map-set` at a million keys
  2,585,734,750 -> 2,580,733,869 (**-5.0M, -0.19%**), `collection` and `bintree`
  unchanged. It also required `emit_logical` to read the left operand's block
  *after* the condition is emitted: a truth test splits its block now, and the
  `&&`/`||` phi otherwise names a predecessor that no longer branches, which
  LLVM refuses with `PHI node entries do not match predecessors`. Case 1290.
- **A native method is called through the inline cache** — 4.12.0. The
  member-call fast arm required the callee's `flags` to be zero, so a native
  class method — which carries `FN_BUILTIN` — always fell through to
  `tandem_invoke`: six argv stores, an invoke, and three tag tests on every
  `map.set`, `set.add`, `map.has` and `date.getTime`. A native method is a
  `TandemFn` like any builtin closure (the same eight arguments, `self` first),
  so the arm now admits anything whose flags carry none of `FN_GEN`,
  `FN_ASYNC` or `FN_MEM`; the invoke arm stays as the fallback for those, for a
  callee that is not a `TandemFn`, and for every receiver that is not an
  instance. **Measured** with `icount` (retired instructions), each program
  compiled from one tree by a pre-change and a post-change compiler in the same
  session, four reps of `map-set` and two of the rest: a million `map.has` calls
  on a one-entry map 203,684,336 -> 142,683,695 (**204 -> 143 instructions a
  call**, -61); `map-set` at a million keys 2,834,755,976 -> 2,585,720,607
  (**-249.0M, -8.8%**, 2.05x of C down to 1.87x). `collection` (four member
  calls in the whole program), `string-parts` and `levenshtein-matrix` 2048 move
  by under 0.001%. Case 1262.
- **An ASCII character read, written inline** — 4.12.0. `s.charCodeAt(i)`
  called into the string family and dispatched through its switch. On a string
  whose ASCII flag is set the whole read is a pointer test, a `T_STR` test, the
  ASCII flag, `-1 < i < len` on the doubles and a byte load, with the call kept
  as the arm every other shape takes: a receiver that is not a string, a string
  that is not ASCII (a code-point index is not a byte offset there), and an index
  that is negative, fractional, infinite, NaN or not a number. The pointer test
  comes before the header is read, because a string-typed expression can hold a
  tagged immediate. **Measured** with `icount`, three reps per build at load 4.70,
  the reps agreeing to 0.02%, three compilers in one session: a hash loop that
  reads one character per iteration, the shape the phase split was taken on,
  **114.2 -> 92.4 -> 54.4 instructions per character** — before the runtime's
  own ASCII shell (`52d5dee`), with it, and with this — so the shell bought 21.8
  and this buys **37.9 (-41.1%)**; and a loop that only accumulates one read per
  character **99.5 -> 51.7 -> 43.7**, where the shell bought 47.8 and this buys
  8.0. The two shapes disagree about which layer is worth more because a call
  also spills the loop's own state and blocks the optimiser around it: what a
  call costs depends on the loop holding it. Cases 1280 and 1281.

- **A string a loop subscripts carries its header once** — 4.11.0. The DP cell of
  an edit distance is `a[i - 1] === b[j - 1]`, and every element paid four header
  loads and two flag tests that cannot change inside the loop, because a string is
  immutable: its length, its ASCII flag and where its bytes are only move if the
  name is rebound. For a loop whose body subscripts a local string, the preheader
  loads the pointer, the length as an i32 and as a double, the address of the first
  byte and the ASCII flag, and `emit_str_char_eq` uses them when they are there —
  same guard, same runtime call when the strings are not ASCII or the index is
  outside, same code as before when the loop could not prove one. The subscripts
  are found by a whitelist walk that gives up on any node kind it does not know, so
  the worst case is a missed hoist and not a stale header; a name that can be
  rebound (`scan_fact` over body, update and condition, plus a closure in the
  function) or that the loop body itself declares refuses it, the latter because a
  string born in the loop does not exist in the preheader. **Measured** with
  `icount`: `levenshtein-matrix 2048 2` 614,613,866 -> 547,506,245 instructions
  (**-10.92%**, 146.5 -> 130.5 per cell), which moves that row's ratio to C from
  3.94x to about 3.5x, and the comparison in the DP cell alone 280,881,141 ->
  227,440,620 (**-19.0%**). The lane's own commit quotes a second A/B run's totals,
  614,614,162 -> 547,506,193; the last digits differ between runs and the percentage
  does not. Cases 1245 (a rebound string must defeat the hoist) and 1246 (a
  string born in the loop must not be hoisted; with the refusal removed its
  outer-level shape segfaults). The reason headers are scoped to the loop is
  dominance and not the guard's arms: a hoist is defined only on the arm that runs
  it, so a later loop finding one by name would use a value its block does not
  dominate.

- **An append of a short literal, written inline** — 4.11.0. `s = s + "x"`
  on an append-mode local called `tandem_str_append` per append; the literal's
  length and ASCII-ness are known at compile time and a literal cannot alias the
  buffer, so the bytes, the terminator, the length and the code-point count are
  written inline whenever the slot holds an owned string with room. Everything
  else — a number, an expression, `s += s`, a literal over 32 bytes, a slot that
  is a cell — keeps the call. **Measured** with `icount` per append over 20,000
  iterations: a one-byte literal **100.1 -> 27.2 instructions** (73 per append,
  **3.68x** on that path; the 24.1 a first shape measured is not the number, that
  shape having no pointer test), ten bytes
  114.1 -> 29.1, append plus a `.length` read 115.1 -> 38.2, and a **formatted**
  append unchanged at 239.8 -> 239.7, because that cost is the formatter and not
  the call. Cases 1260 and 1261.
- **A code-point count does not clear a string's owned flag** — 4.11.0.
  Every read of an append-mode variable cleared the owned flag, because a callee
  could capture the pointer; a loop that also asked for `s.length` therefore made
  every append allocate and copy the prefix. The count is exempt now, at its call
  site rather than by rule, because `tandem_str_cp_length` returns a double and
  cannot store the pointer. **Measured** with `icount`: 20,000 appends plus 20,000
  counts 346,708,539 -> 5,794,582 instructions (**59.85x**), while the same loop
  reading through an ordinary function is unchanged at 347,604,802, which is the
  proof the exemption does not spread. Cases 1250 and 1251.
- **A string's length, loaded once per loop** — 4.10.1. `tandem_str_cp_length`
  was called on every pass of `for (let i = 0; i < s.length; i++)`; it is now
  loaded in the preheader whenever the name cannot be rebound under the loop
  (assignment or increment of the name, or a closure in the function, refuse it;
  a method call on the string does not, because a string is immutable).
  Measured with `icount` on one-million-character probes: an empty loop 34.4M to
  29.4M instructions (34.4 to 29.4 per iteration) and the rolling-hash loop
  138.4M to 130.4M (138.4 to 130.4, -5.8%). Case 1170 carries the control where
  a rebind inside the loop must defeat the hoist. The remaining 29 instructions
  per iteration are the loop's own scaffolding — an alloca-backed counter and a
  tagged-boolean `select`/`icmp` per test — and belong to unboxing work, not to
  this change.

- **A number written straight into a string** — 4.12.0 (December 2026). `map-set`'s key
  build, `"k" + (s % 1000003)`, cost **462.7 instructions a key** with the
  collector off, and the split, measured by instrumenting `concat_text_number`
  with a variant per piece on the same million-key loop (three reps at load
  5.15, the collector on and off), was: **220 the number formatter**, 121 the
  allocation and the two copies (the copies are 6 of it), 85 the call with its
  tag tests and the `.length` read, and 37 collection on a transient key.
  `str_alloc` is not the 15 it had been guessed at, but it is not the largest
  piece either.

  The formatter was the removable piece, and the reason was visible: the path
  called `format_double_len`, which tests NaN, zero and two infinities and then
  calls `floor` and `fabs` twice before reaching a digit, while
  `tandem_str_from_double` already had the integral test this needs -- a cast
  and a compare. An integral value below 2^53 now writes the text half, the sign
  and the digits into the single allocation in one pass; everything else -- a
  fractional value, NaN, an infinity, 2^53 and above -- falls through to
  `format_double_len` unchanged, and the ASCII flag and the code-point count come
  from one helper both paths call, so they cannot drift apart.

  **Measured** with `icount`, three reps at load 2.43/2.43/3.12: the key-build
  loop 522.39M -> **450.53M, 462.7 -> 390.9 a key (-71.9, -15.5%)**, identical
  output; the two key loops of `map-set` 2,318.8M -> **2,180.9M (-137.9M,
  -5.9%)** against C's 1,385.1M, so **1.67x -> 1.57x**. The prototype in the
  earlier measurement read -97 a key, taken in an instrumented build carrying an
  env check in both arms; the clean number is the -71.9 above and I have no
  verified explanation for the difference, so the register keeps the number that
  was measured on the shipped code.

  Cases **1292** (the fast path's answers across integers, both operand orders,
  the sign before the first digit, -0, and the 2^53 boundary), **1293** (the
  values that fall back: fractional, `1e21`, `1e-7`, NaN, both infinities, and
  2^53), and **1294** (an honest ASCII flag and code-point count, where a
  non-ASCII prefix in front of a number shows a lie as a wrong `.length`). Each
  was checked by mutation: an unconditional `STR_ASCII` fails 1294 and dropping
  the sign fails 1292. The cases build their values through a parameter because
  `"é" + 12` with both halves literal is folded at compile time -- the first
  version of 1294 passed against the deliberate `STR_ASCII` lie for exactly that
  reason.

- **A payload of numbers is not scanned, and the scan marks four words an
  iteration** — 4.12.0. A tagged double is never a pointer, so an array the
  compiler proves holds numbers now carries `BLOCK_KIND_NUMBERS` on its data
  block and `drain_marks` skips that payload entirely; every site that can write
  an array payload clears the flag (`runtime/core.c`, `runtime/builtins.c`,
  `runtime/coro.c`, `compiler/irgen.c`), and the list is in the commit.
  **Measured**: `levenshtein-matrix 2048 2` 515,293,082 / 515,293,981 ->
  334,557,263 / 334,557,185, **-35.09%**, two reps each; `map-set` 5,013,824 /
  5,014,863 -> 4,504,467 / 4,504,457 (**-10.2%**); the pointer control
  `string-parts 200000` is 78,088,453 / 78,088,692 -> 78,089,728 / 78,088,465.
  Before it, the scan was made to mark four words an iteration with the four
  words loaded first — **-6.0%** on the same row (548,024,664 / 548,024,097 ->
  515,293,082 / 515,293,981) — and eight words is +16.7% while hoisting the size
  out of the condition is slower, both measured and kept in the comment so nobody
  re-derives them. **A stride leaves one, two or three words over, and a word
  left over is a word that does not get marked**: the first version handled only
  a single trailing word and the matrix benchmark answered `Type error: cannot
  assign to an index of number` inside one run, because a block whose payload was
  16 or 24 bytes past the stride had its last words skipped and the next
  collection freed live rows. The loop is therefore 32 + 16 + 8, and case 1263
  leaves every remainder but zero.
- **A statement of string reads and comparisons needs no span** — 4.12.0. A
  character read answers `undefined` at or past the end of a string and a
  comparison of two strings is a length and a memcmp, so neither raises and a
  statement built only of them cannot fail without a span of its own. The two
  `tandem_here_line`/`_col` stores in front of such a statement are a write the
  optimiser cannot see through, pinning every load around it; `stmt_cannot_panic`
  already elided them for arithmetic on numbers and for a subscript into a known
  array, and now also for a string subscript with a numeric index and for
  `===`/`!==` between two string-typed operands. **Measured** on
  `levenshtein-matrix 2048 2`, one compiler per column, two reps each:
  334,573,867 / 334,571,691 -> 300,946,030 / 300,946,145, **-33.63M, -10.05%**,
  79.8 -> 71.7 instructions per cell, and **2.650x -> 2.384x** of the clang -O3 C
  twin. Neither half is worth anything alone (only the subscript rule:
  334,563,954 / 334,563,560; only the comparison rule: 334,562,748 / 334,562,785),
  because the DP cell is `prev[j-1] + (a[i-1] === b[j-1] ? 0 : 1)` and the
  statement loses its span only when both are proved. `map-set 2048` and
  `string-parts 200000` are unchanged. Case 1266.
- **An array carries its element kind, and the join trusts it** — after 4.12.0.
  The join's remaining cost was not in its loop but in the fact that the loop had
  to ask each element what it was, and the answer is a property of the array:
  a buffer is all strings while every value ever written into it was one.
  `BLOCK_KIND_STRINGS` sits beside the all-numbers flag in the block header, so it
  costs no allocation and no field; `array_payload_write` keeps it on every path
  that stores a caller's `Value`, the emitter's inlined push clears it with a
  `tandem_array_forget_strings` at the site that knows the value is not a string,
  and a reserved-append loop says what it is about to write before it writes it.
  The join then has a typed loop that copies a piece without a tag test.
  **Measured** against main at `2da7432` (archlinux, clang 22, `-O2` both sides,
  three reps interleaved, load 6.03): a null-separator join of 200,000 pieces
  10,466,179 -> 7,742,472 (**-26.02%**), the same with a comma separator
  15,065,678 -> 9,579,292 (**-36.42%**), a join of 2,000 x 400-byte pieces
  1,185,664 -> 1,175,360 (-0.87%), and `string-parts 200000` 47,671,267 ->
  44,947,417 (**-5.71%**, 7.58x -> 7.14x of the C twin), with a push of 200,000
  strings unchanged (+0.03%).
  **The flag lied about one shape, and it was a wrong answer, not a slow join.**
  An array literal's elements are stored straight into the payload by
  `emit_array`, so the build of the literal is the only thing that can say what it
  wrote — and it said nothing, leaving `["a", 1, true, "b"]` claiming every
  element is a string. The typed loop then read the number as a string pointer and
  the program segfaulted. Found by a checked build, not by reading: with
  `TANDEM_CHECK_STRINGS=1` in the environment every write path and the join
  itself recount the payload and abort naming the site, and the first trip named
  `join` with `element 1 of 4`, which is what pointed at a write path that never
  reached a helper at all. The literal build now calls
  `tandem_array_forget_strings` unless every element is a string it can prove;
  case 1804 carries six literal orders and segfaults without that call (exit 139)
  and passes with it. **The growth estimate was quadratic** in the same unit: the
  one-pass join sized its buffer to exactly what the piece in front of it needed,
  so the next piece grew again, and a 200,000-piece join stopped finishing
  altogether. The estimate is back and aimed at the pieces still to come
  (`at / i * (len - i)`), capped, and always at least doubling, so it reaches the
  final size in one step without a join of long pieces asking for the terabyte
  behind it. Cases 1804 and 1805.


- **Integer loop counters and branchless select** — 27 December 2026 (open PR).
  The Levenshtein inner loop writes `best = prev[j-1] + (a[i-1] === b[j-1] ? 0 : 1)`
  and tests the min-of-three with `if`s on `f64` counters. This pass proves a
  whole, in-range loop start and bound, carries the counter as `i64` through
  condition, step and subscripts, and lowers numeric ternaries and the min/max
  conditional assignment to a bit-select of the two doubles (so LLVM emits a
  conditional move instead of a data-dependent branch). Semantics are unchanged:
  the proofs fall back to the previous `f64` path for a fractional start or
  bound, an assigned counter, a huge limit, a side-effecting arm or a
  non-number operand. Cases 2331 and 2332 pin the select (NaN, signed zero,
  side effects) and the counter (fallbacks, write-back).

  **Measured** against clean main at `46e0933` (beasted, 27 December
  09:30-09:39Z, 15 alternating rounds on `taskset -c 0`, load 3.13-9.48;
  candidate head `f7389a4`). The two passing rows are not slower: `bintree`
  14x2 -3.70% (IQR -14.20% to +0.42%) and 16x4 -7.67% (IQR -14.63% to
  +10.29%). The target rows are mixed: `levenshtein-matrix` 512 -32.84% and
  2048 -17.03%, `levenshtein-rows` 512 +25.47%, 128x20 +81.08% and 32x300
  +84.73%. Retired instructions rose on every touched row (+0.91% to +6.20%)
  and are flat on every row the change does not touch. On `levenshtein-rows`
  2048 branch misses fell from 1,258,332 to 1,093,629 (median of three) while
  instructions rose 6.20%: the branchless min-of-three removes mispredicts but
  the widened loop arithmetic costs more instructions than it saves. The full
  22-row table is in `docs/benchmark-results.md`. **Not merged as a win**; the
  gate passes on the two passing rows, and the numbers above are the verdict
  on the rest.

- **Builder literal loops fill the buffer in one call** — 27 December 2026
  (open PR). The `string-parts` loop `for (let i = 0; i < N; i++)
  parts.append("abcd")` was already recognized by the emitter, but it still ran
  one appending iteration per piece: a fourteen-instruction loop body with an
  `f64` counter and its NaN guard. `tandem_builder_lit_fill` now computes the
  trip count from the same floor/ceil rule, reserves once, and fills the
  repeated 1/2/4/8-byte pattern a qword at a time; the generic loop remains as
  the fallback for a count above 16,777,216 or a refused growth. A regression
  case in the new tests also pinned a pre-existing bug: a heap-backed builder
  returned by `toString()` was not detached before an append that fit in its
  spare capacity, so the caller's string changed. Cases 2341-2345 cover the
  fill count, non-zero start, inclusive and fractional bounds, non-ASCII code
  points, parity with the generic loop, handover, and the shared detach.

  **Measured** against clean main at `c16831d` (beasted, 15 alternating rounds
  on `taskset -c 0`, load 7.72-13.74, candidate codegen head `4cf2a07`):
  `string-parts` **-66.70%** paired median (IQR -78.82% to -43.00%), 0.881 ms
  -> 0.255 ms; C median 0.061 ms; retired instructions 38,741,400 ->
  37,542,000 (**-3.10%**). Passing rows re-measured over 31 rounds: `bintree`
  14x2 -8.26%, 16x4 -0.78%, neither >2% slower. Untouched rows are instruction
  flat and within the load scatter. The row still fails against C; the full
  22-row table is in `docs/benchmark-results.md`.

- **Builder literal fill in 32-byte blocks** — 27 December 2026 (open PR).
  After the previous unit, a breakdown at new main `aa2117b` put the remaining
  `string-parts` time entirely in the fill loop: new Builder + fill + take
  0.112 ms, reuse + fill 0.111 ms, allocation and `take` 0.000 ms. The fill
  pattern now expands to a 32-byte block and writes it with 32-byte moves plus
  16/8/4/2/1-byte tails. Against the previous fill at `aa2117b` (61 alternating
  rounds on `taskset -c 0`, reach row via `BENCH_REPEAT=576`, load 7.2-11.1):
  `string-parts` 0.1435 ms -> 0.1371 ms, **paired median -7.62%** (IQR -15.46%
  to +4.69%), retired instructions 37,544,412 -> 37,172,845 (-0.99%). The row
  still fails against C (~0.03 ms at the same repeat). The superseded
  `tandem_builder_lit_begin/cursor/end` helpers are removed. Cases 2346-2349
  cover every tail boundary and a fill after existing text.


- **Edit-distance matrix: packed small arrays, zero fill and the mismatch
  weight** — 28 December 2026 (open PR). Four changes aimed at the five
  `levenshtein-matrix` rows. A packed small array (pinned `i64` payload, no
  descriptor walk) is allocated by bumping the arena, and `tandem_array_fill_zero`
  fills a `row.push(0)` loop's range in one call instead of a push per element
  with its all-strings test. The all-strings check on a value store is an inline
  predictable test, and the DP cell `a[i] === b[j] ? 0 : 1` reads its weight
  from a 256-entry mismatch table indexed by the exclusive-or of the two codes
  (a boolean converted to a double any other way folds back into a branch).
  Paired gate at `1708cb7` against main `2c16aec`, 25 interleaved rounds, load
  6.5-11: `8 4000` -21.2%, `512 1` -11.0%, `2048 1` -13.8%, `32 300` +5.3%,
  `128 20` +4.6%; the same five read +3.1%, +3.4%, +17.4%, +21.8% and -4.6% one
  head earlier, so only the longer rows are outside the scatter. Instructions on
  `512 46` 215.4M -> 232.9M with branch misses 339,459 -> 40,784. The rows do
  not reach 1.00x (4.79x, 4.30x, 2.84x, 1.93x, 2.16x against C): the remaining
  gap is the matrix construction, where the C twin stays in 32-bit ints in one
  `malloc` while the language keeps doubles in a row per line. Cases 2540-2543.
  The full 22-row table is in `docs/benchmark-results.md`.


- **Flat numeric matrix build** — 29 December 2026 (open PR). The recognised
  row loop (`docs/flat-numeric-matrix.md`) is one `tandem_matrix_new(rows, cols)`
  call: every zero row is carved in one arena advance, packed when the row is
  at most 16 cells and two blocks above that; the row binding and the outer
  counter must be used nowhere else, and the row width may not mention the
  counter, or the loop stays general. Quiet gate against main `6a95650` (100
  interleaved rounds, load 1.88-2.29 for the matrix rows): `8 4000` -11.4%,
  `32 300` -21.2%, `128 20` -11.8%, `512 1` -2.0%, `2048 1` -36.1%; re-measured
  at main `c474826`: -20.4%, -22.3%, -10.1%, -4.3%, -16.7%, passing rows
  +1.4% and +0.7%. Retired instructions on `8 4000` 16.75M -> 14.04M (-16.2%). Passing `bintree` rows
  +0.7% and -2.2%, every other row inside the scatter. Rows now 5.12x, 4.20x,
  2.87x, 2.40x, 1.99x against C. Cases 2544-2547. Full table in
  `docs/benchmark-results.md`.

## Measured and not shipped

Work that was built, measured, and left out because the number did not earn its
place. Each entry keeps the numbers so the next attempt does not have to
rediscover them.

- **Where `levenshtein-matrix 8 x4000`'s gap goes: per-round matrix construction, and no narrow fix reaches parity** (27 December 2026). At `838b800d` the row reads 6.36x C in the timed table. Profiling the same binary at 8 x40000 rounds (`perf stat -e instructions:u,branch-misses:u`, then `perf record` on the same shapes, `perf report --sort symbol`; beasted, load ~50) gives **208.7M instructions against C's 51.8M (4.03x)** and **574,087 branch misses against 87,715 (6.55x)**. Per function:
  - Tandem: `t_fn_2` (distance) 43.5% of instructions; `tandem_alloc` 18.8%; `gc_collect` 12.8%; `tandem_array_fill_loop` 12.0%; `tandem_array_push` 2.4%; `floorf32x` 2.1%; `array_check_strings` 1.8%; `tandem_str_cp_length_at` 1.1%.
  - C: `distance` 98.8%; `malloc` 0.9%.
  - Branch misses: Tandem 25.5% in `libm floorf32x`, 23.4% in `t_fn_2`, 20.2% in `libc` (malloc/free), 4.7% in `tandem_array_fill_loop`, 4.2% in `tandem_array_push`; C 87,715 total.

  The DP function is only 43.5% of Tandem's retired instructions and is itself **90.7M against C's 51.2M (1.77x)**; the other **57%** is outside it: constructing ten arrays per round (nine rows plus the outer array), filling each with zeros and collecting them. C allocates one block per round (0.9% malloc) and does not initialise the interior cells. Removing all of that cell work still leaves 1.77x, so no emitter change reaches parity on this row; a first fix would have to make a 2-D numeric matrix contiguous or make the per-row array objects and their GC cheap, which are representation changes. `levenshtein-matrix 2048`, where construction is amortised, reads 2.33x here. **Decision:** no timed tax landed; leave the row excepted and re-open only with a flattened-array or small-array-allocation proposal.

- **Contiguous numeric array storage with a run-time kind, and why it did not
  ship** (25 December 2026). The arrays were given a kind in the header
  (`boxed`, `i32`, `i64`, `f64`), numeric payloads became contiguous slots of 4
  or 8 bytes, an empty boxed array adopted a numeric kind on its first numeric
  store, i32 widened to i64 on an out-of-i32 integral, every integral kind
  widened on a fractional, `-0`, NaN or Inf store, and anything non-numeric fell
  back to boxed. Every access dispatched on the kind at run time. Cases 2319-2322
  prove the behaviour and **the memory win is real**: an integral array of
  10000 elements holds **17272 bytes against 33528 for a fractional one**, and
  33520 on clean main (case 2321).

  It is not shippable, because the boxed baseline already reads an element as one
  8-byte Value word and a run-time kind test costs more than the slot saves.
  Measured on beasted, full twenty-two-row pass at `--reps 3`,
  `TANDEM_CC=/usr/bin/clang-23`, branch `79418be` against clean main `36e78c25`:
  **11 array-heavy rows regressed** -- `levenshtein-matrix 2048x1` 15.1 -> 54.4
  ms (**+259%**), `levenshtein-rows 2048x1` 16.3 -> 46.5 ms (**+186%**),
  `levenshtein-batch` +302%, the small levenshtein rows +45% to +386%, the
  `collection` rows +9% to +16% -- while the two passing rows were untouched
  (bintree 14x2 -0.5%, 16x4 +0.8%) and `nbody`, `map-set`, `string-parts` stayed
  in their bands (+1.7%, +0.7%, -6.8%). Retired instructions
  (`perf stat -e instructions:u`): `levenshtein-matrix 2048x1` 68.6M -> 251.9M
  (**3.7x**), `levenshtein-rows 2048x1` 67.4M -> 250.8M (**3.7x**), `collection
  1M` 244.0M -> 351.5M (1.4x).

  Per access the emitter paid a kind load, two comparisons, a pointer reload and
  the conversion -- 9 instructions against the baseline's 1 -- taking the
  Levenshtein DP loop from **16 to about 60 instructions a cell**. A branchless
  select form of the accessor was worse still (309.5M against 250.8M on
  `levenshtein-rows 2048`) and was dropped as well. Hoisting the test out of the
  loop leaves about 2x, so narrowing an element cannot pay for a run-time kind;
  it needs the kind known statically before the access.

  **The static-kind follow-up, and what the first pass measured.** Theo funded
  one time-boxed pass: narrow slots only where the compiler proves the element
  kind (or a loop specialisation on the kind), boxed otherwise, with the stop
  written in -- if no single row reaches instructions parity on
  `levenshtein-rows 2048` or `collection 1M`, drop it. The narrowest design was
  priced two ways before a line of compiler code was written. A static kind
  that emits direct slot access and nothing else is exactly today's boxed double
  access for an `f64[]` array (8-byte slots, one load), so parity there is a
  null change, and for an `i32[]` array it still cannot pay: the arithmetic in
  the loop is double, so every element is `fptosi`/`sitofp` converted at the
  slot. Priced with the same DP written in C at `cc -O2` (`int` slots, double
  locals and double adds, no bounds or tag checks -- an upper bound for any
  Tandem lowering of it): **85.2M instructions against main's 67.4M on
  `levenshtein-rows 2048`, 1.26x**, so no static-kind slot layout reaches
  parity while the arithmetic stays double.

  **And the row's wall gap is not in the array layout at all.** `levenshtein-rows
  2048` at main `36e78c25` is 16.3 ms in 67.4M instructions against C's 4.7 ms
  in 63.3M: the same instruction count, but **1.26M branch misses against C's
  5,026** (cache misses 26.6k against 8.3k). The mispredicts are the
  data-dependent select of `a[i - 1] === b[j - 1] ? 0 : 1` lowered to a branch,
  not the slot width. A narrower element cannot take that row; a branchless
  boolean piece can.

- **Three ways to stop allocating a key string, and why none of them shipped**
  (December 2026). After #360 the key build was 426 instructions, of which 6 was
  the copies, and the remaining allocation was measured by swapping the allocator
  inside `concat_text_number` for each shape below (`q_drop`, N=1,000,000, three
  reps at load 4.56, reps agreeing to 400 instructions):

  | shape | per key over the 59.7M loop |
  | --- | --- |
  | no allocation at all (one static `Str`) | 292.0 |
  | bump arena: pointer increment and header writes | 316.0 |
  | `str_alloc` as it is, collector off | 363.0 |
  | `str_alloc` as it is, collector on | 399.9 |

  So the allocation is 71.0 a key, and **24.0 of that is the bump and the header
  while 47.0 is everything `tandem_alloc` does around it** -- the free-list bin
  probe, three stat counters, the collection check and the block bookkeeping. The
  collector adds 36.9 on a key that dies immediately. The copies are 6.0; the
  other 232.3 is the call, the tag tests, the digits and the flags, which is what
  the formatter work left behind.

  **A bump arena for short-lived strings**: -47.0 a key, -94.0M of `map-set`'s
  2,180.9M, **1.57x -> 1.51x**. The 36.9 does not go away unless the arena's
  contents are never traced, and then the design owes an answer to "what happens
  to a string that outlives its epoch": a promotion copy, or never resetting while
  any pointer into the arena is live, and the runtime has no liveness information
  for the second. 4.3% of one row is not worth that answer first.

  **A small string inside the value**: ceiling -113.9 a key (allocation 71.0,
  collector 36.9, copies 6.0, and nothing more can be taken from a seven-byte
  key), -227.8M of the row, **1.57x -> 1.41x**. `Value` is a tagged 64-bit word
  and a sixteen-byte string does not fit in one, so the price is either 16-byte
  values -- every emitted signature including `tandem_str_concat(i64, i64)`,
  thirty-odd string entries, frame layout and the collector's marking of frames --
  or a union trick with no room for the payload. Its entire worth on this row is
  0.16x for a re-derivation of the value representation.

  **The inline string, re-priced against the key lengths map-set actually has**
  (24 December 2026). The keys are `"k" + (s % 1000003)`: over the benchmark's
  own LCG, 90.0% of the million keys are seven bytes and 10.0% are six or shorter
  (13 of two, 87 of three, 843 of four, 9,021 of five, 89,990 of six, 900,042 of
  seven). A `Value` is a tagged 64-bit word for which the tag is the top sixteen
  bits, so the payload is 48 bits: six bytes with no room left for a length, or
  five bytes beside a length in the tag. Six tags are free there -- `0x7FF8` and
  `0x7FFB` to `0x7FFF`, beside `0x7FF9` for immediates and `0x7FFA` for pointers
  -- so the length can be the tag and the payload can hold six bytes. That
  inlines at most 10% of map-set's keys, so the ceiling is not -113.9 a key but
  about -11, while every reader -- the compiler's own header loads in
  `compiler/irgen.c` and the runtime's `tandem_str_*` entries -- takes a tag test
  on every access to the 90% that stay heap strings. Stopped before a line was
  written: to reach -113.9 a key the value has to be sixteen bytes, and that is a
  re-derivation of the value representation, not a small-string change.

  **Nothing**, and this is the third answer rather than a shrug: a Tandem string
  is a value, every concatenation produces a new one, and the Map retains the key
  it is given. C's `snprintf` into a reused stack buffer is a lifetime its
  programmer manages; a language that keeps the key cannot offer it. The row keeps
  1.57x with the reason written down.

  **What the suite would not catch if a small-string path were built**, kept
  because it is the part of this worth more than the prices: cases 113 (an append
  with a retained alias), 1221 (an append keeps the count and the flag), 002,
  118, 1220, 1071, 1072, 1291, 1294 and 1292-1294 would catch a broken inline
  representation, and the collector stress cases 900-919 would catch a marking
  mistake under pressure. But no case in the 603 compares a string's identity
  across a growth, so a caller holding an inline buffer's address would pass; no
  case puts a short string in a `map-set`-shaped key and forces a collection while
  it is still a key (the benchmark does that and asserts nothing); and nothing
  would catch an inline string that is never registered as a root, because the
  suite has no moving collector. A promotion-on-growth design needs a new case for
  "short, then grown, then read through an older reference", and that case does
  not exist.

  **Shipped** (piece two, December 2026; `runtime/layout.h`,
  `runtime/tandem.h`, `runtime/core.c`, `runtime/objects.c`,
  `runtime/builtins.c`, `compiler/irgen.c`, case 2323): a string of up to six
  bytes lives in the Value. Up to five bytes use tag `0x7FFB` (40 bits of bytes,
  a 3-bit length and an ASCII flag); a six-byte string uses `0x7FFC`. The
  integer tag moved to `0x7FFD`, the top of the reserved tag run, so `is a
  number` stays one unsigned compare in emitted code and in the runtime. A
  scratch `Str` header is built only where a pointer outlives a statement, and
  map hashing and `"k" + number` read the payload bytes directly. Against clean
  main `fa589d7`, 3-rep `perf instructions:u`: `bintree` +0.03% / +0.00%,
  `string-parts` +0.02%, `collection` +0.19..0.25%; rows that keep heap strings
  pay one tag test, `map-set` +5.57% (1,864,985,071 -> 1,968,810,809,
  1.338x -> 1.412x).

- **A cheaper number in a string concatenation** (December 2026). `map-set`'s
  key build, `"k" + (s % 1000003)`, measured **~426 instructions a key** with the
  collector off (the `q_drop` loop: 522.4M with the collector, 485.5M with
  `TANDEM_GC_OFF=1`, against 59.7M for the loop alone; three reps, the shape is
  item 11's). Split
  by instrumenting `concat_text_number` with an env-switched set of variants and
  measuring each on the same million-key loop, three reps at load 5.15, the
  collector on and off:

  | variant | instructions at 1M | per key over the bare loop |
  | --- | --- | --- |
  | the loop alone (LCG and modulo) | 59.7M | -- |
  | allocator removed, digits replaced by a constant | 177.7M | **85**: the call, the tag tests and the `.length` read |
  | + `str_alloc` and the two copies | 335.5M | **+121**, of which the copies are 6 |
  | production, `format_double_len` | 555.4M | **+220** the formatter |
  | + collector, measured by `TANDEM_GC_OFF=1` | | **+37** |

  So of the 426 a key: **the formatter is 220** (digits are about 126 of it -- a
  one-digit key measured 106 cheaper than a six-digit one -- and the rest is the
  guard chain), allocation and copies are 121, the call with its tag tests and
  the length read are 85, and collection on a transient key is 37. `str_alloc`
  is not the 15 it was guessed at, but it is not the largest piece either.

  The formatter is the removable piece, and the reason is visible: the path calls
  `format_double_len`, the general formatter, which opens with NaN, zero and two
  infinity tests and then calls `floor` and `fabs` twice before reaching the
  digits, while the runtime already has `tandem_str_from_double`, written for
  exactly this case, whose integrality test is a cast and a compare.

  **Shipped** (`runtime/core.c`, `concat_text_number`): the integral fast path
  with both conditions the prototype lacked. The result's flags go through
  `concat_text_number_flags`, so `STR_ASCII` is decided from the text half as the
  slow path decides it, and only an integer below 2^53 takes the fast arm: a
  fractional value, NaN, an infinity and 2^53 or above fall through to
  `format_double_len`. Re-measured at main `07ce2ec` on the million-key row with
  `icount`, three interleaved reps against a build with that one branch disabled,
  load 4.68 to 4.70 beside each rep: 2,156,666,838 -> 1,998,093,325 instructions,
  **-158.6M, -7.35%** (79 instructions a key over the two million keys the row
  builds). Against the C twin's 1,426,559,612 the row reads **1.51x -> 1.40x**.
  Case 2162 holds the four fall-throughs, the ASCII flag on a non-ASCII text half
  and a map round-trip. What is left on the row is allocation and collection (121
  plus 37 a key), and a key that is not built at all is the language's answer.
- **A power-of-two modulo as a mask** (December 2026). `x % 2^k` where `x` is
  proven integral and non-negative is `and x, 2^k - 1`, and the division it
  replaces is the most expensive single operation in the `string-parts` hash loop.
  Built as a mutation of `emit_mod` and measured with `icount`, three reps, load
  5.39, on that row at `496c2ec`: replacing the `srem` with an `and` while keeping
  the whole-number guard 47,087,863 -> 43,887,752 (**-4.0 per character**); adding
  the sign proof the semantics require -- a negative dividend must keep the
  modulo, and `-0 % k` is `-0` and not `0` -- puts it at 47,887,597, which is
  **worse than doing nothing**. The division costs 4.0 instructions per character
  here and proving the sign costs 4.0, so the rewrite pays nothing on the row that
  motivated it. The 23.8 per character that a modulo seemed to cost is almost all
  the guard machinery around it (range and whole-number tests, four bitcasts, two
  conversions), and a mask cannot remove any of that because integrality still has
  to be proven. **Not shipped.**

- **Open question: a module-scope accumulator in a module-level loop.** First seen
  as "a literal string's characters cost more than a built one's", which was the
  wrong reading. A hash loop over an 800,000-character literal reads 87.0
  instructions per character when the accumulator is a module-scope `let`, and 46.0
  with the same literal, the same loop and the accumulator local to a function; the
  joined string reads 47.0 with a module-scope accumulator and 46.0 with a local
  one. So neither the literal nor the string's origin is the difference -- the 41
  instructions per character appear only for the module-scope accumulator in a
  module-level loop, and only in the literal program. Measured with `icount`, three
  reps agreeing to 0.01%, one tree at `cfee9d46`. Not explained; recorded so the
  next pass starts from the discriminator instead of the first guess.

- **A length fact for arrays a counting loop fills** (B.7, December 2026). The
  fact: `let prev = []; for (let j = 0; j <= n; j++) prev.push(...)` leaves
  exactly `n + 1` slots, so a later `for (let j = 1; j <= n; j++)` has its
  counter below that array's length and `prev[j]`, `prev[j - 1]` need no range
  test — the shape of the two rolling rows of a Levenshtein distance, whose
  bound is `n = b.length` and whose arrays the per-(counter, array) index fact
  cannot reach. Built and green (`c7a5c31` on branch `perf/filled-length-fact`,
  cases 1039-1040, which include the control where a fill loop one slot short
  must still panic); it removes three check sites from that workload's IR (nine
  panic sites to six, 1282 lines of IR to 1243).
  **Measured, unresolved:** on this box at load 6.15, three interleaved A/B
  pairs at `2048 2`, wall clock 61 ms to 57 ms (**+6.6%**, median paired 0.0%,
  p10-p90 +17.4% to -4.9%) and user CPU 0.06 s to 0.05 s. That is inside the
  noise band the day's own control established — `bintree`, untouched by the
  change, moved 41% in wall clock between two CI runs — so the work is not
  shipped and the question stays open, not answered. What it would need is a
  measurement that interleaves both binaries on one machine at a load low enough
  to see a few percent.

- **The join half of `string-parts`, priced by phase** (December 2026). Item 13
  left `string-parts` at 47,746,504 instructions (7.59x) and 0.60M of its
  regression unexplained: "layout in the join half of the program, which the
  emitter does not touch". This is that half, split the way the `map-set` key
  build was -- a probe per phase, `icount`, three reps interleaved in one pass at
  load 7.90, every arm on one tree at `0d04ca3` with identical answers. The reps
  agree to 0.04% on the largest probe; the figures below are that pass.

  | phase | probe | instructions | per unit | of the row |
  | --- | --- | --- | --- | --- |
  | the push loop alone | 200,000 `push("abcd")` | 2,938,733 | 14.7 a push | 6.2% |
  | `+ join("")` | the same, then the join | 9,539,242 | -- | 20.0% |
  | the join, added cost | difference | 6,600,509 | 33.0 a piece | 13.8% |
  | the read, added cost | row 47,746,504 - the join probe | 38,207,262 | 47.8 a char | 80.0% |

  Both probes include process entry, so the difference is cleanly the join and
  the 2.94M that is left is the push loop. Callgrind on the whole probe reads
  9,573,924 against `icount`'s 9,539,242, **0.36% apart**, and attributes 4,800,069
  to `array_join_with` and 1,800,005 more to the helpers it inlines -- 6.60M, which
  is the `icount` delta. Two instruments landing on the same number from opposite
  directions is what makes the phase split usable rather than decorative.

  **The read half is where the row is**, and inside it the modulo is the single
  largest line. Four probes over `"abcd".repeat(200000)` -- 800,000 characters,
  every arm including the construction, so the deltas are the loop's:

  | probe | instructions | delta | per char |
  | --- | --- | --- | --- |
  | bare loop, `h = h + i` | 9,138,197 | -- | -- |
  | `h = h + code` | 23,538,285 | +14.40M | +18.0 |
  | `h = h * 131 + code` | 24,338,927 | +15.20M | +19.0 |
  | the same, `% 4294967296` | 43,538,536 | +19.20M | **+24.0** |

  So the character read and the multiply are 19.0 a character and **the modulo
  is 24.0 -- 19.20M, 40% of the row** -- which is the number the earlier
  "power-of-two modulo as a mask" entry found from the other end (23.8 a
  character, `496c2ec`) and explains: the mask removes 4.0 a character of
  `srem`, and proving the sign semantics require adds 4.0 back, so a mask on
  this loop is a wash. That entry stands and this row is not the place to
  reopen it; what the decomposition adds is that the 24.0 is the *guard
  machinery* around a constant power-of-two divisor, and no cheaper division
  removes it.

  **The join's second pass has a price.** `array_join_with` walks the array
  twice: once to sum the piece lengths and decide ASCII, once to copy. Taking
  the first walk out -- a prototype that guesses eight bytes a piece, allocates
  that, and doubles on overflow instead of measuring -- took the probe from
  **9,538,889 to 8,338,624 instructions, -1.20M (-12.6%), -6.0 a piece**, three
  interleaved A/B pairs (9,538,889 / 9,539,392 / 9,539,764 against 8,338,624 /
  8,339,056 / 8,338,194), with identical output at 200,000 pieces. On the row that is **-2.5%, 7.59x ->
  about 7.40x**, and it is the shape to build if this half is picked up again:
  one pass, a capacity guess grown by doubling, and the ASCII flag carried by
  the pieces as the copy sees them. The prototype is a price, not a patch -- it
  assumes every piece is a string and no separator, and a shipped version owes
  the non-string, separator, growth and flag paths.

  **Nothing here is shipped.** The two priced lines are -1.20M and a wash, and
  together they cannot move the row out of the 7.4x-7.6x band; the row's own
  read is 80% of it and the biggest line inside the read is a decline that has
  already been written down once.

- **The join built in one pass, and what the measure walk really cost** (December
  2026). The phase split above priced `array_join_with`'s first walk -- sum the
  piece lengths, decide the flag -- at 6.0 a piece, and a prototype that guessed
  eight bytes a piece and never grew measured -1.20M on the probe. That
  prototype turned out to be measuring two things at once, and this is the shape
  built properly and priced against the shipped one, `icount`, three reps
  interleaved, load 6.06-9.99, every arm on one tree at `0d04ca3`:

  | shape | `join("")`, 200k pieces | `join(",")`, 200k pieces | row |
  | --- | --- | --- | --- |
  | two passes, shipped | 9,538,900 | 12,538,400 | 47,746,100 |
  | one pass, general loop (converted pieces, separator, growth in the loop) | 11,939,000 (+25.2%) | 13,538,000 (+8.0%) | 50,145,600 (+5.0%) |
  | one pass, string loop with a tag test and a capacity test | 9,739,300 (+2.1%) | 11,738,500 (-6.4%) | 47,945,700 (+0.4%) |
  | the same without the capacity test | 9,139,000 (-4.2%) | -- | -- |
  | the same without the tag test | 8,139,200 (-14.7%) | -- | -- |
  | the same without either | 6,338,900 (-33.6%) | -- | -- |

  So the walk is really worth 6.0 a piece, and **giving it up costs about the
  same again**, in three parts that only show up when each is removed on its own:
  the capacity test is 0.60M (3.0 a piece), the per-element tag test is 1.00M
  (5.0 a piece), and the rest of the general loop's structure -- conversion
  tests, separator boundary, flag, all inside the copy loop -- is 2.40M (12.0 a
  piece). A join with a separator still wins, because the second walk paid that
  boundary test twice (-6.4%); the null-separator join the row uses does not
  (+2.1%), and `string-parts` moves 47,746,100 -> 47,945,700, **7.59x -> 7.56x**.

  The 5.0 a piece the tag test costs is not the test: it is that a data-dependent
  `break` stops clang unrolling the copy loop. That is why the only shapes that
  reach the prototype's number are the ones that do not ask each element what it
  is -- and why the shape to build next is not this function but a fact about the
  array. Two ways to have it: the emitter can name a join for a `string[]` it can
  see (sound only while no cast can put anything else in that array), or the
  array can carry an element kind that `push` and `set` maintain, which costs two
  instructions on a path that already costs 14.7 and makes the join's typed loop
  a `load` instead of a judgement. The second is the one that can be defended;
  the first is the one that is cheap. **Not shipped**, and the case that pins
  every path of the join (converted pieces, nullish fields, the separator, 20k
  pieces past the first capacity, a non-ASCII separator, the flag read through
  indexing) landed with this record: case 1804, which holds whatever shape comes
  next to the answers the language already gives.

## Phase 5

All five notes are written: `docs/tagged-values.md`, `docs/gc-evolution.md`,
`docs/string-semantics.md`, `docs/dynamic-dispatch.md`,
`docs/coroutine-stacks.md`. None changes the default execution model.

## Where the collection row's time goes: the stages, measured (28 December 2026)

Measured at main `b15da850`, N=200000 on the 1,000,000 row's shape, on
`beasted` (i7-7600U), Tandem at the default `-O3` with the runtime at `-O2`,
the C twin by `clang-23 -O2 -lm`. Load average 6 to 11 during the pass.

**The stages are timed separately** (`~/.capy/work/coll-perf`: `probe.tdm`,
`probe3.tdm`, `cstages.c`, each running one stage 20 times inside its own
timer), so the row's 1.45x wall-clock gap can be read stage by stage:

| stage | Tandem ms | C ms | excess |
| --- | ---: | ---: | ---: |
| map `x => x * 3 + 1` | 1.20 | 0.24 | +0.96 |
| filter `x => x % 7 === 0` | 2.90 | 0.56 | +2.34 |
| string build 20k -> 28.7k strings | 2.00 | 3.80 | -1.80 |
| join "," | 0.80 | (in the C string build) | +0.80 |

**The string half is not the gap.** Tandem's `String` conversion (about 50
instructions an integer, inline for six digits and one heap `Str` beyond) plus
the join is about a millisecond faster than the C twin's `snprintf` into a
growable buffer at the same size.

**The gap is the two numeric passes, and it is the boxed callback ABI.**
Retired instructions per element, from `icount` on `probe3`:

- `map`: 22 a element (13 cycles), against the C loop's 4.
- `filter`: 24 a element (30 cycles), against the C loop's 5.
- the closure bodies are the generic boxed form: `x * 3 + 1` is a tag test
  (`is_number`) then `mulsd`/`addsd`; `x % 7 === 0` is the tag test, the range
  test, `cvttsd2si`/`cvtsi2sd`, the magic-number division by 7 and a `ucomisd`
  select. Each call is `call3`'s direct arm: nine instructions of setup
  (including the two `V_UNDEF` slots the eight-argument `TandemFn` ABI spills
  to the stack even when three arguments are used) plus the call.

Two fixes were tried and measured neutral, and are **not shipped**:

- writing the filter's item unconditionally and counting after the predicate
  (removes the data-dependent store branch): retired instructions unchanged to
  within 300 of 50.5M and cycles within noise, and the write doubles the
  store traffic only when the predicate drops, so the trade is not there.
- answering `true`/`false`/nullish inline instead of calling
  `tandem_truthy`: no change in the emitted program, because the call was
  already inlined at that site by the build.

**What would close it** is the callback specialisation already proposed in
item 12 (B1-B5): a direct entry point for a closure whose body is numeric, so
the two passes drop from 20-odd instructions a element to the C twin's 5. That
is a backend change across the ABI and is not something a runtime edit reaches.

- **Default `Array#sort()` over a string array: flat keys and a packed first
  word** — after 4.13.0. `merge_sort` compared through
  `tandem_str_from_value` plus `tandem_str_cmp` per pair. An all-string array
  now builds a key per element once (the first eight bytes packed big-endian
  into a `uint64_t`, the length, the value) and quicksorts the keys in place;
  equal strings are indistinguishable, so the string-only path does not need
  the merge's stability. Most comparisons decide on the packed word; `memcmp`
  from byte eight runs only on a tie. Short strings (bytes carried inline in
  the value) are decoded into the word, so no pointer outlives the key. Small
  ranges close with insertion sort and an already ordered array returns before
  any sort. Case 975. **Measured** on beasted (load 12 at start, three rounds
  interleaved): the control row `str-sort` (300k vocabulary words, default
  compare) 461 ms -> **187 ms** against C `qsort`+`strcmp` 231 -> 248 ms, ratio
  **2.00 -> 0.75**; `sort-1m`, `string-concat`, `hashmap` and `array-reduce`
  moved within load noise and do not take the path. Cases 975, 1098 and the
  differential 958 still pass.
