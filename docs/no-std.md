# No-std mode: core, alloc and std

A step-by-step guide from an empty directory to a running core binary, with the raw
stdin/stdout syscalls and its size table, is in
[no-std-guide.md](no-std-guide.md).

Tandem normally links its whole runtime into every program: the collector,
strings, arrays, closures, classes, coroutines, the host objects, and the
filesystem, network and crypto surfaces. That is the right default for most
programs, and the wrong one when the binary has to be small, freestanding, or
audited down to its last symbol.

A program can say which part of the runtime it uses. The compiler links only
that tier and refuses anything above it, naming the tier a call needs.

## The three tiers

| tier | contains | runtime linked |
| --- | --- | --- |
| `core` | scalar values (`i8`..`u64`, `f64`, `bool`), locals and globals, functions, direct calls, arithmetic, comparisons, `if`, loops, `break`, `continue`, `return` | nothing |
| `alloc` | `core` plus the heap, strings, arrays, objects, classes, closures, exceptions and the collector | the alloc runtime subset |
| `std` | everything else: files, processes, sockets, HTTP, crypto, SQLite, formats, the event loop and timers | the full runtime (today's default) |

The tiers are additive: a `std` program may use anything in `core`; an `alloc`
program may not reach a `std` call. A `core` program cannot allocate, cannot
hold a string or an array, and cannot call a host object.

A core program is a whole program on its own:

```tandem
#![no_std]

fn gcd(a: i64, b: i64): i64 {
  while (b != 0) {
    const t: i64 = a % b;
    a = b;
    b = t;
  }
  return a;
}

fn main(): i64 {
  return gcd(1071, 462);
}
```

## Declaring the tier

A leading file attribute declares it:

```tandem
#![no_std]
```

`#![no_std]` is the `core` tier. The other two are written out:

```text
#![tier = "alloc"]
```

```text
#![tier = "std"]
```

The attribute must start the file (blank lines and `//` comments may precede
it), and its line is removed before parsing so reported line numbers stay the
ones a reader sees. Two attributes that disagree are a compile error, as is an
unknown attribute or tier name.

The build flag says the same thing without editing the file:

```sh
tandem build --no-std prog.tdm -o prog      # core
tandem build --tier alloc prog.tdm -o prog  # alloc
tandem build --tier std prog.tdm -o prog    # std
```

They combine by strictness: the stricter of the file attribute and the flag
wins. A file that says `#![no_std]` is still a `core` build when someone runs
`tandem build --tier std` on it, so a build script cannot silently put the
runtime back into a freestanding program.

## Module tiers

Every file under `lib/` and `std/` starts with the tier it needs on its first
line, either `#![no_std]` (core) or `#![tier = "alloc"]` / `#![tier = "std"]`.
A module may import only a module at its own tier or below. A core or alloc
program importing a module above its own tier is refused at the import, naming
the module and the tier it needs:

```text
x.tdm:2:1: 'lib/kv/file.tdm' needs the std tier, and this program links only the alloc tier (no-std); add #![tier = "std"] or build without --no-std
```

The table is generated from those declarations by `tools/module-tiers.sh`, and
`tests/docs.sh tiers` fails if this copy drifts:

<!-- module-tiers:start -->
| module | tier |
| --- | --- |
| lib/collections/collections.tdm | alloc |
| lib/db/db.tdm | std |
| lib/db/migrate.tdm | std |
| lib/db/recovery.tdm | std |
| lib/db/snapshot.tdm | std |
| lib/kv/file.tdm | std |
| lib/kv/kv.tdm | alloc |
| lib/mongo/bson.tdm | std |
| lib/mongo/mongo.tdm | std |
| lib/opentui/app.tdm | std |
| lib/opentui/input.tdm | std |
| lib/opentui/layout.tdm | alloc |
| lib/opentui/markdown.tdm | std |
| lib/opentui/progress.tdm | std |
| lib/opentui/renderer.tdm | std |
| lib/opentui/scrollbox.tdm | std |
| lib/opentui/select.tdm | std |
| lib/opentui/spinner.tdm | std |
| lib/opentui/table.tdm | std |
| lib/opentui/tabs.tdm | std |
| lib/opentui/textarea.tdm | std |
| lib/sql/bsqlite.tdm | std |
| lib/sql/pg.tdm | std |
| lib/sql/sql.tdm | alloc |
| lib/sql/wire.tdm | std |
| lib/ui/bytes.tdm | alloc |
| lib/ui/font.tdm | alloc |
| lib/ui/raster.tdm | std |
| lib/ui/ui.tdm | std |
| lib/ui/x11.tdm | std |
| std/net/bytes.tdm | alloc |
| std/net/http.tdm | std |
| std/net/oauth.tdm | std |
| std/web/app.tdm | std |
| std/web/assets.tdm | std |
| std/web/middleware.tdm | std |
| std/web/router.tdm | std |
| std/web/session.tdm | std |
| std/web/template.tdm | std |
<!-- module-tiers:end -->

## What a core program can still do

A core program computes and returns. Top-level statements run first, in order;
then, if the module declares `fn main(): i64`, that function runs and its
return value becomes the process exit status. Without `main` the status is 0.
A `main` that returns `void`, `bool` or `f64` is also accepted (converted to the
usual integer exit code).

In a core program:

- arithmetic, comparisons and boolean operators work on the scalar types and
  are ordinary machine instructions (`add`, `fsub`, `icmp`, `fcmp`), not calls
  into a tagged-value runtime;
- functions, calls, recursion, globals, locals, `if`/`else`, `while`, `do ... while`,
  `for (init; cond; update)`, `break`, `continue`, `return` and the ternary
  operator work;
- **no allocation** is possible: there is no heap, no `new`, no array or object
  literal and no closure;
- **no printing**: `print` and `println` are `std`;
- **no strings**: a string literal, template or string method is `alloc`;
- **no panic with a message**: the core tier has no formatting machinery. An
  arithmetic trap is the program's own problem; a future core `panic()` is a bare
  trap instruction with no text. Today a core program reports failure through
  its exit status;
- no `throw`/`try`, no `for ... of`, no destructuring, no classes; imports are
  limited to modules declared `core`, and anything above that is refused with
  the tier it needs.

## Refusals

The compiler runs the same type analysis as for any program, then the core
generator walks what it accepted. Everything above `core` is refused with the
position of the construct and the tier that would provide it:

```tandem-refused
#![no_std]

println("hello");
```

The diagnostic reads:

```
x.tdm:3:1: println needs the std tier, and this program links only the core tier (no-std); add #![tier = "std"] or build without --no-std
```

An array literal, string, class or closure is refused with `the alloc tier`;
`fs`, `net`, `http`, `crypto`, timers and `print` are refused with `the std
tier`. The refusal happens before the code generator is started, so a no-std build cannot
fall back to linking the runtime by accident.

## What the binary looks like

A `core` build is one IR module generated from the program alone. The build
step:

1. never compiles the runtime sources and never reads the runtime cache;
2. links no runtime object, no `-pthread`, no `-lm`, no `-ldl`, no `-lsqlite3`;
3. emits its own C `main` that calls the program's functions and returns;

so the executable contains the program's functions (`t_fn_*`, `main`) and
libc's start-up glue, and nothing whose name starts with `tandem_`. Running
`nm` on the binary is the proof: there is no `tandem_init`, `tandem_entry`,
collector, string table, host object or runtime string in the symbol list. The
binary is a few kilobytes instead of the hundreds of kilobytes a full runtime
build carries.

An `alloc` build is the ordinary code generator linked against only the alloc
runtime subset. That subset contains the collector and heap, strings, arrays,
objects, classes, closures, exceptions, `Math`, `JSON`, the `Object`/`Array`
statics and `Map`/`Set`. It is compiled with `TANDEM_ALLOC_TIER` so the std host
dispatch is not referenced, the runtime objects carry function and data
sections, and the link uses `--gc-sections` (`-dead_strip` on Darwin). The
binary therefore has the `tandem_` symbols for the alloc runtime and none for
`fs`, `net`, `http`, `ws`, `h2`, `os`, `process`, `url`, `path`, `dns`,
`crypto`, `sqlite`, `tui`, `stream`, the archive and format codecs, `image`,
`canvas`, `dyn`, `ffi`, `env` or `dotenv`.

A std call above that subset is refused with the std tier named:

```tandem-refused
#![tier = "alloc"]

fn main(): i64 {
  let data = fs.readFile("x");
  return 0;
}
```

The diagnostic reads:

```
x.tdm:4:14: fs needs the std tier, and this program links only the alloc tier (no-std); add #![tier = "std"] or build without --no-std
```

`print`, `println`, timers, promises, `env`, `argv`, `URLSearchParams`,
`RegExp` and the std host namespaces are all refused the same way. `std`
remains the default and is unchanged.

## The wasm target

`tandem wasm` honors the same tiers as a native build. A `core` module (`#![no_std]`
or `--tier core`) is compiled from the program's own IR with no runtime object,
no arena and no `-lm` or `-lwasi-emulated-mman` on the link line; the wasi
sysroot only supplies the `_start` shim that runs `main` and calls `proc_exit`.
Inspect the module's imports and they are WASI imports only: no `tandem` host
module and no allocator. The `wasm-core.tdm` fixture in `tests/tooling/fixtures`
executes in the playground through `playground/run-wasm.mjs` and returns its
core exit status; `--tier core` is checked the same way.

An `alloc` wasm module links the alloc wasm source subset (the collector,
strings, arrays, objects, classes, closures, regex and coroutines) with
`TANDEM_ALLOC_TIER` and `--gc-sections`, and stubs the remaining host hooks in
`runtime/wasm.c`; `wasm-alloc.tdm` proves the subset in the playground. A
`std` wasm module keeps the full ported runtime. The runtime cache key
includes the tier, so a core build never populates it and an alloc build
cannot reuse a std object.

## Collections without std

A core+alloc program that needs a growable string, a growable array or a map can
import `lib/collections/collections.tdm`. The module is declared at the alloc
tier and wraps the runtime primitives that core+alloc programs already have:
`Builder`, native arrays and `Map`.

```tandem
#![tier = "alloc"]
import { StringBuffer, ArrayList, HashMap } from "../lib/collections/collections.tdm";

const text = new StringBuffer("inventory");
text.appendLine("").append("counts: ").append(String(3));

const names = new ArrayList(["rope", "lantern"]);
names.push("compass");

const stock = new HashMap();
stock.set("rope", 14).set("lantern", 6);
let rope = stock.getOr("rope", 0);      // 14
```

The surface is small on purpose:

| class | stores | methods |
| --- | --- | --- |
| `StringBuffer` | one growable UTF-8 text buffer | `append(value)`, `appendLine(value)`, `toString()`, `take()`, `len()`, `isEmpty()`, `clear()` |
| `ArrayList` | a growable dynamic array | `push(value)`, `pushAll(values)`, `pop()`, `get(i)`, `set(i, value)`, `size()`, `isEmpty()`, `indexOf(value)`, `contains(value)`, `toArray()`, `clear()` |
| `HashMap` | a map with SameValueZero keys | `set(key, value)`, `get(key)`, `getOr(key, fallback)`, `has(key)`, `remove(key)`, `size()`, `isEmpty()`, `keys()`, `values()`, `entries()`, `clear()` |

`examples/14-collections.tdm` is the worked example: it builds a report line,
pushes and reads a list, fills a map and computes a total. It runs as an alloc
program with no std host linked.

### When a collection cannot grow

A core-only program cannot use a collection: importing this module is refused
before clang runs with `'lib/collections/collections.tdm' needs the alloc tier`.
In an alloc program a collection growth that exhausts the arena takes the
runtime's arena-limit path, not a catchable exception: the process writes

```text
Tandem: out of memory: arena limit reached (4194304 bytes)
```

to stderr and exits with status 1. `tests/collections.sh` pins that path with a
4 MiB arena limit and a list that outgrows it; the allocator checks the limit
before every new chunk (see "The alloc heap" below).

### Measured cost

Measured on beasted with `TANDEM_CC=/usr/bin/clang-23` on 27 Dec 2026 using
`tools/measure-collections.sh`; each workload builds with `--tier alloc` and
runs with `TANDEM_HEAP_STATS=1`, which reports the runtime's own allocation
counters. The baseline is an empty alloc program that imports the module.

| workload | binary bytes | allocs | allocated bytes |
| --- | ---: | ---: | ---: |
| baseline | 942,384 | 228 | 15,952 |
| `StringBuffer` — 200 appends | 944,912 | 232 | 18,152 |
| `ArrayList` — 500 strings | 944,808 | 727 | 46,968 |
| `HashMap` — 500 string keys | 945,464 | 655 | 64,688 |
| all three — 100 entries each | 947,256 | 364 | 32,200 |

The counters are cumulative for the process; a collection that runs no sweep
reports `live=0`. The extra binary cost is the module's class definitions over
the 942 KB alloc runtime baseline, and the allocation columns are the runtime's
payload bytes for that workload.

## Measured cost

Measured on beasted with `TANDEM_CC=/usr/bin/clang-23` on 27 Dec 2026 using
`tools/measure-collections.sh`; each workload builds with `--tier alloc` and
runs with `TANDEM_HEAP_STATS=1`, which reports the runtime's own allocation
counters. The baseline is an empty alloc program that imports the module.

| workload | binary bytes | allocs | allocated bytes |
| --- | ---: | ---: | ---: |
| baseline | 942,384 | 228 | 15,952 |
| `StringBuffer` — 200 appends | 944,912 | 232 | 18,152 |
| `ArrayList` — 500 strings | 944,808 | 727 | 46,968 |
| `HashMap` — 500 string keys | 945,464 | 655 | 64,688 |
| all three — 100 entries each | 947,256 | 364 | 32,200 |

The counters are cumulative for the process; a collection that runs no sweep
reports `live=0`. The extra binary cost is the module's class definitions over
the 942 KB alloc runtime baseline, and the allocation columns are the runtime's
payload bytes for that workload.

## Measured cost

Measured on beasted with `TANDEM_CC=/usr/bin/clang-23` at `-O2` (27 Dec 2026);
`tools/measure-nostd.sh` reproduces the table:

| tier | program | binary bytes | `tandem_` symbols |
| --- | --- | ---: | ---: |
| `core` | `#![no_std] fn main(): i64 { return 0; }` | 15,808 | 0 |
| `alloc` | `#![tier = "alloc"] const s: string = "hello"; assert(s.length == 5);` | 900,936 | 191 |
| `std` | `println("hello");` | 2,071,544 | 525 |

The core binary is the program plus libc start-up glue; alloc adds the collector,
strings, arrays, classes and exceptions without the host families; std adds the
full runtime.

## The alloc heap

The allocator is a conservative mark-sweep collector over an arena of large
chunks. A chunk is 64 MiB (`TANDEM_ARENA_CHUNK_DEFAULT` in `runtime/core.c`), or
the remaining budget when that is smaller. The documented total budget is
1 GiB (`TANDEM_ARENA_LIMIT_DEFAULT`); `TANDEM_ARENA_LIMIT` overrides it in
bytes for tests and embedders that need a tighter box.

Before this limit the allocator kept adding chunks without an upper bound. When
the budget is reached the allocator first runs a collection and retries the
free list; if no reusable block can hold the request, the process writes

```text
Tandem: out of memory: arena limit reached (4194304 bytes)
```

to stderr and exits with status 1. A program cannot catch this as a Tandem
exception because building an exception itself needs the arena; the failure is
the process ending, not a value. `tests/no-std.sh` exercises this path with a
4 MiB limit and a program that holds onto its arrays.
