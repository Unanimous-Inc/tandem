# Coroutine stacks: sizes and reuse

Status: **design note only.** The stackful model stays.

## What exists

Every coroutine owns a stack: 8 MB for the main program, 256 KB for each
generator/async coroutine, with a stack pool that never shrinks
(`runtime/coro.c`). `yield` and `await` are calls into the runtime, not
compiler-generated state machines.

## What an error's stack contains

`Error.stack`, and every panic or failed assertion, is the error's text, then
the construction site as `<file>:<line>:<col>`, then one line per function in
flight:

```
AppError: below zero
  at /tmp/app.tdm:5:15
  at constructor (/tmp/app.tdm:5:15)
  at inner (/tmp/app.tdm:13:3)
  at outer (/tmp/app.tdm:18:3)
```

Each line names the function and the call site the *caller* was at, innermost
first, and the last frame is the coroutine that was running. Every named
function keeps a frame whether or not the program calls `assert`, so a trace is
available in any program.

The chain hangs off the running coroutine, not off the thread: each frame
lives in the function's own stack slot and the head is a field of the `Coro`,
so a suspended coroutine keeps exactly the frames it is inside and its trace
never names another coroutine's functions. Two coroutines suspended in the same
`await` therefore produce two separate traces.

A frame costs five words of the coroutine's stack, which is what a deep
recursion now pays per call; see `docs/benchmark-results.md` for the measured
cost.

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

## The wasm target

wasm32 has no way to swap the engine's call stack from C, so the wasm build
does not use the machine-stack switch above. Each coroutine there is a separate
promising wasm flow (WebAssembly JSPI). `coro.c`'s switch becomes two
suspending host imports — `tandem_wasm_switch(from, to)` and
`tandem_wasm_sleep(ms)` — and the host (`playground/wasi-shim.js`) keeps one
resolver per flow, resumes a target by resolving the flow it suspended on at
its previous switch, or starts a new coroutine through the exported
`tandem_wasm_coro_start`. The scheduler is flow 0; timers are driven by the
host event loop through the sleep import. Which switches, timers and promises
work is the same in both models; what differs is the runtime requirement (an
engine with JSPI) and the absence of descriptor waits and the worker pool,
which have no host equivalent in the wasm runtime.
