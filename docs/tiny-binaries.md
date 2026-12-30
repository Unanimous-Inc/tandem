# Tiny executables (v5.1, own-backend core default)

The tiny writer is the **own backend's default output for core-tier programs**.
`tandem build --backend own --no-std prog.tdm -o prog` (or `--tiny` on any
core program) now writes a freestanding ELF64 executable directly: no linker,
no libc, no runtime, no section headers, and one `PT_LOAD` segment for the
whole image. `--tiny` stays accepted and is a no-op where this is already the
default.

```sh
tandem build --backend own --no-std prog.tdm -o prog
tandem build --tiny prog.tdm -o prog        # accepted compatibility switch
```

Programs that need more than a bare single-segment ELF are never failed silently:
std and alloc tiers, or a platform other than Linux x86-64, automatically take
the full build path (the LLVM or own rich output). If the tiny lowering cannot
represent a core program, the build prints `tiny layout unavailable` and falls
back to the full binary. The explicit `--backend llvm` path is unchanged by
this change.

## Measured sizes (before and after)

Measured on beasted (Linux x86-64), 30 December 2026:

| program | before: `--backend own` normal | after: own-backend default | LLVM default (unchanged) |
| --- | ---: | ---: | ---: |
| `#![no_std] fn main(): i64 { return 42; }` | 6,568 | **80** | 15,808 |
| `writeByte` hello (`hello\n`, six calls) | failed (`t_core_write_byte` unresolved) | **384** | 15,896 |
| `gcd(1071, 462)` core program | 7,384 | **600** | 15,840 |
| std `println("hello")` | 2,230,808 | **2,230,808** (rich fallback) | 2,230,808 |

Running outputs: the 80-byte exit binary returns 42; the 392-byte hello prints
`hello` and exits 0; the 536-byte gcd binary returns 21, the same as the normal
build; the std program still prints `hello` through the full runtime. The tiny
files have `readelf -S` report `There are no sections in this file.` and `size`
reports 0 for text/data/bss on the general tiny files.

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

The constant-exit test runs before the optimisation passes, so inlining a
helper into `main` cannot turn the entry into a multi-block form and push the
binary off the 80-byte floor.

For a constant-exit program the writer (`tiny_write_exit_only` in
`compiler/tiny.c`) overlaps the program header with the ELF header at offset
`0x18`. The shared 40 bytes bring the file to the known **80-byte ET_EXEC
floor** (64 + 56 - 40), and the code uses the free `e_ident` padding plus the
three magic bytes as REX prefixes for `mov al, 231; mov dil, status; syscall`.
The theoretical ET_DYN form is 73 bytes, but it fixes the entry point at the
start of the file and needs an extra jump past the headers; ET_EXEC is used
here because it needs no relocations and is the smallest form the writer can
produce for arbitrary exit statuses.

The hello program is 384 bytes because every `writeByte` call is ordinary
core-tier code plus the shared syscall stub in `.text`; it cannot drop into
the 80-byte header-overlap layout because its instructions and message do not
fit there. Its floor is the 120-byte header plus its code, and the remaining
bytes are the six write call sequences, the `_start` stub and the `writeByte`
stub.

## What the freestanding path does about the platform

- **libc:** not linked. The `_start` stub, the `writeByte`/`readByte` stubs and
  the exit use direct Linux syscalls. There is no malloc, no libc startup and
  no dynamic loader.
- **argv and envp:** the stub does not read the initial process stack, so the
  core tier has no argv surface, matching its no-std contract. Programs that
  need `argv`, environment or the std host are std-tier and get the full
  build automatically.
- **dynamic linking:** static `ET_EXEC` with one `PT_LOAD`; no `PT_INTERP`, no
  `PT_DYNAMIC`, no relocation table and no section headers.
- **panic messages:** the core tier has no formatted panic; an arithmetic trap
  is the program's own problem and failure is reported through its exit status.
  Richer tiers keep the runtime's panic and diagnostic text because they fall
  back to the full build path.
- **LLVM path:** this PR does not change the explicit `--backend llvm` default
  binary. Making the LLVM default emit tiny core binaries would require either
  routing LLVM-compiled programs through the own IR/own writer or adding an
  equivalent single-segment writer on the LLVM side; std/alloc LLVM binaries
  also need the runtime port before they can be reduced.

## Testing

`tests/tiny.sh` checks the 80-byte exit floor and its exit status, the hello
output and byte bound, no section headers, the gcd program against its normal
build, the own-backend default, `--tiny` as an accepted core switch, the
std-tier fallback (including `--tiny` on std) and that the explicit LLVM core
path still builds its full binary.
