# Tests

Five suites, one per kind of question. `make test` runs the first three; the
last three have their own targets because they answer narrower questions and
are slower or noisier.

| suite | runner | what it proves |
| --- | --- | --- |
| cases | `tests/run.sh` | programs do what they say |
| tooling | `tests/tooling.sh` | `tandem fmt`, `lint`, `check`, `repl`, `pkg` |
| guard | `tests/guard-tests.sh` | the stack-overflow guard's C paths |
| negative | `tests/negative.sh` | the compiler **refuses** bad programs, at compile time |
| differential | `tests/differential.sh` | Tandem and a reference language agree, or differ on the record |
| leaks | `tests/leaks.sh` | a bounded amount of allocation does not grow `live` |
| pool | `tests/pool-tests.sh` | the worker pool's C interface (`make test-pool`) |

## Numbering

Case files are numbered from 001 up. Numbers are allocated **per suite**: the
number orders the files inside its own directory and identifies the case in the
runner's output. Two files in different directories may share a number, so a
case is named by its suite and number together (`negative/900`, `cases/900`),
never by the number alone.

Blocks in use:

| block | owner |
| --- | --- |
| 001-899 | `tests/cases`, the functional suite |
| 900-899 | `tests/cases`, later additions (the collector stress cases start at 900) |
| 900-919 | `tests/negative` |
| 920-939 | `tests/differential` |
| 940-959 | `tests/leaks` |

A new suite takes the next free block above the ones in use and adds its row
here. Within a suite, take the next free number at the end; do not renumber.

## The documented case count

`tests/cases` holds one `.tdm` file per case, and the total is written in one
place -- the evidence bullet in MANIFESTO.md -- inside a marker a machine
rewrites:

```
<!--case-count-->420<!--/case-count-->
```

`./tests/tooling.sh --check-case-count` compares the marker with the tree and
fails when it disagrees, on any branch; `--write-case-count` rewrites it from
the tree and changes nothing else. It used to be five places across README.md
and MANIFESTO.md, and copies of a directory listing drifted from each other as
well as from the tree after every second case-adding merge. One place can only
drift from the tree, and the writer closes that.

The check cannot see a merge. Two pull requests can each be consistent with
their own tree and disagree once both land, because the second one's count was
written before the first one's cases arrived. So a case-adding pull request
recounts after it merges `main` in — the writer takes a second to run and is the
whole fix — and a branch that merges a base with new cases in it recounts again
before it is ready.

**Recount in the same commit as the merge, before pushing.** The merge is
already a reviewable unit that carries the cases; a count in a commit of its own
costs another run and another wait for one changed number.

## Host ids

`runtime/hostmethods.h` is the single list of host method ids and host tags, and
`tests/hostids.txt` is the manifest of every `(name, id)` pair it holds. The `ids`
tooling check compiles `tests/hostids.c` and compares `--print` against that file,
so **adding an id means appending its line to the manifest in the same commit**,
and changing an existing line means renumbering something another thread's code
may already depend on. Ids are first-come: take the next free number at the end of
your family's block and leave the rest alone.

The `family-merge` check exists for the other half of the same file. A namespace
PR appends a family, a feature PR appends a method, and in C both have to name
something in a shared list — so the check runs the merge (`git merge-file` on two
throwaway copies) and requires it clean, with a negative control proving that two
new families appending at the same tail still conflict. If a change makes that
first merge conflict, the check fails rather than the next pair of PRs.

## Directives

`tests/run.sh`:

    //! expect: <regex>    the program must fail and stderr must match
    //! stdout: <regex>    stdout must match
    //! env: NAME=value    extra environment ($ROOT expands to the repo root)
    //! timeout: <secs>    watchdog limit for this case, if it needs longer

Each case program runs in its own session under a watchdog, and is killed by
process group rather than by pid, so a case that hangs or forks cannot outlive
the run: a hang is `exit status 124` and a `FAIL` line, not a suite that never
finishes. `TANDEM_TEST_TIMEOUT` sets the limit (60 s by default), and a case
that is slow by design raises it for itself with `//! timeout:`. `TANDEM_TEST_JOBS`
sets the parallelism (8 by default), which drops to one, with a line saying so,
when `/tmp/capy-ci-active` exists because another project's CI is on the same
machine.

`tests/negative.sh` adds the two directives that make a negative case mean
something:

    //! names: <text>     the matching diagnostic line must contain this
    //! line: <n>         the diagnostic must be reported at line n

and requires a positive twin, `<case>.ok.tdm`, which must compile and exit 0.

`tests/differential.sh` compares a case's stdout against `<case>.js` (node) or
`<case>.py` (python3); a disagreement has to be recorded in
`<case>.divergence`, in the format the runner documents at the top.

`tests/leaks.sh` cases assert on `memory.stats()` themselves and need no
directive beyond an optional `//! stdout:`.

## Why negative cases are separate

`tests/run.sh` accepts *either* a build failure or a runtime failure for an
`//! expect:` case. That is the right rule for the functional suite, which cares
that the program does not produce wrong answers. It is the wrong rule for a
type-checker test: a check that moves from the analyzer into the interpreter
still fails the program, still prints a similar message, and still passes. The
negative suite asserts what the functional suite cannot — that the program never
compiles, that no binary is produced, that the message names the thing that is
wrong, and that the corrected program is accepted.
