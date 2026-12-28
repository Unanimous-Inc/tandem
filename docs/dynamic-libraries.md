# Dynamic libraries

This is the Tandem-ABI half of loading a compiled module. The other half —
a module any process can load through a plain C ABI, loaded by a Tandem
program through a declared `extern module` interface — is
[`c-abi-modules.md`](c-abi-modules.md).

A Tandem program can load a compiled Tandem library it was not linked against,
look up one of its exported symbols, and get something callable — after the
library's surface has been checked against what the program expected. That is
what lets a running program gain a feature without a rebuild, and what a plugin
or a `loki`-installed package ships: the package's library is a real shared
object, and its source is only for the reader.

```
tandem build --shared greet.tdm -o plugins/greet.so   # a loadable library
tandem exports plugins/greet.so                        # its surface, from the file
```

```tandem
const lib = dyn.open("plugins/greet.so");           // DynError if it is refused
const greet = dyn.sym(lib, "greet", "(string) => string");
println(greet("world"));
```

There is no compile-time step for the library: `dyn` is a builtin namespace,
the handle is a value, and the call is an ordinary call to a function value.

## The surface

`tandem build --shared` turns the entry module's `export`s into the library's
surface. Nothing else in the module is loadable, and everything the module
emits is hidden so that two libraries in one process cannot interpose on each
other's generated names.

The surface is **described in the file**: a text manifest the library carries
under the symbol `tdm_manifest`,

```
TDMDBI1
name greet
abi 1
runtime 4.12.1
exports 4
fn greet (string) => string
fn salute (string, string) => string
const LIMIT f64
fn refuse (string) => string
```

and the loader reads it out of the file *before* it loads anything, which is
what turns a wrong library into an error rather than a crash:

- `abi` must equal the loader's ABI number. It moves whenever the calling
  convention or the manifest's meaning changes, and a library that differs is
  refused with `EABI`.
- `runtime` is the Tandem version the library was built against. Its **major
  and minor** must match the program's; a different patch is allowed, because a
  patch repairs answers rather than moving the surface. A different generation is
  refused with `EVERSION`, which is the mismatch a stale plugin produces.

An exported **function** must annotate every parameter and its return: the
signature is part of the surface, and an unannotated parameter is refused at
compile time. An exported **const** must annotate its type for the same reason.
An `async` or generator function cannot be exported, a class cannot be exported
(a class object carries its methods' code, which lives in the library), and a
re-exported namespace cannot be exported — export the functions themselves.

## What the caller expects

`dyn.sym(lib, name, expected)` checks the signature the library declares
against the one the caller states, character for character apart from
whitespace and the names a caller gives its parameters, and answers `ESIG`
naming both when they differ: `(f64) => void` and `(value: f64) => void`
are one signature, a record type's keys are not. The text is the same text the
compiler prints in the manifest, so a signature can be copied out of
`tandem exports` and an annotation written in source is spelled the same way.

The expected signature is optional — `dyn.sym(lib, name)` takes whatever the
library declares — but a program that states it is a program that will not call
through the wrong shape when the library is replaced. The callable returned
enforces the arity the signature states (`EARITY`).

## The boundary

A library is **not** a second runtime. `tandem build --shared` leaves the
runtime's symbols undefined in the library, and the program that loads it
exports them (`-rdynamic` on ELF; Darwin exposes them to a plugin by default).
Both sides therefore share one allocator, one collector and one exception
state, and that decides what crosses:

| value | how it crosses | who frees it |
| --- | --- | --- |
| f64, boolean, null, undefined | by value, in a register | — |
| string | a pointer to the same heap object; nothing is copied | the host's collector, whenever it stops being reachable |
| array, object literal, class instance | a pointer to the same heap object | the host's collector |
| closure (either direction) | a pointer to a function value; the library may call the host's closure, and the host the library's | the host's collector |
| a throw | the one exception state; a `throw` inside the library is caught by the program's `try` | — |

Nothing has to be refused at the type level *because* the heap is shared: a
value allocated by the library is allocated by the host's allocator, found by
the host's marker, and reclaimed by the host's sweeper. The library's own
module-level slots are registered as collector roots when the library loads, as
the program's are. What the loader does enforce is the description: every
export states its types, and the caller's expectation is checked before the
pointer is handed out.

The restriction that *is* a type-level refusal is the shape of the surface: a
symbol whose signature cannot be written down (an unannotated parameter) or
whose code or promise cannot outlive a safe call (a coroutine, a class) is
refused when the library is built rather than documented as a hazard.

## Finding a library

`dyn.open` takes a path or a name.

- A **path** — anything with a `/` in it, or ending in `.so` or `.dylib` — is
  used as written, relative to the working directory.
- A **name** is searched in this order:
  1. `TANDEM_PLUGIN_PATH`, a colon-separated list of directories;
  2. `./plugins/<name>.so`;
  3. `./<name>.so`;
  4. `./vendor/<name>/lib/<name>.so`, then `./vendor/<name>/<name>.so` — the
     `loki` layout: an installed package is `vendor/<name>/`, and a package
     that ships a library builds it beside its `package.tdm`;
  5. `<the program's directory>/plugins/<name>.so`.

Each directory is tried with `.so` and then `.dylib`. The error for a name
nothing answers lists every place that was searched.

## Errors

Every failure is a `DynError`: an `Error` subclass with a `code` from this
closed set, so a program handles it with `catch` and a switch on `e.code`.

| code | when |
| --- | --- |
| `ENOPATH` | no file at that path, or no candidate answered that name |
| `ENOMANIFEST` | the file exists and is not a Tandem library (no manifest, or one this loader cannot read) |
| `EABI` | the library's dynamic ABI number is not the loader's |
| `EVERSION` | the library was built against another runtime generation (major or minor differs) |
| `ENOLOAD` | `dlopen` failed (a missing runtime symbol, a corrupt object), or the library lists an export whose code it does not carry |
| `ENOSYM` | the library does not export that name |
| `ESIG` | the export exists with a signature other than the one the caller expected |
| `EARITY` | the callable was given a different number of arguments than its signature states |

## Unload: handles are immortal

There is no `unload`, and a library's handle lives for the life of the
process. This is a decision, not an omission. A library can hand the program a
closure whose code lives in its image, and it can register a callback the
program still holds; `dlclose` would leave both pointing at unmapped memory, and
the crash would come later, somewhere else. The platform offers no way to know
that neither happened. So a loaded handle is never closed: the cost is one
mapped image per plugin, and the alternative is a use-after-free that a program
cannot see coming. `dyn.libs()` lists what is loaded.

For the same reason loading the same library twice initialises it once: the
library's top-level statements run on the first load, and a second `dyn.open`
of the same file answers a handle to the same image with the same state.

## Source import

Out of scope: Tandem's front end is the `tandem` binary, not a library, so
importing *source* at run time would mean starting a compiler and a linker
inside a running program. The binary path is the contract.

## A package as a plugin

```
vendor/
  greet/
    package.tdm          name = "greet"
    src/greet.tdm        export fn greet(name: string): string { ... }
    lib/greet.so         tandem build --shared src/greet.tdm -o lib/greet.so
```

The program writes `dyn.open("greet")`, finds `vendor/greet/lib/greet.so`, and
calls `greet`. `examples/plugins/` in this repository is the same shape, with a
host program and two libraries.

## Platform

Linux and macOS. The library is a `.so` on Linux and a `.dylib` on macOS; a
library is not portable between them. There is no Windows build, as everywhere
else in the tree.
