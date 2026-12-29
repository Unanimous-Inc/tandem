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

| suite | LLVM path | own backend | passed | failed | state |
| --- | --- | --- | ---: | ---: | --- |

## Capabilities

Every user-visible capability of the LLVM path has a row. Where a capability
has its own suite or cases, the counts are the cases run through the own
backend at the same commit.

| capability | LLVM path | own backend | cases | state |
| --- | --- | --- | ---: | --- |
