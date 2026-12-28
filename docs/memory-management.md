# Memory management: where Tandem stands, and the alternatives

Is Tandem's memory management the same as C's? No, and the difference is the
point of the design. C has no collector: `malloc` and `free` are entirely the
programmer's, and forgetting one or calling it twice is memory corruption. In
Tandem ordinary values — strings, arrays, objects, closures — are collected
automatically, and the one explicitly owned thing, a manual buffer, is checked
by the compiler where it can be and by the runtime where it cannot.

This page states what runs today, what a user actually hits when it goes wrong,
and what the alternatives would cost. The design note for changing the
collector is [`gc-evolution.md`](gc-evolution.md); the buffer ownership pass is
described in [`borrow-checking.md`](borrow-checking.md).

## The collector today

It lives in `runtime/core.c` and is a conservative, non-moving
mark-and-sweep collector.

- **Memory comes from an arena** of 64 MiB `mmap` chunks. Every allocation is a
  16-byte block header plus a payload rounded to eight bytes. Swept blocks go
  on size-segregated free lists (exact bins up to 1 KiB, power-of-two classes
  above) and are reused, so a program that allocates in a long loop stays flat
  rather than growing. Chunks are never returned to the system.
- **Roots are the generated module's globals**, the runtime's own registered
  root ranges and scan functions, the callee-saved registers saved with
  `setjmp`, and the C stack of the program and of every coroutine, scanned word
  by word. A word that looks like a pointer into the arena — tagged `Value` or
  an untagged interior address — keeps its block alive.
- **Marking is iterative** and skips payloads known to hold no pointer: string
  bytes and headers, a Map's index slots, and all-number arrays are marked but
  not walked.
- **Sweeping clears the mark of what is reachable and frees the rest.** It
  never frees a live object. It may keep a dead one alive: a stale word on the
  stack that still holds an address is indistinguishable from a real reference.
- **A collection is stop-the-world** and is triggered by allocation: when
  32 MiB has been allocated since the last collection; after a collection the
  next threshold is the larger of twice the live set and 32 MiB.
- `memory.collect()` forces a collection, `memory.liveBytes()` and
  `memory.stats()` report the heap and counters (`allocs bytes gcRuns gcFreed
  live peak blockLookups blockLookupScan`). `TANDEM_GC_OFF=1` disables the
  collector and `TANDEM_GC_STRESS=1` collects on every allocation; both are for
  tests.

## Manual buffers and what is checked

`memory.alloc(size)` returns a zeroed buffer from the system allocator, outside
the arena; `memory.free(buf)` releases it. Buffers are not collected and are not
counted in `memory.liveBytes()` or `memory.stats().live`. A freed header keeps
its state (24 bytes) so a later use is answered rather than corrupting memory.

```tandem
const buf = memory.alloc(64);
memory.writeString(buf, 0, "hello");
println(memory.readString(buf, 0, 5), memory.size(buf));
memory.free(buf);
```

Compile time (`compiler/analyze.c`) runs a flow-sensitive ownership and borrow
pass over buffers:

| Rule | Known at compile time |
| --- | --- |
| storing, passing to a Tandem function, or returning a buffer moves it | `Use after move: 'buf' has already been moved; remove the earlier move, or clone the value` |
| using or freeing a buffer after its owner was freed | `Use after free: 'buf' has already been freed; remove the earlier free, or use a different value` |
| freeing twice on a path the pass can prove | `Double free: 'buf' has already been freed; remove the second free` |
| reading or moving an owner while it is mutably borrowed | `Cannot use 'buf': it is mutably borrowed; finish the borrow before reading it` |
| freeing or moving an owner while any borrow is live | `Cannot free 'buf': it is borrowed; wait for the borrow to end first` |
| an exclusive borrow alongside another borrow | `Cannot borrow 'buf' mutably: it is already borrowed; release the existing borrow first` |

Branches join states per variable, loops are conservative, and `defer` bodies
are replayed at block exit. The pass is lexical: a borrow stored in a variable
lives to the end of its block, and one that escapes through a value the pass
does not track (an `any`, an array) is not followed.

```tandem-refused
const buf = memory.alloc(8);
memory.free(buf);
memory.read(buf, 0);
```

Whatever the compiler cannot prove is caught at run time by the buffer guards:
`Use after free: this buffer has already been freed`, `Double free: this buffer
has already been freed`, `Range error: buffer access is out of bounds`,
`Range error: invalid buffer size`, and `Range error: a byte is between 0 and
255`. Each diagnostic carries a file, line and column. For a compile-time error
that is the variable's use; for a runtime panic it is the statement that called
into the runtime — for the escaped-borrow case above, the read line.

## What a user actually hits

Measured on beasted at `main` 739b03f on 26 Dec 2026, with the compiler built
from this tree. The three costs of the conservative model show up as a pause, a
retention and a leak.

- **A pause.** Collecting a 16.2 MB live heap of 300,000 short strings took
  7.2–37.1 ms over three runs (a collection with an empty heap took 0.016 ms).
  The collector stops the program and its work grows with the number of live
  blocks, so the default 32 MiB threshold means a pause like that returns
  roughly every 32 MiB allocated.
- **A retention.** A function that builds a 4,000,000-character string and
  returns left the whole string alive through the next `memory.collect()`
  (4,010,880 bytes live after it) because the dead frame's stack slot still held
  its address. A second collection dropped live to 11,448 bytes. The object was
  dead after the call; one cycle of collection could not tell.
- **A leak.** Manual buffers are invisible to the collector and to the stats.
  Allocating and dropping 2,000 4 KiB buffers without `memory.free` — 8,192,000
  bytes — left `memory.stats().live` at 10,872 bytes and raised no error. This
  is the one place where Tandem behaves exactly like C: forgetting `free` is
  silent.

## What the alternatives would cost

- **Precise stack maps.** Emit, beside every function, which stack slots and
  registers hold a `Value` at each call site, and have the collector read that
  instead of scanning words. It removes conservative retention (a stale slot no
  longer pins a dead object) and makes marking cheaper. It does not remove the
  pause that a large live heap causes, because the live set is still walked.
  Cost: the compiler must describe liveness at every call and keep the maps in
  step with codegen; one wrong map frees a live object. A safe path is opt-in
  maps for functions that have them, checked under `TANDEM_GC_STRESS=1`.
- **A moving or generational collector.** Collect only the young set often, and
  promote what survives; or compact the heap to remove fragmentation. Cost: a
  generational collector needs a write barrier on every store into an old
  object, and a moving collector needs precise roots plus pinned objects for
  everything handed to C (FFI pointers, coroutine stacks, the worker pool).
  This is a real GC investigation, not a patch, and it is the only option that
  shortens the pause in proportion to how much is still live.
- **Explicit ownership: no collector.** Give every allocation an owner and
  free it deterministically, the C model. It has no pauses and predictable
  memory, but puts every lifetime decision back on the programmer, which is the
  model that prompted this note. Tandem already offers it as the deliberate
  escape hatch (`memory.alloc`), not as the default.

## Recommendation

Keep the conservative mark-and-sweep collector and the compile-time buffer
checks as the default; the model is not C's, and the manual path is there for
programs that need it. Do not adopt explicit ownership as the model and do not
start a moving or generational collector while the performance work is open:
the measured pause is real but needs a large live heap to appear, and the
cheaper change is precise stack maps behind a flag, which removes the retention
without rewriting the allocator. The one cheap improvement worth doing first is
making the silent leak visible: report manual buffers still live at exit (or in
`memory.stats()`), so a forgotten `free` becomes a sentence instead of lost
bytes.

## The wasm target

The same mark/sweep collector runs on wasm32. There is no `mmap`: the arena is
a series of 256 KiB `calloc` chunks, and the first collection threshold is
256 KiB. The stack scan walks the linear-memory stack of the running flow from
the current frame up to the top its start frame recorded, plus the saved range
of each suspended JSPI flow and the scheduler flow; the wasm runtime and the
generated program are compiled `-O0` so every live `Value` is in a
linear-memory stack slot rather than a wasm local, and the module is linked
with a 1 MiB stack. A chunk whose blocks are all freed by a sweep is detached
and reused by the next allocation (up to four spare chunks; extras are freed
back to the C allocator), so the arena stops mapping chunks at the peak live
set. In the `wasm-gc` tooling case a loop that builds 4000 strings
(1,549,064 bytes handed out) stays at about 10 KB live after 5 collections and
3,342,336 bytes of linear memory with 2 chunks mapped; a 40,000-string run
allocates 15.4 MB over 58 collections at the same 3,342,336 bytes. Linear
memory itself never shrinks in wasm, so the plateau is peak live rounded up to
chunks plus the stack. A browser with JSPI is still required; descriptor waits
and the worker pool still have no wasm equivalent.
