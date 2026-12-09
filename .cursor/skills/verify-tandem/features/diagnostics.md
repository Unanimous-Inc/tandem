# Diagnostics

The compiler reports errors with `file:line:col: message` and exits non-zero;
an uncaught run-time exception prints `Uncaught exception: ...` and exits 1.

## Sub-features

- Parse errors: recovered per top-level statement, so one file reports all
  of its syntax errors.
- Analysis errors: undefined names, wrong types, arity, access, generics.
- Run-time panics: type errors, bounds, use after free, double free.

## How to get to it (user POV)

Write a broken program and run it: the message names the file, line and
column.

## Driving it with the tandem CLI

```sh
mkdir -p /tmp/verify-tandem-diag
printf 'const x: number = "nope";\n' > /tmp/verify-tandem-diag/bad.tdm
bin/tandem run /tmp/verify-tandem-diag/bad.tdm; echo "exit=$?"
# expect: ...bad.tdm:1:20: Type error ... and exit=1

printf 'fn boom(): void { throw "kaput"; }\nboom();\n' > /tmp/verify-tandem-diag/boom.tdm
bin/tandem run /tmp/verify-tandem-diag/boom.tdm; echo "exit=$?"
# expect: Uncaught exception: 'kaput' and exit=1
```

## Gotchas

- The exact wording is part of the UX but changes over time; assert on the
  file:line and the category of the message, and prefer `tests/run.sh`'s
  regex convention (`//! expect:`) for exact matching.
- A program can print output before panicking; judge the exit code, not just
  stdout.
