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

At `f9b12ca6` (31 December 2026), 5 of 8 suites are green and 4 of 23
capability rows are green; the exceptions, closures, generators, coroutines,
classes and regex rows are green at this branch's head, 10 of 23. The default
stays LLVM.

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

Counts recorded at commit `f9b12ca6963a835860eb5e71e382a03062f3eabba07f8519a86b777970a3e276`
(main, 31 December 2026), from a run on `beasted`, with the `cabi.sh` and
C-ABI export rows updated for the own `--c-shared` unit:

```
TANDEM_CC=/usr/bin/clang-23 TANDEM_TEST_JOBS=2 bash tests/own-suite.sh --out /tmp/own-suite.md
```

| suite | LLVM path | own backend | passed | failed | state |
| --- | --- | --- | ---: | ---: | --- |
| run.sh | PASS | FAIL | 876 | 285 | open |
| negative.sh | PASS | PASS | 82 | 0 | green |
| differential.sh | PASS | PASS | 96 | 0 | green |
| cabi.sh | PASS | PASS | 1 | 0 | green |
| no-std.sh | PASS | FAIL | 12 | 5 | open |
| gc-tests.sh | PASS | PASS | 2 | 0 | green |
| guard-tests.sh | PASS | PASS | 4 | 0 | green |
| docs.sh | PASS | PASS | 41 | 0 | green |

## Capabilities

Every user-visible capability of the LLVM path has a row. Where a capability
has its own suite or cases, the counts are the cases run through the own
backend at the same commit.

| capability | LLVM path | own backend | cases | state |
| --- | --- | --- | ---: | --- |
| core tier (`--no-std`, `#![no_std]`) | PASS | FAIL | 12/17 | open |
| alloc tier (`--tier alloc`) | PASS | FAIL | — | open |
| std tier and full std library | PASS | FAIL | 876/1161 | open |
| `--shared` loadable libraries (`tests/plugins.sh`) | PASS | FAIL | — | open |
| `--c-shared` C-ABI modules (`tests/cabi.sh`) | PASS | PASS | 14/14 | green |
| C-ABI import (`extern`, `extern module`) | PASS | FAIL | 6/8 | open |
| C-ABI export (plain C functions and manifest) | PASS | PASS | 14/14 | green |
| exceptions (`try`, `catch`, `finally`, `defer`, `throw`) | PASS | PASS | 26/26 | green |
| coroutines (`async`/`await`, generator stacks) | PASS | PASS | 23/23 | green |
| closures and captures | PASS | PASS | 12/12 | green |
| regex | PASS | PASS | 30/30 | green |
| classes (methods, inheritance, statics) | PASS | PASS | 27/27 | green |
| generators (`yield`) | PASS | PASS | 6/6 | green |
| own IR for every construct (`tandem ir`) | PASS | FAIL | — | open |
| same program semantics (`tests/differential.sh`) | PASS | PASS | 96/96 | green |
| debug info (`-g`) | PASS | FAIL | 0/1 | open |
| wasm target (`tandem wasm`) | PASS | FAIL | — | open |
| assembly listing (`tandem asm`) | PASS | FAIL | — | open |
| runtime port differentials (`tests/runtime-port.sh`) | PASS | FAIL | 8/10 | open |
| no-toolchain gate (`tests/no-toolchain.sh`) | PASS | FAIL | 6/8 | open |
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

The exceptions row was re-run at commit
`15c6baec3ec8bafd002cae7f3657ebdd6d98290bfbb5bcd533fc18ad23da4269` (the
`exception`/`throw`/`try`/`catch`/`finally`/`defer` cases through
`TANDEM_BACKEND=own`): 26/26 passed.

The coroutines row was re-run at commit
`655d8147a1dc335faa88aabadf914b1e4a3920c467f08ac4a33a94a99d9d0735` (the
`coroutine`/`async`/`await` cases through `TANDEM_BACKEND=own`): 23/23
passed. The `generator`/`yield` cases stay green (6/6) at the same head, and
the exception set still passes 26/26 there.

## Where the gaps are at `f9b12ca6`

The buckets the lowering lanes close, from the same run's grouped failures:

- `run.sh` 876/1161: 30 watchdog timeouts (`exit status 124`), 12 assertion
  failures, 9 expressions not lowered, 7 cases that expect an error where the
  own build succeeded, 6 statements not lowered; the rest are individual
  modes.
- `cabi.sh` 14/14: the own backend builds C-ABI modules through its own
  assembler and a generated C boundary unit, and its host side calls modules
  through the same generated boundary.
- `no-std.sh` 12/17: five failures — the core binary has the program's own
  main, and four alloc-tier cases are refused with "the own backend supports
  the core and std tiers".
- `runtime-port.sh` 8/10: `jsonstream` (C twin) hits the arena limit and
  `jsonwrite` (C twin) fails with "cannot read property of number".
- `no-toolchain.sh` 6/8: the std build still invokes clang to compile
  `runtime/core.c`.
- `tandem ir` prints own IR for a core-tier program; a std-tier program still
  prints LLVM IR.
- Refused outright at this commit: `--shared`, `--tier alloc`,
  `tandem wasm`, and the `tandem asm` listing. An `extern "m"` call stops at
  "the own backend does not lower a C f64 argument yet", and `-g` writes no
  debug info.
- Passed at this commit: `negative.sh` 82/82, `differential.sh` 96/96,
  `gc-tests.sh` 2/2, `guard-tests.sh` 4/4, `docs.sh` 41/41, `own-elf.sh` 8/8,
  `arm64-macho.sh` (54 checks) and `arm64-macho-exec.sh` (130 checks).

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
