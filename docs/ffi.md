# Calling C: the `extern` surface

Tandem can call functions in C libraries directly. The declaration is `extern`,
the signature is written in C types, and the call is a real C ABI call: the
compiler converts a Tandem value to the machine type the declaration names and
converts the answer back. Nothing is boxed on the C side.

This document is the contract. What it does not support is listed at the end,
so a program that hits a missing piece finds a written answer rather than a
mysterious link error.

## Declaring a function

```tdm
extern "m" fn cos(x: f64): f64;
extern "m" fn pow(x: f64, y: f64): f64;
extern "c" fn strlen(s: cstring): u64;

extern load "libopus.so.0" fn opus_strerror(err: i32): cstring;
```

- The string after `extern` is the library. The build passes `-l<name>` to the
  linker, and the name must be the one the linker knows (`m`, `z`, `sqlite3`,
  `opus`, ...). `"c"` means the C library, which every program already links
  against, and adds no flag. A path or soname is passed to the linker as a file
  with `--lib` instead (see Linking).
- `extern load "soname"` binds the symbol **on the first call** through
  `dlopen`/`dlsym`, so a program that never calls it never needs the library
  installed, and a missing library is a named error at the call site rather
  than an unresolved symbol at link time.
- The C symbol name is the name declared here. There is no renaming form yet.
- A declaration is only a declaration: it has no body and cannot be used as a
  value.

### The calling convention

The platform default only: System V AMD64 on Linux x86-64, and the ARM64
AAPCS64 (and x86-64 System V) on macOS. Both supported targets have exactly one
C convention, so there is no `conv` clause to write, and a library built with a
non-default convention (Windows `stdcall`, `fastcall`) cannot be called. Tandem
has no Windows target.

### C types

| Written | C type | Tandem value at the call |
| --- | --- | --- |
| `void` | `void` (return only) | `undefined` |
| `bool` | `_Bool`, one byte | `boolean` |
| `i8` `i16` `i32` `i64` | signed integers | `number` |
| `u8` `u16` `u32` `u64` | unsigned integers | `number` |
| `f32` `f64` | `float`, `double` | `number` |
| `cstring` | `char *`, NUL-terminated | `cstring` |
| `ptr` | `void *` | `ptr` |

Integers narrower than 64 bits are converted with a saturating conversion: a
number the type cannot hold clamps to the type's range instead of being
undefined behaviour. `i64`/`u64` pass through as a double's integer part, so
what survives a round trip exactly is the range a double holds exactly
(±2^53). A C `long` is `i64` on both supported targets.

## Calling it: `unsafe`

A call into C is only allowed inside an `unsafe { }` block:

```tdm
let y = 0.0;
unsafe {
  y = cos(0.5);
}
```

This is a marker, not a mode: an `unsafe` block is an ordinary block at run
time, and the requirement is checked statically. A program that tries to call a
C function outside one is refused by the checker with the declaration named:

```
'cos' is a C function: a call into C is only allowed inside an `unsafe { }` block
```

The point is that a reader can see where the language's guarantees end. Inside
the block the program is on its own: a wrong pointer, a buffer that is too
small or a lifetime that is too short is a C mistake with C consequences, and
the compiler will not catch it.

The same gate covers the C-string conversions: `cstr`, `cstrText` and
`cstrFree` produce, read and release a `cstring`, so they too are only allowed
inside an `unsafe { }` block. That is what keeps `cstring` and `ptr` values out
of safe code entirely.

```tandem-refused
const c = cstr("hello");
```

Inside `unsafe { }`, a `ptr` can also be held exactly as a `word` and turned
back into a pointer: `p as word` and `w as ptr`. Outside the block both are
refused, and a number never converts to `ptr`; an address is written as a word
first. A buffer's `getPtr(offset)` and `setPtr(offset, p)` read and write a
pointer-sized slot (eight little-endian bytes) with the same whole-offset
bounds checks as `getWord`/`setWord`, and are unsafe-only for the same reason.
This is how a runtime port reads a pointer field out of an object header or a
pointer slot in an array without adding address arithmetic.

## Strings across the boundary

A Tandem string is not a C string: it has a length, it may hold a NUL byte, and
its bytes are not NUL-terminated. The two conversions are explicit and they
name their owner:

| Call | Does | Who owns the bytes |
| --- | --- | --- |
| `cstr(s)` | allocates a NUL-terminated copy of the string | the caller, until `cstrFree` |
| `cstrFree(c)` | releases that allocation | — |
| `cstrText(c)` | copies the bytes up to the NUL into a new Tandem string | the result is an ordinary Tandem string |

- `cstr` refuses a Tandem string that holds a NUL byte: the C side would read a
  shortened copy, so the program is told instead.
- `cstrFree` refuses a `cstring` the library returned. Those bytes are the
  library's, and freeing them is how a double free gets written.
- A `cstring` that C returned as `NULL` is a `cstring` whose address is null;
  `cstrText` on it is refused rather than read.

Nothing else converts between the two. Passing a Tandem string where a
`cstring` is expected is a type error, and the fix is to write `cstr(s)`.

## Memory and ownership

The rule is one sentence: **Tandem owns only what Tandem allocated.**

- A buffer `cstr` allocated is the caller's until `cstrFree`.
- An address a C library returned (`cstring`, `ptr`) is the library's. Tandem
  keeps the number, passes it back unchanged, and never frees or scans it. What
  ends its life is whatever the library's own API says, called explicitly.
- An address the program passed *into* C (a `cstring`, a `ptr` from
  `malloc`) must outlive the call that reads it, and must not be freed while
  the library still holds it. Nothing checks this.
- No call allocates a Tandem object on the caller's behalf. The only allocation
  is the one `cstr` performs, on its own line, and the copy `cstrText` makes.

## Linking

| Where | What it does |
| --- | --- |
| `extern "z" fn ...` | adds `-lz` to the link command |
| `tandem build app.tdm --lib z` | adds `-lz` (or the file itself, when the argument contains a `/`) |
| `tandem build app.tdm --lib-path /opt/lib` | adds `-L/opt/lib` and records it in the binary's rpath |

A `--lib` path is how a static library is named: `--lib vendor/libfoo.a` puts
the archive on the link line. Every `--lib-path` directory is also passed to
the linker as an rpath entry (`-Wl,-rpath,<dir>`), so the binary runs where it
was built without `LD_LIBRARY_PATH`.

A library that is absent at build time fails the link with the linker's own
message naming it (`cannot find -lz`). A library that was linked and is absent
at run time is reported by the dynamic loader before `main` runs, naming the
library (`libz.so.1: cannot open shared object file`). A library loaded with
`extern load` is reported at the first call, as a Tandem error naming the
library and the symbol, and can be caught.

## What is not supported yet

- Variadic C functions (`printf` and friends). Every parameter must be named.
- Structs by value and by pointer, `repr(C)` layout, bitfields. In progress;
  until it lands, pass an opaque `ptr` from a C constructor instead.
- Function pointers and callbacks from C into Tandem (a context pointer and a
  Tandem function), which is what an event-driven C library needs.
- A byte-buffer type with a length in and out (`opus_encode` style). A Tandem
  `number[]` is 8 bytes an element, so it is not a byte buffer and passing it
  as one would be silently wrong.
- Renaming a symbol (`extern "z" fn ... as ...`), and declaring a C global
  variable.
