# Dynamic dispatch and devirtualisation

Status: **design note only.** The current dispatch is unchanged.

## What exists

- A method call is direct when no class in the program overrides the method
  (devirtualisation), otherwise dispatched on the instance's real class.
- Dynamic method calls use a one-entry inline cache per call site: last class
  and resolved method, then a direct code-pointer call on a match
  (`compiler/irgen.c`).
- Member reads on `any`/interface-typed values are full runtime calls, and
  class resolution is a hash plus a name compare (`runtime/objects.c`).
- Function values are heap closures in mutable cells, so a module-level
  function referenced from a function reloads its own closure on every
  recursive call (B.2).

## Option A: shape / hidden-class caches for member reads

Give each object a shape (field-name layout) and cache `(shape, name) ->
field index` at the access site.

Trade-off: dynamic field reads become a shape compare plus an index load
instead of a hash lookup. Needs a shape identity per object and invalidation
when a shape changes (adding a key). Objects here are maps, so shapes could be
interned map layouts.

## Option B: polymorphic inline caches

Allow a call site to cache two or four `(class, method)` pairs instead of one.

Trade-off: helps call sites that alternate between a few classes, which the
current one-entry cache misses every time. Costs a small per-site table and a
linear compare.

## Option C: devirtualise from proven receiver types

The analysis already knows a receiver's static type in many places. When it is
exactly one class (or a final class), emit a direct call even if other classes
override the method elsewhere.

Trade-off: pure win where the proof holds, but needs the analysis to propagate
receiver types through locals, fields and returns (the fixpoint is there; the
precision is not).

## Option D: closure cells for module functions

Keep module-level functions in immutable globals rather than mutable cells, so
a recursive self-reference is a constant (`compiler/analyze.c`, `irgen.c`).

Trade-off: unlocks inlining/devirtualisation of self-recursive functions; the
mutable cell exists so nested classes and later bindings can replace the value.
A `const` function binding has no such need.

## Proposal

Do D and C first: they remove dynamic work without adding runtime machinery.
Then B (small) and A (larger, needs shape identity). Measure each with
`make bench`.
