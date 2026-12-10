# Tagged values and unboxed representations

Status: **design note only.** The default value representation is unchanged.

## What exists

`Value` is a 64-bit NaN-boxed word: a double, an immediate (`false`, `true`,
`null`, `undefined`, host objects) or a tagged heap pointer (`runtime/tandem.h`).
Every Tandem function has one boxed ABI, `Value f(Value self, int argc, Value
a0..a5)`, and the compiler unboxes a value only inside a function, for an
uncaptured local whose static type is exactly `number` (`compiler/irgen.c`).

## The costs

- Boxed numbers pay a tag check and a representation change at every dynamic
  boundary, and LLVM cannot keep a value in a register across an indirect call.
- One ABI per function means no scalar replacement across calls: `fib` is
  `i64 @t_fn_1(...)`, not `double fib(double)`, so LLVM can neither propagate a
  double across the boundary nor inline a recursive function.
- Instance fields and array elements are always `Value` slots, even for
  `number[]` or a class whose fields are all numbers.

## Option A: keep NaN boxing, widen unboxing (recommended first step)

Opt-in, per function:

- Add a specialised entry point `double t_fn_N_num(double ...)` emitted next to
  the boxed one when every parameter and the return are statically `number`.
  Direct calls with numeric arguments choose it; the boxed entry stays for
  dynamic callers. This is B.1/B.3 without changing the ABI for everyone.
- Extend the unboxed local rule from "uncaptured local" to captured locals
  whose cell is only read as a number, and to module-level cells with a proven
  numeric type (B.7).
- Add an unboxed element layout for arrays whose element type is exactly
  `number` (a parallel `double[]` view), keeping the boxed array for any
  dynamic access (B.8).

Trade-off: more code paths in the backend and a larger IR, but no change to
the value model or the GC, and the boxed path remains the fallback.

## Option B: tagged 64-bit values with untag/mask on dereference

Keep 64-bit words but move from NaN boxing to explicit tag bits (low-bit
tagging for pointers, integers inline). This makes integer arithmetic exact and
cheap, at the cost of a mask on every dereference and a rewrite of every
`is_*`/`as_*` helper.

Trade-off: better for integer-heavy code, worse for the current double-centric
model, and a large, risky change for a runtime that already works. Only worth
it with measurements showing integer dominance.

## Option C: full unboxed aggregate layout

Give each class a layout chosen from its field types (all-number instances are
flat doubles). This is a bigger change than A and needs escape analysis before
it pays off (B.6).

## Proposal

Do A incrementally, measuring `make bench` after each step. B and C only if A's
numbers justify the risk. The default stays exactly as it is until a step
measures a win.
