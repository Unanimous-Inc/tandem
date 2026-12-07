---
name: verify-tandem
description: Drive the Tandem compiler CLI (bin/tandem) to prove a language or runtime change end to end - compile and run a program, build a native binary, inspect generated IR, and check diagnostics. Use when verifying a Tandem change before handing it back.
---

# Verify Tandem

Tandem is a TypeScript-flavoured language that compiles to native code. The
compiler is written in C, emits LLVM IR, and `clang` links it with a C runtime.
The user surface is the `bin/tandem` CLI and the programs it runs
(`run`, `build`, `ir`, `asm`).

## Launch

From the repo root:

```sh
make -j
```

Ready when `bin/tandem run examples/01-hello.tdm` prints
`Hello, Tandem!` and exits 0. Building needs `cc`/`make` for the compiler and
`clang` for generated code; if `make` fails on a missing clang, stop and
report it. There is no server to keep alive: every drive is a fresh
`bin/tandem` process, so two verifications can run side by side (the runtime
object cache under `$XDG_CACHE_HOME/tandem` is content-addressed and safe to
share).

## Doctor

One read-only check that the instance is worth driving:

```sh
ls -l bin/tandem && bin/tandem run examples/01-hello.tdm
```

If the binary is missing or stale relative to the sources, run `make -j`
again. If the example fails, the checkout is not in a drivable state: report
the failure instead of writing a proof against it.

## Drive

The harness is the CLI itself plus the repo's own test runner:

| Want | Command |
|---|---|
| Run a program | `bin/tandem run <file.tdm>` |
| Build a native binary | `bin/tandem build <file.tdm> -o <out>` then `<out>` |
| Inspect IR / asm | `bin/tandem ir <file.tdm>` / `bin/tandem asm <file.tdm>` |
| Whole suite | `make test` (each case in `tests/cases/` is a program) |
| Demos | `bin/tandem run demos/spinning-car.tdm` (a TUI; it animates until interrupted) |

Use a scratch directory per run for generated files:
`mkdir -p /tmp/verify-tandem-$$` and write programs there.

## Evidence

Capture, into `evidence/` next to this skill (it survives cleanup):

- the program you drove (copy the `.tdm` file),
- stdout/stderr and the exit code (`... 2>&1 | tee evidence/run.txt; echo "exit=$?"`),
- for a build, the fact that the produced binary ran (`<out> | tee -a evidence/run.txt`),
- for a diagnostics check, the compiler's message and its non-zero exit.

Proof standards: drive the real CLI on a real program, not a unit-test hook.
Capture the action and the resulting state, and verify side effects (the
binary exists and runs, the IR contains the expected function) alongside the
visible output. Keep every failing case's transcript too: a proof that only
records passes proves nothing about failure modes.

## Cleanup

Remove only what the run created: the scratch directory
(`rm -rf /tmp/verify-tandem-$$`) and any binary built into it. Never kill
processes by name; a demo run is finished by interrupting the process you
started. Cleanup never removes `evidence/`.

## Helpers

No helper scripts ship with this skill: the commands above are the harness.
