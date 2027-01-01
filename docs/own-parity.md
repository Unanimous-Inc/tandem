# Own-backend parity ledger

This is the bar the own backend is tracked against. Shahzain, relayed 29
December 2026 at 16:12 PKT:

> I want full parity between llvm and our own systems, clang everything, so
> there are to be no gaps if we were to use it.

The own backend (`TANDEM_BACKEND=own` or `--backend own`) must match the LLVM
path in capability. Every suite must pass through it with no exceptions. The
only differences allowed are speed and the wording of diagnostics; a program
that builds and runs through the LLVM path must build and run with the same
answer through the own path.

This file is a ledger, not a status note. Every row below is a gate. The
default backend stays LLVM until every row is green.

At `568537f7` (31 December 2026), 5 of 8 suites are green and 12 of 23
capability rows are green. The default stays LLVM.

## The rules

**Tick rule.** A row turns green only when its suite is fully `PASS` through
the own backend at a named commit. The pull request that closes a bucket ticks
the row in the same pull request that makes it pass; a row is never ticked
after the fact and never ticked for a partial pass. The counts stay in the row
beside the commit they came from.

**Flip rule.** The default switches to `own` (the one line in the driver,
`compiler/build.c`'s default in `build_backend`) only when every row in this
file is green. No row is exempt: not the suites, not the build kinds, not the
constructs, not `tandem ir`.

**Guard.** `tests/own-parity-check.sh` runs inside `tests/tooling.sh` (group
`own-parity`). It fails when the suite table is missing a suite
`tests/own-suite.sh` knows, when it names a suite the runner does not know,
when a row is malformed or ticked against its own result, when the recorded
commit is missing or unknown to this tree, and — when a run tally is passed to
it — when any count differs from that tally. In a shallow clone whose history
does not contain the recorded commit, the guard checks the sha's shape only and
says so.

## Suites through `tests/own-suite.sh`

These are the eight suites the own-suite runner knows. `PASS` means the suite
exited zero with no failing case; a row is green only on that condition.

Counts recorded at commit `568537f76b0eab62c7bef7e9072613cf1c856c98bec918406fd61cbd2c7038d4`
(main, 31 December 2026), from a run on `beasted`:

```
TANDEM_CC=/usr/bin/clang-23 TANDEM_TEST_JOBS=2 bash tests/own-suite.sh --out /tmp/own-suite.md
```

| suite | LLVM path | own backend | passed | failed | state |
| --- | --- | --- | ---: | ---: | --- |
| run.sh | PASS | FAIL | 1154 | 9 | open |
| negative.sh | PASS | PASS | 82 | 0 | green |
| differential.sh | PASS | PASS | 96 | 0 | green |
| cabi.sh | PASS | FAIL | 13 | 1 | open |
| no-std.sh | PASS | FAIL | 17 | 2 | open |
| gc-tests.sh | PASS | PASS | 2 | 0 | green |
| guard-tests.sh | PASS | PASS | 4 | 0 | green |
| docs.sh | PASS | PASS | 41 | 0 | green |

## Capabilities

Every user-visible capability of the LLVM path has a row. Where a capability
has its own suite or cases, the counts are the cases run through the own
backend at the same commit.

| capability | LLVM path | own backend | cases | state |
| --- | --- | --- | ---: | --- |
| core tier (`--no-std`, `#![no_std]`) | PASS | FAIL | 17/19 | open |
| alloc tier (`--tier alloc`) | PASS | FAIL | — | open |
| std tier and full std library | PASS | FAIL | 1154/1163 | open |
| `--shared` loadable libraries (`tests/plugins.sh`) | PASS | FAIL | — | open |
| `--c-shared` C-ABI modules (`tests/cabi.sh`) | PASS | FAIL | 13/14 | open |
| C-ABI import (`extern`, `extern module`) | PASS | FAIL | 7/8 | open |
| C-ABI export (plain C functions and manifest) | PASS | FAIL | 13/14 | open |
| exceptions (`try`, `catch`, `finally`, `defer`, `throw`) | PASS | PASS | 26/26 | green |
| coroutines (`async`/`await`, generator stacks) | PASS | PASS | 23/23 | green |
| closures and captures | PASS | PASS | 12/12 | green |
| regex | PASS | PASS | 30/30 | green |
| classes (methods, inheritance, statics) | PASS | PASS | 27/27 | green |
| generators (`yield`) | PASS | PASS | 6/6 | green |
| own IR for every construct (`tandem ir`) | PASS | FAIL | — | open |
| same program semantics (`tests/differential.sh`) | PASS | PASS | 96/96 | green |
| debug info (`-g`) | PASS | PASS | 1/1 | green |
| wasm target (`tandem wasm`) | PASS | FAIL | — | open |
| assembly listing (`tandem asm`) | PASS | FAIL | — | open |
| runtime port differentials (`tests/runtime-port.sh`) | PASS | FAIL | 0/10 | open |
| no-toolchain gate (`tests/no-toolchain.sh`) | PASS | PASS | 10/10 | green |
| own object pipeline (`tests/own-elf.sh`) | PASS | PASS | 8/8 | green |
| arm64 Mach-O objects (`tests/arm64-macho.sh`) | PASS | PASS | 1/1 | green |
| arm64 Mach-O executables (`tests/arm64-macho-exec.sh`) | PASS | PASS | 1/1 | green |

The case sets for the construct rows are the `tests/cases` files that name the
construct (`regex`, `class`, `closure`/`capture`, `coroutine`/`async`/`await`,
`generator`/`yield`, `exception`/`throw`/`try`/`catch`/`finally`/`defer`) plus
the `extern`/`extern module` files for C-ABI import; the no-std, cabi,
differential and plugin rows are their suites, and the runtime-port,
no-toolchain, own-elf and arm64 rows are their named scripts. Where a
capability has no case count the refusal or probe is named below.

## Where the gaps are at `568537f7`

The remaining failures from this run's grouped output:

- `run.sh` 1154/1163, 9 failures:
  - 1 compile error (2240-router-matches-params-and-runs-middleware-in-order)
  - 1 `the own backend does not lower a C f64 argument yet`
    (2300-ffi-scalars-and-cstrings)
  - 1 `alloca-block` IR verifier refusal (2359-core-io-transforms-stdin-bytes)
  - 5 web-build cases (4 deploy/serve plus the watch build, e.g. 2384, 2385,
    2600, 2601)
  - 1 watchdog timeout `exit status 124`
    (2623-sse-writer-applies-backpressure-to-a-slow-reader)
- `cabi.sh` 13/14: "the Tandem host builds" fails — the compiler segfaults on
  `examples/cabi/host.tdm`.
- `no-std.sh` 17/19: "the core binary has the program's own main" and "an
  alloc program imports an alloc module".
- `runtime-port.sh` 0/10: every C-twin case fails under the own backend.
- C-ABI import 7/8: 2300-ffi-scalars-and-cstrings fails; every other
  capability subset passes.
- `tandem ir` prints own IR for a core-tier program; a std-tier program still
  prints LLVM IR.
- Refused outright at this commit: `--shared`, `tandem wasm`, and the
  `tandem asm` listing.
- Passed at this commit: `negative.sh` 82/82, `differential.sh` 96/96,
  `gc-tests.sh` 2/2, `guard-tests.sh` 4/4, `docs.sh` 41/41,
  `no-toolchain.sh` 10/10, `own-elf.sh` 8/8, `arm64-macho.sh` (54 checks),
  `arm64-macho-exec.sh` (130 checks), and `-g` debug info 1/1.

## Refreshing the ledger

1. Build the compiler at the commit the counts will name (`make -j2` under the
   shared lock) and run:

   ```
   TANDEM_CC=/usr/bin/clang-23 TANDEM_TEST_JOBS=2 bash tests/own-suite.sh --out /tmp/own-suite.md
   ```

2. Replace every suite row with that run's result, passed and failed counts,
   and record the full 64-character commit in the line beginning `Counts
   recorded at commit`. Run the capability case subsets at the same commit and
   update their counts too.
3. Verify:

   ```
   bash tests/tooling.sh own-parity
   bash tests/own-parity-check.sh --tally /tmp/own-suite.md
   ```

A pull request that makes a bucket pass ticks the row in that same pull
request (tick rule). When every row in this file is green, the flip is the one
line in `compiler/build.c` that makes `build_backend()` answer `1` with no
environment override, together with the `backend (the default stays LLVM)`
check in `tests/tooling.sh`.
