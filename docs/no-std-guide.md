# The no-std guide: a core binary from an empty directory

This guide takes a reader from an empty directory to a running core-tier
binary, with the raw-syscall I/O path and the small size it buys. The core
tier is the no-std tier from [no-std.md](no-std.md): scalar values, locals and
globals, functions, arithmetic, comparisons and control flow, with no runtime,
no arena and no collector behind them.

## 1. Build and run the smallest program

Use a directory that contains nothing else:

```sh
mkdir hello-core && cd hello-core
```

Write a file whose first line declares the core tier:

```tandem
#![no_std]

fn main(): i64 {
  return 7;
}
```

Build it with the tier flag, and run it:

```sh
tandem build --no-std hello.tdm -o hello
./hello
echo $?            # 7
```

`#![no_std]` in the file and `--no-std` on the command line say the same
thing. The stricter of the two wins, so a file marked `#![no_std]` stays core
even if a build script passes `--tier std`.

## 2. Read stdin and write stdout with no std

The core tier has no `print`, no `println`, and no strings. Its two raw I/O
builtins are byte-sized:

- `readByte(): i64` reads one byte from stdin (fd 0), returning `0..255`, or
  `-1` at end of input or on an error.
- `writeByte(byte: i64): i64` writes one byte to stdout (fd 1), returning `1`,
  or `-1` on an error.

A complete echo program is:

```tandem
#![no_std]

fn main(): i64 {
  while (true) {
    const c: i64 = readByte();
    if (c < 0) break;
    if (writeByte(c) != 1) return 1;
  }
  return 0;
}
```

Save it as `echo.tdm`, build it, and feed it text:

```sh
tandem build --no-std echo.tdm -o echo
printf 'hello from core\n' | ./echo
```

On Linux x86-64 the two builtins lower to the raw `read` (syscall 0) and
`write` (syscall 1) instructions in the generated program: there is no C
runtime call between the program and the kernel. Other hosts fall back to the
platform's `read`/`write` entry points from the startup library. Either way
the binary contains no Tandem runtime, no `tandem_` symbol and no allocator.

## 3. Start-up and the panic path

**Start-up.** The compiler emits the C entry point `main` itself: top-level
statements run first, then the program's `main` function runs, and its return
value becomes the process exit status. The only other code in a native core
binary is the platform's C start-up glue (`_start`, which calls `main` and then
exits). There is no `tandem_init`, no root registration, no collector and no
heap set-up. The `tools/measure-core-io.sh` table counts zero `tandem_` symbols for that reason.

**Panic path.** The core tier has no formatted panic and no exceptions. A
program that reaches an invalid operation traps at the instruction: an
integer division by zero, for example, ends in the platform's arithmetic trap
(`SIGFPE`, shell status 136 on Linux), with no Tandem message. `readByte`
reports end of input and a failed read as `-1`; `writeByte` reports a failed
write as `-1`. A program that wants a clean status returns a non-zero value
from `main`, as the echo program does when `writeByte` fails.

## 4. Size table

Measured on beasted with `TANDEM_CC=/usr/bin/clang-23` on 28 Dec 2026 using
`tools/measure-core-io.sh` (`tandem build --no-std`, no runtime objects):

| program | binary bytes | tandem_ symbols |
| --- | ---: | ---: |
| hello | 15,816 | 0 |
| echo | 15,896 | 0 |
| upper | 15,896 | 0 |

The hello program is the guide's first program; echo and upper are the raw
stdin/stdout programs (upper is the case that upper-cases ASCII while echoing).
The core tier's entire binary is the program plus the platform's start-up glue.

## 5. Reading more

The exact tier rules, the module-tier table and the alloc-tier collections
surface are in [no-std.md](no-std.md). The wasm target's use of the same tiers
is in [wasm-playground.md](wasm-playground.md).
