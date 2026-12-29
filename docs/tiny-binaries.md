# Tiny executables (`--tiny`, v5.1)

`--tiny` is a **v5.1 feature, off by default**. `tandem build --tiny` takes a
core-tier (no-std) program and writes a freestanding ELF64 executable directly:
no linker, no libc, no runtime, no section headers, and one `PT_LOAD` segment
for the whole image.

```sh
tandem build --tiny prog.tdm -o prog
```

The normal `tandem build` path is unchanged. `--tiny` uses the own backend and
requires `#![no_std]` or `--no-std`; a std or alloc program is refused with the
core tier named.

## What the file contains

The general layout (`tiny_write_executable` in `compiler/tiny.c`) writes:

- the 64-byte ELF64 header;
- one 56-byte `PT_LOAD` program header, offset 0, one segment at `0x100000000`;
- `.text`, `.rodata`, `.data`, and `.bss` (`p_memsz` only) concatenated into
  that one segment, with the ELF header and program header as the only
  overhead and no page padding between sections;
- no section header table, so `size` reports zeros and `readelf -S` says
  `There are no sections in this file`.

A tiny `_start` stub calls the program's `main` and exits with the low byte of
its return value through syscall 60. `writeByte` and `readByte` compile to
direct `read`/`write` syscalls in the same segment.

## Measured sizes

Measured on beasted (Linux x86-64) on 29 December 2026:

| program | tiny bytes | normal `tandem build` bytes | runs |
| --- | ---: | ---: | --- |
| `#![no_std] fn main(): i64 { return 42; }` | **80** | 15,808 | exits 42 |
| `writeByte` hello (`hello\n`, six calls) | **392** | 15,896 | prints `hello`, exits 0 |
| `gcd(1071, 462)` core program | **536** | 15,840 | exits 21 (same as the normal build) |

The exit-only case returns 42 with a file of 80 bytes: the ELF header and
program header share bytes, and the entry instruction stream runs through the
mandatory `\x7fELF` magic as REX prefixes.

## Where the floor comes from

The hard pieces of an ELF64 executable on Linux are:

- the ELF header, 64 bytes;
- one program header table entry, 56 bytes;
- a load segment that maps the code and data.

That is **120 bytes** before a single instruction of program code, and a
general program cannot use less: its code and constants cannot be packed into
the header fields. `tiny_write_executable` in `compiler/tiny.c` decides this
layout and starts `.text` immediately at offset 120 when no `.rodata` precedes
it; its `p_filesz`/`p_memsz` are the real end of the data, with no 4 KiB
padding.

For a constant-exit program the writer (`tiny_write_exit_only` in
`compiler/tiny.c`) overlaps the program header with the ELF header at offset
`0x18`. The shared 40 bytes bring the file to the known **80-byte ET_EXEC
floor** (64 + 56 - 40), and the code uses the free `e_ident` padding plus the
three magic bytes as REX prefixes for `mov al, 231; mov dil, status; syscall`.
The theoretical ET_DYN form is 73 bytes, but it fixes the entry point at the
start of the file and needs an extra jump past the headers; ET_EXEC is used
here because it needs no relocations and is the smallest form the writer can
produce for arbitrary exit statuses.

The hello program is 392 bytes because every `writeByte` call is ordinary
core-tier code plus the shared syscall stub in `.text`; it cannot drop into
the 80-byte header-overlap layout because its instructions and message do not
fit there. Its floor is the 120-byte header plus its code, and the remaining
bytes are the six write call sequences, the `_start` stub and the `writeByte`
stub.

## Testing

`tests/tiny.sh` checks the 80-byte exit floor and its exit status, the hello
output and byte bound, no section headers, the gcd program against its normal
build, and the refusal of a non-core tier.
