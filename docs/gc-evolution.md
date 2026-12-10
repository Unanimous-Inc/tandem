# Evolving the garbage collector

Status: **design note only.** The conservative mark-and-sweep collector stays
the default.

## What exists

Allocations come from an arena of blocks; freed blocks are reused. Roots are
the generated module's globals, the C stacks of the program and of every
coroutine, and the runtime's own registered root ranges/functions
(`runtime/core.c`). Marking is iterative over marked blocks and saved
coroutine stacks. It never frees a live object and may keep a dead one a stale
word still points to. Default threshold 32 MB, `TANDEM_GC_STRESS` and
`TANDEM_GC_OFF` for testing.

## Costs

- Every collection scans whole stacks word by word, even though most words are
  numbers.
- Non-moving means no compaction: fragmentation is possible and allocation is
  a linear free-list search.
- One collection strategy for every object, young or old.

## Option A: precise stack maps (opt-in)

Emit, alongside each function, a map of which stack slots and callee-saved
registers hold `Value`s at each call site. At a collection, walk suspended
coroutines with their maps instead of scanning words.

Trade-off: eliminates false retention and speeds up marking, but requires the
backend to track liveness across every call and to keep the maps in sync with
LLVM. A safe rollout: keep conservative scanning as the default, enable maps
only for functions that have them, and verify with `TANDEM_GC_STRESS=1`.

## Option B: generational collection

Split the arena into young and old; collect the young set often (most garbage
dies young) and promote survivors. Needs a write barrier on stores into old
objects.

Trade-off: much shorter pauses and less work in allocation-heavy programs, but
the write barrier costs on every field store and the collector gets more
complex. It composes with A (precise maps make nursery scanning cheap).

## Option C: compacting / moving collection

A moving collector removes fragmentation but needs precise roots (A) and
pinned objects for anything handed to C (buffers, TLS, the pool). `memory.alloc`
buffers are already outside the GC.

Trade-off: best memory behavior, highest risk: every raw pointer held across a
collection site must be described.

## Option D: tuning only

Measure first: collection pauses, live-set growth, and allocation rate with
`memory.liveBytes()` and the benchmark suite. Raise the threshold adaptively
from the live set (already done) and shrink the free list with size classes.

Trade-off: small, safe, possibly most of the practical win.

## Proposal

Start with D and measurements, then A behind an opt-in flag, then B if the
numbers justify the write barrier. C is a last resort. The current collector
remains the default and the fallback in all cases.
