# Compile and run

`bin/tandem run FILE.tdm` compiles a program with the full pipeline (tokens →
AST → analysis → LLVM IR → clang) and executes it, forwarding its exit code.

## Sub-features

- Single-file programs (`examples/01-hello.tdm`).
- Multi-module programs: `import` / `export` between `.tdm` files, resolved
  against the importing file's directory.
- Top-level `await`, coroutines and async functions (see `examples/`).
- Program arguments are not forwarded yet; the program runs with none.

## How to get to it (user POV)

From the repo root, after `make -j`: `bin/tandem run examples/01-hello.tdm`.

## Driving it with the tandem CLI

```sh
mkdir -p /tmp/verify-tandem-run
cp examples/01-hello.tdm /tmp/verify-tandem-run/
bin/tandem run /tmp/verify-tandem-run/01-hello.tdm
echo "exit=$?"
```

A passing drive prints the example's output and `exit=0`. For a multi-module
program, copy `examples/` (or write a main file plus a library file) and run
the entry file.

## Gotchas

- The entry file's directory is used to resolve imports, so running a copy
  from a scratch dir needs its imported files copied too.
- `run` compiles every time (there is no incremental cache for the program
  itself); the runtime object cache is content-addressed and shared.
- A program that panics at run time exits 1 with a message on stderr; that is
  a drive failure unless the feature under test is the failure itself.
