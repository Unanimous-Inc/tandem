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

At `2fb8006c` (29 December 2026), 4 of 8 suites are green and 0 of 18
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
it — when any count differs from that tally.

## Suites through `tests/own-suite.sh`

These are the eight suites the own-suite runner knows. `PASS` means the suite
exited zero with no failing case; a row is green only on that condition.

Counts recorded at commit `2fb8006c0678340c78bd6683153ff9e40ba6e705feec8b7987c93f697843b96d`
(main, 29 December 2026), from a run on `beasted`:

```
TANDEM_CC=/usr/bin/clang-23 TANDEM_TEST_JOBS=2 bash tests/own-suite.sh --out /tmp/own-suite.md
```

| suite | LLVM path | own backend | passed | failed | state |
| --- | --- | --- | ---: | ---: | --- |
| run.sh | PASS | FAIL | 795 | 343 | open |
| negative.sh | PASS | PASS | 81 | 0 | green |
| differential.sh | PASS | FAIL | 91 | 5 | open |
| cabi.sh | PASS | FAIL | 0 | 1 | open |
| no-std.sh | PASS | FAIL | 11 | 6 | open |
| gc-tests.sh | PASS | PASS | 2 | 0 | green |
| guard-tests.sh | PASS | PASS | 4 | 0 | green |
| docs.sh | PASS | PASS | 39 | 0 | green |

## Capabilities

Every user-visible capability of the LLVM path has a row. Where a capability
has its own suite or cases, the counts are the cases run through the own
backend at the same commit.

| capability | LLVM path | own backend | cases | state |
| --- | --- | --- | ---: | --- |
| core tier (`--no-std`, `#![no_std]`) | PASS | FAIL | 11/17 | open |
| alloc tier (`--tier alloc`) | PASS | FAIL | — | open |
| std tier and full std library | PASS | FAIL | 795/1138 | open |
| `--shared` loadable libraries (`tests/plugins.sh`) | PASS | FAIL | — | open |
| `--c-shared` C-ABI modules (`tests/cabi.sh`) | PASS | FAIL | 0/1 | open |
| C-ABI import (`extern`, `extern module`) | PASS | FAIL | 5/8 | open |
| C-ABI export (plain C functions and manifest) | PASS | FAIL | 0/1 | open |
| exceptions (`try`, `catch`, `finally`, `defer`, `throw`) | PASS | FAIL | 16/26 | open |
| coroutines (`async`/`await`, generator stacks) | PASS | FAIL | 19/23 | open |
| closures and captures | PASS | FAIL | 7/12 | open |
| regex | PASS | FAIL | 27/30 | open |
| classes (methods, inheritance, statics) | PASS | FAIL | 24/27 | open |
| generators (`yield`) | PASS | FAIL | 4/6 | open |
| own IR for every construct (`tandem ir`) | PASS | FAIL | — | open |
| same program semantics (`tests/differential.sh`) | PASS | FAIL | 91/96 | open |
| debug info (`-g`) | PASS | FAIL | 0/1 | open |
| wasm target (`tandem wasm`) | PASS | FAIL | — | open |
| assembly listing (`tandem asm`) | PASS | FAIL | — | open |

The case sets for the construct rows are the `tests/cases` files that name the
construct (`regex`, `class`, `closure`/`capture`, `coroutine`/`async`/`await`,
`generator`/`yield`, `exception`/`throw`/`try`/`catch`/`finally`/`defer`) plus
the `extern`/`extern module` files for C-ABI import; the no-std, cabi,
differential and plugin rows are their suites. Where a capability has no case
count the refusal or probe is named below.

## Where the gaps are at `2fb8006c`

The buckets the lowering lanes close, from the same run's grouped failures:

- `run.sh` 795/1138: expression not lowered (80), `exit status 139` under the
  own backend (27), 60 s watchdog timeouts (28), `cannot capture 'recv'` (23),
  `Assertion failed` (18), statement not lowered (8), and 7 cases that expect
  an error where the own build succeeded.
- `differential.sh` 91/96: five disagreements — `charCodeAt` statics, timer
  arguments, variadic print arguments, and two cases that exited 139.
- `no-std.sh` 11/17: the alloc tier is refused, the core binary still carries
  `tandem_gc_maps_begin`, and the alloc-tier cases are refused with "the own
  backend supports the core and std tiers".
- `cabi.sh` 0/1: `--c-shared` is not supported yet.
- `tandem ir` prints own IR for a core-tier program; a std-tier program still
  prints LLVM IR.
- Refused outright at this commit: `--shared`, `--c-shared`, `--tier alloc`,
  `tandem wasm`, and the `tandem asm` listing. `extern "m" fn cos` is not
  resolvable through the own backend, and `-g` produced no debug info in case
  239.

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

Run the guard with `bash tests/tooling.sh own-parity`; compare a fresh tally
with `bash tests/own-parity-check.sh --tally <file>`.
