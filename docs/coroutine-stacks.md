# Coroutine stacks: sizes and reuse

Status: **design note only.** The stackful model stays.

## What exists

Every coroutine owns a stack: 8 MB for the main program, 256 KB for each
generator/async coroutine, with a stack pool that never shrinks
(`runtime/coro.c`). `yield` and `await` are calls into the runtime, not
compiler-generated state machines.

## Costs

- Address space is cheap but not free: one coroutine per connection at
  256 KB reserves a lot of virtual memory at high counts.
- The pool never shrinks, so a burst leaves the address space high.
- A deep recursion inside a coroutine hits a smaller stack than the main
  program.

## Option A: measure, then tune

Instrument high-water marks per stack (paint the unused region, check it on
reuse) and choose the default from real workloads.

Trade-off: no semantic change; may show 256 KB is generous or tight.

## Option B: growable stacks

Detect a guard-page hit and grow (copy the stack to a larger mapping). Needs a
signal handler or an explicit stack check in generated prologues.

Trade-off: keeps high counts cheap while allowing deep recursion, at the cost
of a fault path and copying.

## Option C: shrink the pool

Free stacks idle for a while, keeping a small free list.

Trade-off: returns address space after bursts; adds bookkeeping, no downside
beyond a later re-allocation.

## Option D: per-purpose sizes

Give HTTP connections a smaller default than user generators, or let the
runtime choose by the coroutine's kind.

Trade-off: simple and effective if measurements show connections use little
stack.

## Proposal

A first, then C and D (both small). B only if a real program can overflow a
coroutine stack. Keep the stackful model: it is why `yield`/`await` are single
calls.
