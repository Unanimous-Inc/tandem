# No-std mode: core, alloc and std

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
- no `throw`/`try`, no `for ... of`, no destructuring, no classes, no imports
  (those are `alloc` or `std`).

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
tier`. The refusal happens before clang is started, so a no-std build cannot
fall back to linking the runtime by accident.

## What the binary looks like

A `core` build is one LLVM module generated from the program alone. The build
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

An `alloc` build is the ordinary IR generator linked against only the alloc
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
