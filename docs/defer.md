# defer

`defer` registers a statement to run when the enclosing block exits. It is
the scope-local cousin of `finally`, for cleanup that must happen on every way
out of a block.

```tandem
fn read(path: string): string {
  const buf = memory.alloc(4096);
  defer memory.free(buf);
  return memory.readString(buf, 0, 16);
}
```

Both forms are accepted: `defer { ... }` for a block, and `defer expr;` for a
single expression. The statement runs at the end of the block that directly
contains it, not at function exit.

## Ordering

Deferred statements run in reverse order of registration (last in, first out),
exactly like nested `finally` blocks:

```tandem
defer println("first");
defer println("second");
// prints: second, first
```

A `defer` runs only if its statement was reached. A `defer` after a `return`,
`break`, `continue` or `throw` is unreachable, and a `defer` inside a branch
that was not taken does not run. Because the block is the scope, a `defer`
inside a loop body runs at the end of each iteration, and a `defer` in an
`if` branch runs when that branch's block exits.

## Exit paths

The deferred statements run on every exit from the block:

- normal fall-through at the end of the block,
- `return` (the return value is computed first, then the defers run, then the
  value is returned),
- `break` and `continue` that leave the block,
- error/exception unwinding, including an exception raised by a call and an
  explicit `throw`.

Interaction with `try`/`finally` follows the same rules as nested
`finally` blocks: the innermost scope runs first, a defer inside a `try` body
runs before a `catch` handles the exception, and a `return`, `throw`, `break`
or `continue` executed *inside* a deferred statement overrides the exit that
was in flight (the same override rule `finally` already has).

## Ownership analysis

`compiler/analyze.c` runs the flow-sensitive ownership pass after type
analysis. It treats a block's deferred statements as a stack applied at the
end of the block, in reverse order, against the state the block exits with:

- a buffer freed by a defer is *not* considered freed while the rest of the
  block still runs, so ordinary uses after the registration are not reported
  as use-after-free;
- at the end of the block the deferred bodies are replayed in reverse, so a
  use-after-free or double free inside them is reported against the real exit
  state;
- a defer in a conditional branch is only applied to that branch's state and
  then joined, so a buffer counts as freed afterwards only when every path
  freed it. This is the same conservative rule the pass already uses for
  loops and branches.

The run-time checks in `runtime/core.c` remain the backstop for everything the
pass cannot prove.

## Implementation

The parser produces an `N_DEFER` node. Code generation does not introduce a
new exit mechanism: when `emit_stmts` reaches a `defer`, it emits the rest of
the block as the protected region of a `try/finally` whose finalizer is the
deferred statement. Nested defers therefore become nested finally blocks and
inherit the existing handling of `return`, `break`, `continue` and exception
unwinding (`compiler/irgen.c`, `emit_try`). The ownership pass handles
`N_DEFER` directly, as described above, because it runs before code
generation.
