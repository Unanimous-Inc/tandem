# Tandem in the browser: WebAssembly target and playground

This is the design note for the wasm32 build of Tandem and the playground that
runs a Tandem program in a page. It records what v1 covers, what it refuses,
which target it uses, and why the compile step is hosted rather than running
inside the browser.

## Scope of v1

**Runs in the browser**

- numbers (`+`, `-`, `*`, `/`, `%`, comparisons, `Math`)
- strings (indexing, `length`, slicing, concatenation, methods)
- arrays, maps, sets, objects
- classes, fields, methods, `new`
- functions, closures, recursion
- errors (`throw`, `try`/`catch`, typed runtime errors)
- `TOON.stringify` / `TOON.parse` (pure C over the value model, built into
  the wasm runtime with no extra deps)
- generators (`fn*`, `yield`, `yield*`, `for ... of`), `async fn`, `await`,
  promises (`delay`, `Promise.all/allSettled/race/any`), and timers
- `print` / `println` to the page's output pane

**Not in v1**

- sockets and streaming request bodies; the fetch bridge covers GET/POST/request with a chunked response reader (see below)
- files and directories
- processes (`spawn`, `exec`, arguments beyond `argv[0]`)
- OS threads and the worker pool
- signals and the stack-overflow guard
- `dlopen` and FFI
- sqlite, image, tui, crypto and compression formats
- descriptor waits (`tandem_wait_fd_ms`) and the worker pool: the wasm event
  loop has timers only, no sockets and no worker threads

A program that reaches for one of those keeps running until the call arrives;
the stub raises a Tandem error whose message says the subsystem is not
available in the wasm build. Nothing silently returns a fake value.

**What replaces the missing OS surfaces**

| native surface | wasm v1 |
| --- | --- |
| stdout/stderr | WASI `fd_write` (the page's output pane) |
| `clock`, `Date` | WASI `clock_time_get` |
| `Math.random` seed, `randomBytes` | WASI `random_get` |
| files | none in v1; a virtual in-memory filesystem is the planned replacement |
| network | a host fetch bridge (`http.get`/`http.post`/`http.request`) with response streaming via `onChunk`, see below; no sockets or WebSocket |
| threads | single-threaded only; no `wasm32-wasip1-threads` |
| coroutine stacks | JSPI (WebAssembly JavaScript Promise Integration): each coroutine is a separate promising wasm flow switched through two suspending host imports |
| timers / event loop | the page host sleeps on its own `setTimeout` and wakes the scheduler |

## Tiers on wasm

The wasm target honours the no-std tiers. A core module (`#![no_std]` or
`--tier core`) is the program's own core IR retargeted to wasm32, linked
without runtime objects, the arena, `-lm` or `-lwasi-emulated-mman`; the
sysroot only supplies the WASI `_start` shim, so the module imports no
`tandem` host functions. An alloc module links the alloc wasm runtime subset
with `TANDEM_ALLOC_TIER` and `--gc-sections`, while a std module links the full
ported runtime. The runtime object cache is keyed by tier so an alloc build
never reuses a std object.

## Target: wasm32-wasip1

The target is **WASI preview 1** (`wasm32-wasip1`), not bare
`wasm32-unknown-unknown` and not wasm64.

- The runtime is C that expects libc (`malloc`, `stdio`, `math`, `setjmp`).
  WASI preview 1 ships a complete libc sysroot (wasi-sysroot 35), so the
  language core compiles with small portability changes instead of a
  hand-written libc.
- Preview 1 is the most widely supported WASI version: Node's `node:wasi`
  runs it directly, and a browser needs only a small JS import object (the
  playground's `wasi-shim.js` implements `fd_write`, `proc_exit`,
  `clock_time_get`, `random_get`, `args_*`, `environ_*` and a few `fd_*` calls).
- Bare `wasm32-unknown-unknown` has no libc, which would mean reimplementing
  allocator, printf and the math library for the runtime first.
- wasm64 would keep 64-bit pointers and avoid the 32-bit portability edits,
  but there is no wasi-sysroot for it and engine support is thinner. v1 keeps
  the documented fixed object offsets of `runtime/layout.h` on wasm32 and pays
  for it with a few small runtime changes.

Known differences from the native target:

- pointers are 4 bytes (`Fn.code` keeps an 8-byte slot so generated code's
  fixed offset for `Fn.cells` at 40 still holds); the IR generator emits `i32`
  for runtime parameters the C prototype types `size_t`
- no `mmap` (the arena uses `calloc`, which is what WASI's emulated mman does)
- the conservative GC runs: mark/sweep scans the linear-memory stack of the
  running flow between the current frame and the top its start frame recorded,
  and scans a suspended flow between the address it switched at and that top.
  The runtime and generated program are compiled `-O0` so every live Value
  sits in a stack slot in linear memory instead of a wasm local the scan
  cannot see; for the same reason a module gets a 1 MiB stack. The arena
  grows in 1 MiB `calloc` chunks (no `mmap`), and the collection threshold
  starts at 256 KiB. A sweep that leaves a chunk with no live payload
  detaches it: the next bump allocation reuses that chunk, and only four
  spare chunks are kept (extras go back to the C allocator). Measured on the
  GC tooling case (4000 strings): 1,549,064 bytes allocated, 5 collections,
  live and peak about 10 KB (9,960–10,072 bytes across runs), linear memory 3,342,336 bytes with 2 chunks
  mapped (before this change, 1 MiB chunks without recycle gave 3,932,160
  bytes); a 40,000-string run allocates 15,373,928 bytes over 58 collections
  with the same 3,342,336 bytes of linear memory. `memory.stats()` exposes
  `wasmBytes`, `wasmChunks` (chunks ever mapped) and `wasmReleased` on wasm.
  The limit is honest: wasm linear memory never shrinks, so the plateau is
  the peak live set rounded up to 256 KiB chunks plus the 1 MiB module stack;
  the allocator reuses chunks and cannot return pages to the engine. A live
  `Value` held only in a wasm local across an allocation inside imported leaf
  code outside this build's `-O0` runtime would also be invisible.
- memory is capped at 4 GiB; strings still cap at 1 GiB by the capacity word

## Probe: can the compiler itself build for wasm32?

The compiler is a C program, and a wasm build of it would still have to turn
Tandem into a runnable module. Its pipeline is:

```
source -> tokens -> AST -> analysis -> LLVM IR -> clang (compile + link)
```

`compiler/build.c` forks and executes `clang` (and a linker), reads
`/proc/self/exe` to find its runtime directory, and relies on `fork`/`execvp`/
`mkdtemp`/`pipe`. A wasm32 build of the compiler would need:

- a virtual filesystem (no `/proc/self/exe`, no `fork`/`exec`) and a way to
  invoke the next stage without processes; and
- **clang and LLVM themselves compiled to wasm** (tens of megabytes plus the
  wasi-sysroot), because the backend is what turns IR into wasm bytes.

That is possible in principle (the wasm-clang / wasi-sdk route), but it is
weeks of work, ships a very large page, and the browser module would be
running a compiler that compiles to the same target it is running on.

## Two architectures and the pick

**A. Compiler in the browser.** Build the compiler for wasm32, bundle clang
for wasm32 and a sysroot into the page, emit IR, compile it to a wasm module
inside the page, then instantiate it.
Cost: compiler process APIs and filesystem have to be virtualised; clang+LLVM
payload is tens of MB; long first-load and slow compile in the page; every
compiler test would need a wasm build. Benefit: a static page with no server.

**B. Hosted compile endpoint (chosen for the standalone `playground/`).** The page POSTs the Tandem source to a
small Node server (`playground/server.mjs`). The server runs the ordinary
native compiler with a new target, `tandem wasm file.tdm -o program.wasm`:
it emits the same LLVM IR as the native build, retargets the triple to
`wasm32-unknown-wasip1`, compiles it with clang and links the wasm runtime
subset. The page receives the wasm bytes and runs them in the browser with a
small WASI preview 1 JS shim.

Cost: the playground needs a server process that has clang and the wasi
sysroot, and the source is sent to it; the endpoint should be rate-limited and
run untrusted code at its own risk (parsing and compilation only, never running
the program server-side). Benefit: it ships now with one new compiler command
and a runtime port; the browser side is a few hundred lines with no LLVM; the
compiled module is the same artifact a future client-side compiler would
produce, so architecture A can replace the endpoint without touching the page
or the wasm ABI.

## Coroutines and async on wasm

Wasm32 cannot swap the engine's call stack from C, so `runtime/coro.c` has a
second switch path for wasm. A coroutine is a separate promising wasm flow.
The C switch point calls the suspending import `tandem_wasm_switch(from, to)`;
the host (`playground/wasi-shim.js`) keeps one resolver per flow, resumes the
target by resolving a flow suspended at an earlier switch, or starts a new
coroutine through the exported `tandem_wasm_coro_start`. The scheduler flow is
key 0, and timers are driven by the host event loop through a second suspending
import `tandem_wasm_sleep(ms)`: when nothing is runnable the scheduler asks the
page to wait out the next deadline, then fires due timers. This is the same
libc-free event loop the native runtime uses, with the delay handed to JS.

What still cannot work and why: descriptor waits and the worker pool have no
host equivalent in v1 (no sockets, no threads); a browser without JSPI cannot
run the module at all because every Tandem program starts inside a coroutine,
and the shim refuses with a plain message naming JSPI. The GC runs in wasm
(see the known differences above); Node 26 and
Chrome with JSPI enabled run the playground; Firefox and Safari have not
shipped JSPI yet.

## Running a benchmark or a program with arguments

`run-wasm.mjs` forwards extra command-line arguments to the program (the
shim's WASI `args_get`), and the wasm `os` object provides `os.hrtime` and
`os.getenv` so the benchmark programs can time themselves. The four-row wasm
measurement (wall time and whole-node instruction counts beside native) is in
`docs/benchmark-results.md`; reproduce the median times with
`benchmarks/bench-wasm.sh`.

## The fetch bridge

`http.get`, `http.post` and `http.request` work on wasm through one
suspending host import, `tandem_wasm_fetch(method, url, body)`. The shim
(`playground/wasi-shim.js`) calls the host's `fetch`, awaits it (JSPI suspends
the Tandem coroutine while it is in flight), copies the result into linear
memory with the runtime's exported `tandem_wasm_fetch_alloc`, and the runtime
returns `{ status, statusText, headers: {}, body }`. Relative URLs resolve
against the page origin; the playground server serves `GET /hello` and
`POST /echo` for the example and tooling case. A transport failure or a host
error comes back as an error string and is raised in Tandem as a catchable
`Error` (`fetch: ...`) rather than hanging. **Streaming responses.** Pass `{ onChunk: fn }` in the options argument of
`http.get`/`http.post`/`http.request` and the body is read a chunk at a time:
the bridge opens the response (`tandem_wasm_fetch_open`), then pulls each piece
through the suspending `tandem_wasm_fetch_next`, decodes UTF-8 across chunk
boundaries in the host, and calls `onChunk(chunk)` as each piece arrives. The
returned response has `{ status, statusText, headers: {}, body: "", streamed:
true, chunks: n }`; `body` is empty because nothing is buffered. The chunk
boundary is whatever the host's fetch reader yields, not a fixed size, so a
consumer must concatenate the pieces itself; the callback runs synchronously
between reads, and throwing from it stops the stream and cancels the reader
(`tandem_wasm_fetch_close`). The example `/stream` route serves about 128 KiB
in 8 pieces; the tooling case checks the pieces total the body length, and a
connection failure raises a catchable `Error("fetch: ...")` before any chunk.

The bridge does not cover request
bodies as streams, request or response headers, binary bodies beyond UTF-8
strings, sockets, WebSocket, DNS, or any Tandem-side server
(`http.listen`/`serve` still report the wasm-unsupported error); there are no
worker threads on wasm.

## How the pieces fit

```
playground/index.html          editor + output pane, calls /compile, instantiates wasm
playground/wasi-shim.js        wasi_snapshot_preview1 imports for the browser
playground/server.mjs          serves the page, runs `tandem wasm` on POST /compile
playground/examples/*.tdm      starter programs (language core, TOON, async, memory and fetch/stream)
compiler/build.c               build_wasm(): retarget IR, compile runtime subset, link
runtime/wasm.c                 program entry point + stubs for absent subsystems
runtime/core.c, tandem.h ...   wasm32 portability edits
```

The std runtime subset linked into a wasm module is `core.c`, `builtins.c`,
`objects.c`, `regex.c`, `unicode.c`, `path.c`, `guard.c` (no-op on wasm),
`toon.c`, `coro.c` and `wasm.c`. Every host object `builtins.c` dispatches to must either
be in that list or have a stub in `wasm.c`; `tests/tooling.sh` checks the list
against the dispatch table so a newly added host cannot break the wasm link.

## Building and running the playground

Requirements: clang 23 with the wasm32 target and `wasm-ld`, plus a
wasi-sysroot 35 and the compiler-rt builtins for `wasm32-unknown-wasip1`.

```sh
# 1. wasi-sysroot 35 and compiler-rt builtins (once)
mkdir -p ~/.local/opt/wasi && cd ~/.local/opt/wasi
curl -LO https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-35/wasi-sysroot-35.0+m.tar.gz
tar xzf wasi-sysroot-35.0+m.tar.gz
curl -LO https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-35/libclang_rt-35.0+m.tar.gz
tar xzf libclang_rt-35.0+m.tar.gz
# Make a clang resource dir that carries the wasm builtins next to the host ones.
cp -r "$(clang-23 -print-resource-dir)" clang-res
mkdir -p clang-res/lib/wasm32-unknown-wasip1
cp libclang_rt-35.0+m/wasm32-unknown-wasip1/libclang_rt.builtins.a clang-res/lib/wasm32-unknown-wasip1/

# 2. the compiler
make -j2 CC=clang-23

# 3. one wasm module
export TANDEM_WASI_SYSROOT=$HOME/.local/opt/wasi/wasi-sysroot-35.0+m
export TANDEM_WASI_RESOURCE_DIR=$HOME/.local/opt/wasi/clang-res
./bin/tandem wasm playground/examples/01-hello.tdm -o /tmp/hello.wasm

# 4. the playground
node playground/server.mjs 8787
# open http://127.0.0.1:8787
```

`TANDEM_WASI_SYSROOT` defaults to `~/.local/opt/wasi/wasi-sysroot-35.0+m`.
`TANDEM_WASI_RESOURCE_DIR` is only needed when the host clang's own resource
directory has no `lib/wasm32-unknown-wasip1/libclang_rt.builtins.a` (Debian's
clang 23 does not). Run a module without a browser through the same shim in
Node with a loader if needed, or simply open the page.


## The website playground

The site carries its own `/playground` page (`site/src/pages/playground.astro`)
which does not use the hosted compile endpoint at all. It runs a browser
interpreter for the language core in a Web Worker
(`site/src/lib/tandem/`): the visitor's source is parsed and evaluated in the
page, stdout/stderr and the exit status are shown beside the editor, and
pressing Run makes no network request. The interpreter covers the same core
surface listed under "Scope of v1" (without coroutines, async or fetch, which
need the wasm runtime); anything else raises a plain message. With JavaScript
disabled the page still lists every example. `site/scripts/test-playground.mjs`
compares the runner against output recorded from `bin/tandem run`, and the site
QA audit walks the page in a real browser and asserts that no request leaves
the page when a program runs.
