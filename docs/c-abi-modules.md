# Tandem modules as shared objects: the C ABI

**Status:** implemented through the third slice: `tandem build --c-shared`,
the `TDMCAB1` manifest (ABI 2), the fixed init/free/free_str/free_array/
last_error entries, `extern module` declarations with the loader checks, the
conversion of scalars, `char`, `string` and scalar slices with the ownership
rule below, call-scoped C callbacks, the C header, `tandem exports --json`, and
`tests/cabi.sh` + `examples/cabi/`. Anything under "Out of scope" is still not implemented. This
is the third loadable thing in the tree, beside `docs/ffi.md` (`extern`) and
`docs/dynamic-libraries.md` (`--shared` + `dyn`).

Linux can load a shared library the way Windows loads a DLL: `dlopen` maps the
`.so`, `dlsym` resolves a symbol, and its code runs in the same process; macOS
does the same with a `.dylib`. The question is not whether a module can be a
shared object — it can — but what a Tandem module's boundary with the rest of
the process looks like. This note fixes that contract.

## Two kinds of loadable Tandem module

| artifact | built with | exported surface | loaded by | values across the boundary |
| --- | --- | --- | --- | --- |
| a C library (`extern "lib"`, `extern load`) | someone else's C toolchain | its own C ABI | Tandem | C types, converted at the call |
| a **Tandem plugin** | `tandem build --shared` | `tdm_manifest` + `tdm_export_<name>(Value …)` | Tandem (`dyn`) | the same heap object; one runtime |
| a **C-ABI module** (this note) | `tandem build --c-shared` | `tdm_manifest` + plain C functions | any process, C or Tandem | C values, **copied** at the boundary; one runtime per module |

`--shared` is the easy case and stays as it is: the library leaves the runtime
undefined, the Tandem host exports it (`-Wl,--export-dynamic`), and both sides
share one allocator, one collector and one exception state. A string, array,
instance or closure crosses as a pointer to the same heap object.

That cannot be a C interface: the exported wrappers are `i64` values in the
Tandem calling convention, and the library needs a runtime that only a Tandem
host has. The C ABI is the portable half — the module is an ordinary `.so`
that any process can load, and its surface is plain C types. The price is that
the module carries its own runtime and **nothing points into either side's heap
across a call**; every value is copied at the boundary.

Both kinds can be loaded by a Tandem program. Which one to build is a choice
about what crosses:

- Tandem calling Tandem, values shared and GC-managed: `--shared` and `dyn`.
- Anything calling Tandem through C types, or a module any host can load:
  `--c-shared`.

## Building a module

```
tandem build --c-shared src/greet.tdm -o libgreet.so --c-header libgreet.h
```

- **The surface** is the entry module's `export`s, as for `--shared`, but every
  exported function must have an ABI-expressible type (see the table below).
  Anything else is refused at compile time with a sentence naming the type.
  Only functions are exported; an exported `const` is refused with a message to
  export a function.
- **The runtime is inside the module.** The runtime IR is compiled into the
  object with `-fPIC`, and every symbol is hidden (`-fvisibility=hidden`) except
  the module's own entry points and its manifest. The module needs no Tandem
  host to be loaded, and a Tandem host that also has a runtime keeps its own:
  two runtimes, two heaps. That isolation is what makes the copy rule below
  sufficient.
- **The exported names** are namespaced by the module: an export `hello` from
  `greet.tdm` is the C symbol `tdm_greet_hello`. `<module>` is the entry file's
  base name with every character outside `[A-Za-z0-9_]` folded to `_`; a name
  that is empty after that is refused. The whole surface of a module is
  `tdm_greet_*`, so two modules can be linked into one C program without
  colliding. The manifest line records the symbol, so the loader never has to
  derive it.
- **Five fixed entry points** sit beside the exports:
  `tdm_<module>_init()` runs the module's top-level statements once and is
  idempotent; every export calls it first if no one has;
  `tdm_<module>_free_str(tdm_str)` releases a returned string's buffer;
  `tdm_<module>_free_array(tdm_slice)` releases a returned slice's buffer;
  `tdm_<module>_free(void *)` releases any other buffer the module returned;
  `tdm_<module>_last_error()` reports the last failed call on this thread.
  The two typed release entries take the value exactly as it was returned, do
  nothing for a NULL pointer, and only free — no copy happens inside them.
- **Unload:** a handle is never closed (`-Wl,-z,nodelete`, no `dlclose`), for the
  same reason `dyn` never unloads a plugin. The cost is one mapped image.
- **The manifest** is a NUL-terminated text block under `tdm_manifest`, in the
  shape `--shared` already uses, with its own magic so the two loaders cannot
  mistake one file for the other:

  ```
  TDMCAB1
  name greet
  abi 2
  runtime 4.14.0
  exports 2
  fn hello tdm_greet_hello (string) => string
  fn add tdm_greet_add (i32, i32) => i32
  init tdm_greet_init
  free tdm_greet_free
  free_str tdm_greet_free_str
  free_array tdm_greet_free_array
  last_error tdm_greet_last_error
  ```

  `TDMCAB1` and its ABI number (`TDM_CABI`, now 2) live in
  `runtime/hostmethods.h` beside the `--shared` pair. `exports` lines carry the
  Tandem signature text (`ann_to_string`), the same spelling a caller writes in
  its declaration, and the C symbol; the five fixed entries are named on their
  own lines so a host generator needs no second source. A bump of the ABI number
  moves whenever the stub calling convention, the fixed entries, or the
  manifest's meaning changes.
- **`tandem exports libgreet.so`** prints that surface from the file without
  loading it, and `--c-header` writes the C header: the `tdm_str` and
  `tdm_<elem>_slice` typedefs paired with the module's prototypes and the five
  fixed entries. The header is generated from the same surface text, so it
  cannot disagree with the manifest.
- **`tandem exports --json libgreet.so`** prints the same surface as one JSON
  object for tooling (`--json` may sit before or after the path):
  `magic`, `platform` (`c-abi` or `tandem-abi`), `name`, `abi`, `runtime`,
  `declared`, `exports` (each with `kind`, `name`, `signature`, and `symbol`
  for the C ABI) and, for a C-ABI module, the `entries` object naming `init`,
  `free`, `free_str`, `free_array` and `last_error`.

## Types that cross

The boundary is written in C types. The Tandem side writes the same types in
its own spellings; the mapping is fixed by this table.

| Tandem | C type | how it crosses |
| --- | --- | --- |
| `void` (return only) | `void` | — |
| `boolean` | `_Bool` | by value (0 or 1) |
| `i8` `i16` `i32` `i64` | `int8_t` `int16_t` `int32_t` `int64_t` | by value, exact width |
| `u8` `u16` `u32` `u64` | `uint8_t` … `uint64_t` | by value, exact width |
| `f64` | `double` | by value |
| `char` | `uint32_t` | by value, the Unicode scalar value (a Tandem `char` is one code point; the stub checks the range from C and decodes on the way out) |
| `string` | `tdm_str { const char *ptr; size_t len; }` | UTF-8 bytes, length-carrying (not NUL-terminated); borrowed as an argument, owned and released with `tdm_<module>_free_str` as a return |
| `i32[]`, `f64[]`, `u8[]`, … | `tdm_i32_slice { const int32_t *ptr; size_t len; }` etc. (`tdm_slice` layout in the header) | pointer + length of contiguous scalar elements, copied at the boundary; owned and released with `tdm_<module>_free_array` as a return |
| `cstring` | `char *` | a raw address, passed through; the FFI rule applies |
| `ptr` | `void *` | an opaque address, passed through |
| `fn(P1, …, Pn): R` as an export parameter | `typedef R (*tdm_<module>_cb_<export>_<n>)(C(P1), …);` | a C function pointer called by the module during the call; never retained past it (see callbacks below) |

Anything not in this table is refused in a `--c-shared` build and in an
`extern module` declaration: object literals and records, class instances and
interfaces, `Map`/`Set`, `any`/`unknown`, tuples, unions, function values and
closures, promises and coroutines, generators, `async` functions, generic
functions with type parameters, nested arrays (`i32[][]`), arrays of strings,
and variadic parameters.

The scalar conversions are exact, not saturating: an export annotated `i32`
already refuses an out-of-range return as an ordinary Tandem boundary check, and
a C caller of an `int32_t` parameter is already in range. `char` from C is the
one value C can express that Tandem cannot: a code point outside
`0..0x10FFFF`, or a surrogate, is a bad argument (below).

A `string` argument from a C host is copied as the exact bytes the host gave;
the stub does not validate UTF-8, the same rule `cstrText` has today.

### Structs and classes, later

A class instance lives in the module's GC heap, carries a class pointer whose
methods live in the module's image, and has no C layout. Handing even its
address across the boundary would let a C host hold it past the call with no way
to root it or know when the module collected it. So classes, records and
objects are refused in this cut, and no pointer to any GC object ever crosses.

The shape for later is an explicitly C-layout record: a `Record` type whose
fields are all ABI-expressible, declared `repr(C)`, with the compiler assigning
offsets on both sides and copying field by field. That is its own design note.

## Declaring the interface

A Tandem program loads a C-ABI module through a *declared* interface. The
declaration is source, checked by the compiler like any function signature; the
signature text in the manifest is only compared against it.

```tdm
extern module greet from "./libgreet.so" {
  fn hello(name: string): string;
  fn add(a: i32, b: i32): i32;
}

unsafe {
  println(greet.add(2, 3));
  println(greet.hello("world"));
}
```

- The block names one library and the functions this program will call, in
  ordinary Tandem annotations. Calls are `greet.add(2, 3)`: the compiler checks
  the argument types, the return type and the arity statically, and the names
  live in the block's own namespace so two modules cannot collide. There is no
  signature string anywhere in the program.
- Every call is inside `unsafe { }`, the same rule as `extern`: the declaration
  says what the boundary promises, and the unsafe block marks where the program
  is on its own.
- The library is loaded **on the first call** to one of its functions, once,
  and cached, the way `extern load` binds on first call. A program that never
  calls the module never needs the file.
- The path is a path if it holds a `/` or ends in `.so`/`.dylib` (relative to
  the working directory); otherwise it is a name, searched in the same places
  `dyn.open` searches: `TANDEM_PLUGIN_PATH`, `./plugins`, `./`, `./vendor/<name>/…`,
  the program's directory.

### What the loader checks, and when

The manifest is read out of the file with no code run, exactly as `dyn.open`
does, and the declaration is compared with it before `dlopen`:

| failure | error | when |
| --- | --- | --- |
| no file at that path, or none of the searched names answered | `ENOPATH` | file lookup; the message lists every place searched |
| the file has no `TDMCAB1` manifest (`TDMDBI1` is named as "a Tandem-ABI plugin, load it with `dyn`") | `ENOMANIFEST` | manifest read |
| the manifest's ABI number is not the loader's | `EABI` | before any code runs |
| the runtime the module was built against differs in major or minor | `EVERSION` | before any code runs |
| a declared function is absent from the manifest, or its signature differs | `ESIG` | names the function and both signatures |
| `dlopen` failed (a missing dependency, a corrupt object) | `ENOLOAD` | after the manifest matched |
| the manifest lists a symbol the image does not carry | `ENOSYM` | after `dlopen` |

These are the `DynError` codes `docs/dynamic-libraries.md` already defines; a
program catches a module failure with the same `catch (e)` and switches on
`e.code`. A module may export more than the declaration names — that is forward
compatibility — but every function the declaration names must exist with the
declared shape. After the checks pass the loader calls `tdm_<module>_init` and
then the export.

`dyn.open` on a C-ABI module is refused with `ENOMANIFEST` and says it carries
a C ABI manifest; the two loaders are not interchangeable.

## The boundary rules

One sentence: **each side owns only what it allocated, and nothing that
outlives a call points into the other side's heap.**

### Host to module (arguments)

- Scalars are passed by value.
- A `string` or slice argument is **borrowed for the duration of the call**,
  passed as a pointer and a length. The module's stub copies the bytes/elements
  into a Tandem string/array on its own heap *before* the Tandem function body
  runs, so the Tandem code never sees the caller's memory. The caller may reuse
  or free its buffer the moment the call returns, and a Tandem function that
  stores the parameter in a field or returns it keeps its own copy. The module
  cannot write through the pointer it was given.
- A `ptr` or `cstring` is an address passed through unchanged. The FFI rule
  governs it: whoever allocated those bytes owns them, Tandem never frees them,
  and nothing checks that they stay alive.

### Module to host (returns)

- Scalars are returned by value.
- A returned `string` or slice is a freshly allocated buffer owned by the
  **caller**, and each return is its own buffer: two calls never share one.
  The caller releases it with the module's own matching entry — a `tdm_str` with
  `tdm_<module>_free_str(s)`, a slice with `tdm_<module>_free_array(s)` — the
  module's allocator, not the host's `free`. The entry takes the value exactly
  as it was returned and only frees it; there is no hidden copy or second
  allocation to release. Freeing twice, or freeing a value the module did not
  return, is undefined. A `tdm_str`/slice of length 0 may carry a NULL pointer;
  releasing NULL is a no-op.
- A **Tandem caller never holds that buffer**: the call glue copies it into an
  ordinary Tandem string/array and calls `tdm_<module>_free_str` /
  `tdm_<module>_free_array` immediately. On that side the value is a GC value
  that can be kept as long as anything else.
- A returned `ptr`/`cstring` is an address passed through unchanged; the module
  does not free it.
- An empty or null result of a call that failed is not a value: see errors.

### What outlives the call

- An argument pointer is valid only during the call and is never stored. A
  module that kept the incoming pointer would have a dangling pointer; the stub
  copies first, so a Tandem module cannot. A C host that passes a buffer and
  then reuses it must rely on exactly this.
- A returned buffer is the caller's until it calls the module's free entry. On
  the C side that is the only lifetime; on the Tandem side the copy makes it an
  ordinary value immediately.
- No pointer into a Tandem heap, no class instance, no closure, no GC root ever
  crosses in either direction. There is no "cross-module GC reference" to keep
  alive.

### Errors

A C ABI has no exceptions, so a Tandem `throw` inside the module stops at the
export boundary:

- The stub clears the thread's last-error slot on entry. If the Tandem function
  throws, the stub stores the thrown value's text (the `Name: message` form the
  uncaught report prints) in that slot and returns the return type's zero
  sentinel: `0`, `false`, U+0000 for `char`, `{NULL, 0}` for `string` and
  slices, `NULL` for `ptr`, nothing for `void`.
- `const char *tdm_<module>_last_error(void)` returns that text, or NULL when
  the last call on this thread succeeded. The pointer is borrowed until the next
  call on the same thread. A C caller checks it after each call it wants to
  handle failure on.
- A Tandem caller's call glue checks the slot after every call and, when set,
  throws an ordinary Tandem `Error` carrying the message — so `try/catch` on the
  Tandem side is an ordinary `catch` and the module's error text survives.
- **Panics do not cross.** A runtime fault Tandem does not let programs catch (a
  range error, a failed assert, out of memory) aborts the process exactly as it
  does in a Tandem host. It is not translated into a last-error.
- **Bad arguments from C** — a `char` that is not a Unicode scalar, a slice with
  `ptr == NULL` and `len > 0` — are refused at the stub with a last-error
  message and the zero return, rather than dereferenced or converted to a
  garbage value.
- A `throw` while the module's top-level statements run during init makes
  `tdm_<module>_init` return nonzero with last-error set; the Tandem loader
  raises it as a `DynError` at the first call, a C host sees the nonzero return.
- Calls are made from the thread that loaded the module; a C host must not call
  a module from a thread it created without adding a thread-entry hook, which
  this cut does not define. Re-entering a module from a callback is out of
  scope (there are no callbacks in this cut).

## Ownership, in one table

| what crosses | who allocates | who frees | how |
| --- | --- | --- | --- |
| scalar / `char` / `boolean` | nobody | nobody | by value |
| `string` argument | caller | caller | borrowed pointer+length, copied in by the stub |
| `string` return | module | caller | `tdm_<module>_free_str(tdm_str)` |
| `T[]` argument (`T` numeric) | caller | caller | borrowed pointer+length, copied in by the stub |
| `T[]` return | module | caller | `tdm_<module>_free_array(tdm_T_slice)` |
| `cstring` / `ptr` | whoever owns the address | that owner | passed through unchanged, never freed by the other side |
| callback parameter (`fn(...): R`) | the C host | the C host | the pointer is valid for the call only; the stub wraps it and invalidates the wrapper when the call returns |

### Callbacks

A C host can pass a function pointer to an export that annotates the
parameter with a function type. The C spelling is a function-pointer typedef
in the generated header, one per callback parameter
(`tdm_<module>_cb_<export>_<n>`), with the scalar and string parameter types
mapped by the table above:

- The callback's parameters are `i8`..`u64`, `f64`, `boolean`, `char`,
  `string` (borrowed `tdm_str` for the duration of the callback), `cstring` and
  `ptr`; its return is a scalar (`i8`..`u64`, `f64`, `boolean`, `char`) or
  `void`. Arrays and slices are not callback parameters, and a callback does
  not return a string, slice or pointer in this cut.
- The module calls the pointer synchronously during the export call, as many
  times as the Tandem code does, and the value it returns is an ordinary Tandem
  value in the module. The thread is the caller's.
- **A null callback is refused** before any Tandem code runs: the export
  returns its zero value and sets last-error to `callback argument '<name>' is
  null` (a Tandem caller sees an `Error` with that message).
- **The pointer is never retained past the call.** The stub wraps the pointer
  in a call-scoped Tandem function value and clears its target when the export
  returns; a Tandem function that stored the callback in a field or global and
  later calls it gets `ECALLBACK` ("a C callback is only valid during the call
  that received it") instead of a call into freed caller memory.
- A callback parameter is only an export-side type: an `extern module`
  declaration (the Tandem-to-module direction) refuses it, and an exported
  callback cannot be composed into a callback-returning callback.

## Out of scope for the first cut

- Generics and type parameters across the boundary; erased generics have no C
  spelling.
- Closures and function values in either direction except the call-scoped C
  function pointer above: no Tandem closure crosses to C, no callback is
  returned, stored or called from another thread, and no callback takes an
  array or slice or returns a string, slice or pointer.
- Class instances, records, object literals, interfaces, `Map`/`Set`, tuples,
  unions, `any`/`unknown`: no pointer to a GC object crosses, so none of these.
- Structs by value or by pointer (`repr(C)` records come later with their own
  note). Bitfields, unions, varargs.
- Cross-module GC references of any kind. That is the reason this boundary is
  safe to state in one sentence.
- `async`/promises, generators and coroutines as exports or parameters.
- Unloading (`dlclose`), hot reload, cross-platform transport of the `.so`
  itself (a `.so` is not a `.dylib`), and Windows (there is no Windows target).
- Exporting constants, and a `.tdi`/header file that a Tandem program could
  `import` instead of writing an `extern module` block. The block is the
  declared interface in this cut; a C host gets the generated `.h`.

## Where it plugs in

- `compiler/build.c` `build_library` is the `--shared` driver; a `--c-shared`
  sibling compiles the runtime IR as PIC, hidden, into the object and writes the
  header.
- `compiler/dynlib.c` owns the surface, its manifest text, the generated
  header and `tandem exports` (plain or `--json`); the C-ABI surface is a
  sibling of `DynSurface`, sharing the manifest reader shape.
- `compiler/irgen.c` `emit_export_wrapper` is the Tandem-ABI wrapper; the C-ABI
  stub is its sibling: convert C arguments into Tandem values, call the same
  target, convert the result out, inspect `tandem_exception_flag`, set or clear
  last-error.
- `compiler/parser.c` `parse_extern_decl` gains the `extern module … from … { … }`
  form; `compiler/analyze.c` typechecks calls; `compiler/types.c`
  `ann_to_string` supplies the signature text both sides compare.
- `runtime/hostmethods.h` gains `TDM_CABI_MAGIC "TDMCAB1"` and `TDM_CABI`
  (2 since the typed release entries and the named fixed entries).
- `runtime/cabi.c` holds the conversions, the per-thread last-error slot, the
  init flag and the release entries; the loader (manifest read, search order,
  `dlopen`, check) mirrors `runtime/dyn.c`.

## The first slice

The first cut is one vertical slice with nothing from the out-of-scope list:

1. `tandem build --c-shared` for exports of `i8`..`u64`, `f64`, `bool`, `char`,
   `string` and scalar slices (`i32[]`, `f64[]`, …); the `TDMCAB1` manifest,
   `<module>_init`/`_free`/`_last_error`, and `--c-header`.
2. `extern module <name> from "<path>" { … }` declaring those same types; lazy
   load, the manifest checks above, copy-in/copy-out, last-error → Tandem
   `Error`.
3. Proof: a case that fails before the change — a `.tdm` module built as a
   `.so`, loaded by a C host and by a Tandem host, called, with a returned
   string freed by the caller and the module mutating its own state afterwards
   to show the caller's copy is unaffected. Negative cases: a missing `.so`, an
   ABI number mismatch, and a declared signature that disagrees with the
   manifest.
4. Docs: `docs/dynamic-libraries.md` points at this note, and this page is the
   contract.
