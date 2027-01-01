# Without LLVM: Tandem's own backend

**Status: this is the v5 plan, and its first five stages are under way.** The
document landed as a design on 29 December 2026 with the calendar that none of
its code stages start before v4.14 ships; Shahzain ordered S1 to S4 done the
same day, and then brought runtime-in-Tandem forward as S5, which also started
that day, so that calendar no longer holds. Section 9 carries a status beside
every stage, and a stage reads `landed` there only when its own gate has passed
in this tree. Everything described under "Where the compiler is today" is what
actually compiles on `main` until then.

## The decision

Tandem's compiler is going to be ours end to end: our own IR, our own x86-64
machine-code generator (arm64 after), and our own ELF and Mach-O writer. clang
and LLVM leave the tree and the release.

Two things stay, by Shahzain's correction of the same morning:

- **LLD stays and is bundled.** The link path may be lld while the compiler is
  built, and lld remains the fallback afterwards.
- **Our own linker is a second, parallel effort**, in `Unanimous-Inc/tandem-ld`
  (thread `jam_01MAZHJWR6NP76FBDJC5MNNW4X`). It is a real later stage of this
  plan. It is designed for what Tandem emits -- one object format, our runtime,
  no general archives -- parallel from the start, judged by the link time of a
  real Tandem program on `beasted`, and the bar is mold's and LLD's published
  numbers: the fastest, not one of the fastest. Whoever is fastest on the
  published benchmark wins the default.

The plan below is ordered so every stage can land on `main` green by itself.
Nothing here is a rewrite of the front end: the lexer, parser, type checker,
semantics, module system, tagged value encoding (`runtime/layout.h`) and the
runtime ABI are kept.

## Where the compiler is today

At `216b3fb1f926878d8181ccb34080a083ff2a3d0a25d22943d5dcec4aa109b999`
(29 December 2026):

```
source -> lexer.c -> parser.c -> analyze.c/types.c -> irgen.c (LLVM IR text)
       -> clang -c (one object per partition) -> clang + ld.lld (final link)
```

- `compiler/` is 45,735 lines across `*.c` and `*.h` (39 files). The pieces
  this plan replaces are `compiler/irgen.c` (10,739 lines, which emits textual
  LLVM IR) and the toolchain half of `compiler/build.c` (1,735 lines: `TANDEM_CC`,
  `TANDEM_TOOLCHAIN`, `TANDEM_LD`, `probe_environment`, `runtime_ir`,
  `linker_name`, the `clang`/`llvm-link`/`llc` argv builders).
- `irgen.c` partitions a program into one IR module per core (up to 16,
  `backend_jobs` in `build.c`), emits LLVM IR text, and `build.c` compiles each
  partition with `clang -O3 -c`. The runtime -- 48 `.c` files and 11 `.h`
  files, 60,452 and 18,877 lines -- is compiled by clang to LLVM IR at `-O1`
  (`-S -emit-llvm`), cached by content hash under `~/.cache/tandem/runtime-*`,
  merged into partition 0 with `llvm-link`, then the objects are linked by
  `clang` driving `ld.lld`.
- Every compile also runs four clang probes at compile time
  (`probe_environment`): sqlite3, zstd, lzma headers and a test link through
  lld.
- Other paths that call clang today: `build_wasm` (`--target=wasm32-wasip1`),
  `build_library` (`--shared`), `build_core`/`build_alloc` (the no-std tiers),
  `emit_assembly` (`tandem asm`), and `tandem repl`, which compiles one binary
  per line. The own `--c-shared` path compiles a generated C boundary unit and
  links it with the own linker.
- The own backend's pieces are arriving in the tree ahead of the switch:
  `compiler/ir.h`/`compiler/ir.c` (the S1 typed SSA IR, with `tests/ir-tests.sh`),
  `compiler/x64.c`, `compiler/x64_lower.c`, `compiler/x64_abi.c`,
  `compiler/x64_sse.c`, `compiler/x64_rt.c`, `compiler/x64_eh.c`,
  `compiler/x64_coro.c` and `compiler/x64asm.c`. `build` accepts
  `--backend=own` and still defaults to `llvm`; `tandem ir` still prints LLVM
  IR and plain `tandem asm` still prints clang's assembly at this head.
- The release ships the compiler side of LLVM: `.github/workflows/release.yml`
  installs `clang-18 lld-18 llvm-18` and copies `clang`, `ld.lld`,
  `llvm-link`, `llc`, `libLLVM.so.18.1`, `libclang-cpp.so.18.1`, the clang
  resource headers and their licence texts into `toolchain/`;
  `packaging/aur/PKGBUILD` carries no clang dependency (`depends=('gcc')`),
  and its comments, `packaging/deb/build.sh`, `packaging/appimage/build.sh`
  and `install.sh` copy and look for that directory.

## 1. Our IR

The compiler gets its own intermediate representation, in
`compiler/ir.h`/`compiler/ir.c`, built in memory and printable as text
(`tandem ir`, the way `tandem ir` prints LLVM IR today). The text form is
canonical so the verifier and the code generator can be tested on it directly.

**Shape.** Typed SSA over a flat list of basic blocks per function. Every value
is a numbered virtual register with a type. The types are the ones the language
already has: `void`, `i1`, `i8`, `i16`, `i32`, `i64`, `f64`, and `ptr`.
Signedness is an operation property (`sdiv`/`udiv`, `slt`/`ult`), the way
`compiler/types.c` already carries width and signedness separately.

The instructions are the dozen families the current lowering needs, in our
vocabulary:

- constants and arithmetic: `const`, `add`, `sub`, `mul`, `sdiv`, `udiv`,
  `srem`, `urem`, `and`, `or`, `xor`, `shl`, `lshr`, `ashr`, `fadd`, `fsub`,
  `fmul`, `fdiv`, `frem`, `neg`, `fneg`;
- comparisons: `icmp <pred>`, `fcmp <pred>`;
- conversions: `trunc`, `zext`, `sext`, `sitofp`, `uitofp`, `fptosi`, `fptoui`;
- memory: `load`, `store`, `gep` (byte offset), `global` (address of a
  module symbol), `memcpy`, `memset`;
- control: `br`, `condbr`, `switch`, `ret`, `unreachable`, `phi`;
- calls: `call` (known target) and `calli` (computed function value), with an
  explicit signature. Calls carry `pure` only for the handful of functions that
  are actually pure (`llvm.sqrt` is the only one today); everything else is
  effectful and ordered;
- runtime edges: allocation calls are marked as the collector's safepoints.

There are no aggregate SSA values: structs, arrays and strings stay memory
layouts behind pointers, exactly as they are today, so `runtime/layout.h` and
the object layouts it shares with the runtime do not change.

**What is kept from `irgen.c`.** The decisions, not the syntax:

- tagged i64 values (`TAG_IMM`/`TAG_PTR` and the oven encoding shared with
  `runtime/tandem.h`), raw `f64` only where the static type is `f64`, boxing at
  the boundary to anything dynamic;
- field slots named to the optimiser as non-overlapping (`MK_FIELD`, TBAA
  fields), same layouts;
- direct calls for functions the compiler can see, module initialisers and the
  dependency-order entry (`tandem_entry`);
- the inline rule from #632: a leaf function with one call site is inlined;
- the partition scheme and the runtime symbol declarations.

**What changes.** The IR is not LLVM text, and it drops LLVM's machinery:
alloca-based locals are promoted in our own local-promotion pass
(`compiler/opt_promote.c`) instead of mem2reg; reference-capable slots stay
memory so the collector's stack map keeps their root, and a slot whose
promotion would need a self-referential phi arm stays a slot; TBAA metadata, `noundef`/`nocapture`-style attributes, opaque-pointer
GEP chains and `-O3`-level LLVM passes are gone. The passes are ours, each
optional and separately measured, in this order:

1. local promotion (address-taken slots stay slots);
2. constant folding and branch folding;
3. leaf inline (the #632 rule, now in our IR: `compiler/opt_inline.c`, knob
   `TANDEM_OPT_INLINE`, measured in `docs/optimization-register.md`);
4. small dead-code elimination and unused-block removal;
5. copy propagation / redundant load elimination within a block;
6. later, as the table asks for it: range-based bounds-check elision,
   integer loop-counter width narrowing, and strength reduction.

**The pipeline.** `compiler/opt.h` and `compiler/opt.c` run the passes in that
order as six separately owned units (`compiler/opt_promote.c`, `opt_fold.c`,
`opt_inline.c`, `opt_dce.c`, `opt_bounds.c`, `opt_narrow.c`), each behind a
weak hook so it compiles and lands on its own. `-O0` runs none, `-O1` runs
promote, fold and dce, and `-O2`/`-O3` run all six. Every pass is switchable:
`TANDEM_OPT_PASSES=fold` replaces the level's set for one run (`all` keeps it,
`none` clears it), and `TANDEM_OPT_TRACE=1` writes one line per pass plus a
summary to stderr naming which passes ran and which changed the module, so a
measurement can attribute a delta to one pass. The pipeline is defined ahead
of its pass units: a pass whose unit is not linked in is recorded as not
implemented and skipped.

**The verifier.** `verify()` runs after emission and before any pass or code
generator, and `tandem ir --verify` runs it on text input. Lowering prunes
blocks unreachable from the entry before that first verification: a loop whose
body always returns can still leave update and exit blocks behind, and their
operands would otherwise fail the dominance check in code that can never run.
The shared `ir_remove_unreachable_blocks` helper also backs the fold and DCE
passes. It refuses with a
named diagnostic when: a value is used before its definition or outside its
dominance; a `phi`'s incoming count does not match the predecessor list; a
block does not end in exactly one terminator or has instructions after it; an
operand's type does not match what the instruction requires; a call's argument
count or types do not match the callee signature; a `load`/`store` has an
alignment larger than its width; a local slot is created outside the entry
block; a referenced global is undeclared. The refusals are cases in the
codegen block (2500-2519) with the IR text attached.

## 2. x86-64 code generation

One emitter, `compiler/x64.c`, from our IR to x86-64 assembly or machine code.
It starts with the smallest slice that runs a real program and grows until the
whole suite passes through it.

**The first slice.** Integer core, `core` tier only: functions and direct
calls, i64 arithmetic and comparisons, `if`/`while`/`break`/`continue`,
locals, globals, `return`, `exit`. What it must run: the core-tier cases
`tests/no-std.sh` builds today, including `examples/01-hello.tdm` compiled at
the core tier. A second slice adds `f64` (SSE2), then the tagged value and
memory model (fields, arrays, strings through the runtime), then the runtime
ABI in full: calls, varargs, closures and indirect calls, heap allocation with
collector stack maps, exceptions (`setjmp`/`longjmp` already in the runtime),
coroutines (context switch over a saved `rsp`), and the C-ABI entry points
`tests/cabi.sh` needs.

**ABI.** x86-64 System V as the platform defines it: arguments in
`rdi, rsi, rdx, rcx, r8, r9` and `xmm0`-`xmm7`, integer return in `rax`,
float return in `xmm0`, 16-byte stack alignment at every call, `rbx`, `rbp`,
`r12`-`r15` callee-saved. The runtime is C with the same ABI, so every
`tandem_*` call is an ordinary SysV call; variadic runtime functions get `al`
set to the number of SSE argument registers. The red zone is not used.
TLS for the collector's thread state goes through `%fs`.

**Register allocation.** Two steps, both in the same emitter:

1. **Frame-slot backend** (`-O0`, and the default for the first slice): every
   virtual register gets a frame slot; code is emitted with two scratch
   registers and `mov`/`op`/`mov` around each instruction. Correct, simple, and
   the oracle the allocator is tested against.
2. **Linear-scan allocator** over virtual-register live intervals on the
   reverse-postorder numbering, with the fixed registers (argument registers,
   rax/rdx for mul/div/shift, scratch) reserved and callee-saved registers
   assigned across calls; spill slots when a value has no register. No graph
   colouring in the first version. `-O2` and `-O3` turn on the linear scan and
   the IR passes above; `-O0` stays the frame-slot oracle.

Instruction selection is per IR instruction with a small pattern table: immediate
forms (`add rax, imm32`, `cmp`, `test`), scaled-index addressing for array
and field loads (`[base + index*scale + disp]`), `setcc` to materialise a
comparison, `jcc` fused with `icmp` + `condbr`, `idiv` for division, `ucomisd`
and its branch for `fcmp`. No instruction scheduler at first: blocks are
emitted in IR order and every memory operation stays ordered relative to calls
and to loads/stores it may alias.

**How semantics stay pinned.** The own backend runs the same suites as the
LLVM path before it is allowed to replace it, in this order: the case files
under `tests/cases/` (`tests/run.sh`), `tests/differential.sh` against the
reference interpreter, `tests/negative.sh`, `tests/cabi.sh`, `tests/no-std.sh`,
`tests/gc-tests.sh` and `tests/guard-tests.sh`, then `tests/docs.sh`. Until the
switch, `--backend=llvm|own` selects the path; after it, the LLVM path is
deleted rather than kept as a fallback, per the decision above.

## 3. Object files: ELF64 first, then Mach-O

**ELF64 (x86-64).** `compiler/elf.c` writes relocatable objects directly from
the emitter's sections and symbols. Sections: `.text`, `.rodata`, `.data`,
`.bss`, `.symtab`, `.strtab`, `.shstrtab`, `.rela.text`, `.rela.data`,
`.rela.rodata`, `.note.GNU-stack` (non-executable stack), and the optional
`.debug_*` sections behind `-g`. Symbols: local and global, with
`STT_FUNC`/`STT_OBJECT`/`STT_SECTION`, sizes and `STB_WEAK` for the few weak
runtime hooks. Relocations emitted: `R_X86_64_64` for data pointers,
`R_X86_64_PC32` / `R_X86_64_PLT32` for PC-relative references and calls,
`R_X86_64_32` and `R_X86_64_32S` for absolute 32-bit operands, and the GOT
forms (`R_X86_64_GOTPCREL` / `R_X86_64_REX_GOTPCRELX`) when `-fPIC` shared
objects need them. Sections are aligned to 16 bytes (functions) and 8 bytes
(data); symbol offsets and the rela addends are computed from the same layout
the emitter used, so a mismatch is caught by the verifier.

**Tested by its own reader.** `compiler/objdump.c` (the `tandem objdump`
command, or `tandem objects --dump`) is a small ELF64/Mach-O reader that
prints the header, sections, symbols and relocations in a stable text form.
The object writer's test compiles a fixture with the own emitter, dumps the
object with `tandem objdump`, compares sections/symbols/relocations against
the same fixture assembled by the C toolchain (`readelf -S -s -r` is the
cross-check in the test script, not used by the compiler), links the own object
with `ld.lld`, runs the result and compares its output with the same program
built through the old path. That is the only proof that the ELF is real: a
reader that only agrees with its writer proves nothing.

**Mach-O 64.** `compiler/macho.c` is the counterpart of `compiler/elf.c` for a
64-bit arm64 relocatable object: the `mach_header_64`, one `LC_SEGMENT_64` per
segment with its `section_64` entries, `LC_SYMTAB`, `LC_DYSYMTAB` (the local,
external-defined and undefined symbol ranges) and `LC_BUILD_VERSION`
(`minos`/`sdk` 14.0, macOS), `nlist_64` symbols ordered locals first and the
string table, with the section data aligned to each section's alignment. It
takes a section/symbol set directly, so it does not depend on the arm64
encoder; `tandem objdump <file.o>` reads the result back with the same dump the
ELF path uses (`tandem objdump --write-macho-fixture <path>` writes the
built-in fixture), and `tests/macho-writer.sh` checks every header field,
command, section, symbol and relocation of that object byte for byte. The
fixture uses `__TEXT,__text`, `__DATA,__const` and `__DATA,__data` with local,
global, weak and undefined symbols. `compiler/arm64_macho.c` connects the arm64
code generator to this writer: function words go to `__TEXT,__text`, IR
globals to `__DATA,__const` or `__DATA,__data`, call and page operands become
`BRANCH26`/`PAGE21`/`PAGEOFF12` relocations, and symbolic data pointers become
`UNSIGNED` entries; `tests/arm64-macho.sh` checks the hello object through
`tandem objdump`. `compiler/macho_exec.c` writes the matching arm64
`MH_EXECUTE` layout (`__PAGEZERO`, `__TEXT`, `__DATA`, `__LINKEDIT`, `LC_MAIN`,
internal relocation resolution and an ad-hoc `LC_CODE_SIGNATURE` stub), and
`tandem build --target arm64-darwin` emits it from canonical IR;
`tests/arm64-macho-exec.sh` checks the bytes and the `tandem objdump` view.

**Mach-O relocations.** Each section carries its own relocation entries at
`reloff`, sorted by address (stable, so a `SUBTRACTOR` keeps its place before
the `UNSIGNED` it pairs with) and counted by `nreloc`. The arm64 forms are
`ARM64_RELOC_BRANCH26` for calls and `b`, `ARM64_RELOC_PAGE21` and
`ARM64_RELOC_PAGEOFF12` for `adrp` and the `add`/`ldr` page offset,
`ARM64_RELOC_UNSIGNED` for pointer slots and `ARM64_RELOC_SUBTRACTOR` for a
difference of two symbols. A non-scattered entry names a symbol index
(`r_extern` 1) or a 1-based section ordinal (`r_extern` 0); the scattered form
(`r_scattered` 1, `r_value`) is written when asked but ld64 refuses it on
arm64, so the emitted objects use the non-scattered form.

**Relocations, codegen and linking later.** `ARM64_RELOC_POINTER_TO_GOT`,
classic non-lazy pointer bindings for the first slice, then linking through
`ld64.lld` (the bundled LLD already handles Mach-O). This stage comes after the
x86-64 ELF path passes the suite, and macOS CI (`macos-15-intel`, then an arm64
runner) runs the same cases with the own writer.

## 4. Linking

**What the plan recommends, and what is already decided.** LLD is the bundling
answer: it stays in the release, it is what `build` drives while the compiler
is being built from scratch, and the final link asks it for
`--export-dynamic` and the library flags the program declares. The bundled
`ld.lld` is still an LLVM binary (on Linux it loads `libLLVM.so` and the
`liblld*.so` modules), so the release keeps that dependency and only that
dependency from the toolchain.

The own linker is a real stage of v5, not a replacement for the plan being
built elsewhere. `Unanimous-Inc/tandem-ld` (thread
`jam_01MAZHJWR6NP76FBDJC5MNNW4X`) builds it in parallel with this backend. The
target design is narrower than a general-purpose linker because Tandem only
ever emits one shape:

- one ELF64 object format (Mach-O later), objects produced by *our* writer, so
  the relocation set is the one in section 3 and nothing else;
- our runtime is linked from the object files the compiler emits, not from
  general-format archives, and there is no `-l:` / archive-index machinery to
  implement beyond the runtime's own members;
- parallel from the start: the input set is small and fixed, so section
  layout, relocation and symbol resolution can be divided before any output is
  written.

**The benchmark that decides.** Both efforts are measured the same way: link
time of a real Tandem program on `beasted`, the same object set the compiler
emits, the same libraries, with lld, mold, gold, bfd and the own linker built
on the box. The published mold/LLD numbers are the bar ("the fastest, not one
of the fastest"). The baseline numbers measured for this plan, and the command
that produced them, are in section 8; the own linker replaces the default only
when it beats the other four on that benchmark and passes every linked binary
in the suite. Until then LLD is the default and the fallback.

The C runtime and std must also be built when clang is gone; that is the next
section, and it is the part that decides what "no LLVM" costs in build time and
release size.

## 5. The runtime and std without clang: what the tree forces

The runtime is not a C library that happens to be nearby; it is Tandem's
semantics. At `216b3fb1` it is 48 C files (60,452 lines) and 11 headers
(18,877 lines). It is compiled from source on the machine, by clang, on first
use. If clang goes and nothing replaces it, every Tandem compile fails at the
runtime, not at the user's code.

What the tree actually requires of its C-to-Tandem replacement, from reading
the runtime:

- C11 + POSIX headers across the 48 files: `<stdlib.h>` in 47 of them,
  `<string.h>` in 44, `<stdio.h>` in 24, `<unistd.h>` in 16, `<math.h>` in 14
  and `<errno.h>` in 13; sockets, pthreads, `dlopen`/`dlsym` (5 files),
  `setjmp`/`longjmp` (5), `va_list` varargs (3), `poll` (6), `ioctl` (5),
  `dirent` (4), `mmap` (2);
- machine-dependent code in `runtime/coro.c`: the coroutine stack switch is
  inline assembly (four `__asm__` blocks across its x86-64 and Apple arm64
  branches, with a wasm path for wasm32);
- optional system libraries linked when present: sqlite3 (`runtime/sqlite.c`),
  zstd (`runtime/zstd.c`), lzma (`runtime/xz.c`), zlib for gzip
  (`runtime/gzip.c`);
- the compiler's own C sources (`compiler/`, 45,735 lines) are built by a C
  compiler at build time; that build step is not part of the user's compile.

**The three candidates, and the recommendation.**

1. **Port the runtime to Tandem.** The end state the decision implies: one
   language, our compiler, no C compiler in the release. The language already
   has raw buffers (`memory.alloc`/`read`/`write`), C ABI calls (`extern`, the
   C-ABI module surface), structs and arrays, and the runtime's collector and
   string representations are already Tandem values. The parts that need care
   are the inline-assembly context switch in `coro.c` (one small assembly stub
   stays, emitted by our own assembler path), `va_list` at the C ABI boundary,
   and the host surfaces that call libc through FFI. This is the largest piece
   of v5 and it is why the stage list gives it its own stage with a file-by-file
   differential: each ported file is compiled into the same program beside its
   C twin and the same cases must give identical output.
2. **A C-subset compiler of our own.** A second language front end (preprocessor,
   C11 types, structs, pointers, varargs, attributes, inline asm, header
   parsing for POSIX and the three optional libraries) for 60k lines of
   already-written C. It would be bigger than the Tandem compiler's own backend
   and would make the tree carry two compilers forever. Rejected.
3. **Keep a non-LLVM C compiler (gcc/tcc).** It breaks the point of the
   decision: either the user's machine must have a C compiler and dev headers,
   or the release bundles one, which is the same toolchain directory with a
   different name. Rejected as the end state.

**Interim.** While the runtime port is in progress the release builds the
runtime objects once, in release CI, and ships them per platform instead of
compiling C on the user's machine. That is a release packaging change, is
reversible, and it lets the clang-free user machine be tested before the whole
runtime is in Tandem. The compiler's own build stays a C build until stage 5;
the no-clang promise is about *using* the compiler, and the CI job in section 6
proves it with no C compiler on PATH.

**What is deliberately not covered.** `tandem wasm` compiles with clang against
a wasi-libc sysroot, and `tandem asm` prints clang's assembly. When clang goes,
`tandem wasm` stops being built from source until there is an own wasm backend
(a separate later decision); the playground keeps its finished modules.
`tandem asm` is replaced by our emitter's own assembly listing in stage 2.

## 6. Tests that prove no clang and no LLVM on the machine

Three checks. The script and its CI job are in the tree from 29 December 2026
as the S5 landing gate; the script fails on main while clang still compiles
the runtime, so the job lives in a dispatch-only workflow and is not a check
on ordinary pull requests until the runtime port lands. The stage's landing PR
moves the job into `ci.yml` and adds it to `build + test`'s needs. The named
refusal arrives with the stage that adds the diagnosis command.

- **`tests/no-toolchain.sh`.** Creates a directory whose `clang`, `clang-23`,
  `cc`, `gcc`, `llvm-link`, `llc`, `ld.lld` and `ld.gold` are executable stubs
  that append their path to a marker file and exit 97. It prepends that
  directory to `PATH` (and unsets `TANDEM_CC`, `TANDEM_LD`, `TANDEM_TOOLCHAIN`,
  `TANDEM_RUNTIME`, along with `TANDEM_BACKEND`, `TANDEM_LINKER` and `TANDEM_LLD`), then runs
  `tandem build --backend=own` on a std program and a `--no-std` core program
  (the flag drops when S4 flips the default), runs both, and checks their
  output. A freestanding tiny ELF from the own backend has no dynamic section
  and is accepted as free of LLVM libraries. The test fails if the marker file exists, printing the
  first stub path and argv that was called: *"clang was invoked during a build:
  /tmp/.../clang (argv: ...)"*. It also reads the produced binary's
  `DT_NEEDED` with `objdump -p` (or `otool -L` on Darwin) and fails if any
  `libLLVM*`, `libclang*` or `liblld*` is needed. It runs as
  `make test-no-toolchain` and in the `test` target; it joins
  `tests/tooling.sh` once the stage lands and the gate is green. The gate
  starts no stub for the runtime either: `make` writes the prebuilt runtime
  objects into `runtime/prebuilt/` with the host C compiler, the Tandem
  runtime modules are compiled by the own backend during the build, and the
  own link drives GNU `ld` from binutils, which is not a stub, as its default
  tool.
- **CI job `no-toolchain`.** In `.github/workflows/no-toolchain.yml`, a
  `debian:trixie-slim` container with only `make` and `gcc` for building the
  compiler itself (plus git, CA certificates and binutils for the checkout and
  `objdump`): no clang, no llvm, no lld package. `make` builds the compiler
  and the prebuilt runtime objects, then `tests/no-toolchain.sh` and the
  core/alloc cases run. Until the runtime port
  lands the workflow is dispatch-only, so the red gate blocks no pull request
  or main push; once the stage lands the job moves into `ci.yml` and goes red
  if any CI image change reintroduces clang into the path. The existing
  `ubuntu-latest` jobs still run on their images; this job is the one that
  proves the claim.
- **A named refusal when the toolchain is found anyway.** The compiler exposes
  its toolchain decisions: `tandem doctor` (or `tandem --toolchain-info`)
  prints the backend, linker and runtime-compiler it would use, and
  `TANDEM_CC` / `TANDEM_TOOLCHAIN` say whether a clang override is in effect.
  A case asserts that with the stub PATH the answer names the own backend, and
  that if a build finds a clang when pointed at a stub the error sentence
  names the path and the variable that selected it, not a bare "clang failed".
  This command is not in the tree yet.

The tests live with the suite: the codegen cases take numbers from the
2500-2519 block, and the script runs in its own `no-toolchain` CI job and as
`make test-no-toolchain`; it joins `tests/tooling.sh` once the runtime port
lands.

## 7. The release

The release stops shipping the compiler half of LLVM, and keeps the linker:

- `.github/workflows/release.yml`: the "Bundle the toolchain" step drops
  `clang`, `llc`, `llvm-link`, the clang resource headers and
  `libclang-cpp.so`; it keeps `ld.lld` and the libraries `ld.lld` itself
  loads (on Linux `libLLVM.so` and the `liblld*.so` modules). The archive
  verify step (`test -x "$work/toolchain/bin/clang"`) is replaced by
  `test -x "$work/toolchain/bin/ld.lld"` and a build-and-run of the hello
  fixture. The release notes table stops saying "clang, lld and LLVM are in
  the archive" and says lld alone is.
- `install.sh`: copies `toolchain/` only if it carries `ld.lld`; its warning
  "clang is not on your PATH. 'tandem --version' works without it, compiling a
  program does not" is deleted, because it stops being true.
- `packaging/aur/PKGBUILD` already has no clang dependency (`depends = ('gcc')`);
  its comment naming the bundled clang/lld toolchain loses clang.
  `packaging/deb/build.sh` and `packaging/appimage/build.sh` copy the lld-only
  toolchain and their descriptions lose the "emits LLVM IR and clang turns it
  into" sentence.
- The compiler's `toolchain_dir()` lookup stays (for lld), and `cc_name()` /
  `llvm-link` / `llc` lookups are deleted with the code that used them.

After the runtime port (stage 5) the archive's `runtime/` is Tandem source,
compiled by the Tandem compiler; during the interim it carries the prebuilt
runtime objects from section 5. The macOS archive gets its lld from the same
bundle (`ld64.lld`), not from Xcode.

## 8. The honest cost

The numbers the own backend has to live up to are the current 22-row table.
The official pass is the one in `docs/benchmark-results.md` at
`d2f935633f4983ea5d73180452bf8b573b36813c077330e90dd737168487e626`
(27 December 2026), on `beasted`, 15 interleaved rounds per row (31 for the
two passing `bintree` rows), Tandem built by this tree at `-O3` with the runtime
at `-O2`, C built by `clang-23 -O2 -lm`, every row's Tandem timed region at
least 50 ms (`repeat` column there). It is the only whole-table timed pass on
this tree; 2 of 22 rows pass. The gap column is what Tandem has to remove from
its own time to reach 1.00x (`1 - 1/ratio`), row by row on `beasted`, not an
average. Geomean is 2.076x and is not a target: every row is.

| workload | size | tandem ms | C ms | tandem/C | gap to close | at 1.00x | owner stage |
| --- | --- | ---: | ---: | ---: | ---: | :--: | --- |
| levenshtein-matrix | 8 4000 | 10.667 | 1.586 | 6.73x | 85.1% | fail | S3, S9 |
| levenshtein-matrix | 32 300 | 4.660 | 0.691 | 6.74x | 85.2% | fail | S3, S9 |
| levenshtein-matrix | 128 20 | 2.654 | 0.763 | 3.48x | 71.3% | fail | S3, S9 |
| levenshtein-matrix | 512 1 | 2.695 | 1.037 | 2.60x | 61.5% | fail | S3, S9 |
| levenshtein-matrix | 2048 1 | 60.846 | 15.668 | 3.88x | 74.2% | fail | S3, S9 |
| levenshtein-rows | 8 4000 | 3.092 | 1.203 | 2.57x | 61.1% | fail | S3, S9 |
| levenshtein-rows | 32 300 | 2.379 | 0.906 | 2.63x | 62.0% | fail | S3, S9 |
| levenshtein-rows | 128 20 | 2.263 | 0.928 | 2.44x | 59.0% | fail | S3, S9 |
| levenshtein-rows | 512 1 | 1.781 | 0.753 | 2.36x | 57.6% | fail | S3, S9 |
| levenshtein-rows | 2048 1 | 28.964 | 12.541 | 2.31x | 56.7% | fail | S3, S9 |
| levenshtein-batch | one run | 5.310 | 2.049 | 2.59x | 61.4% | fail | S3, S9 |
| nbody | 200000 | 53.397 | 44.061 | 1.21x | 17.4% | fail | S3, S9 |
| nbody | 1000000 | 204.196 | 160.673 | 1.27x | 21.3% | fail | S3, S9 |
| bintree | 14 2 | 5.403 | 7.978 | 0.68x | pass (32% under) | pass | keep |
| bintree | 16 4 | 40.873 | 66.438 | 0.62x | pass (38% under) | pass | keep |
| collection | 20000 | 0.539 | 0.466 | 1.16x | 13.8% | fail | S3, S9 |
| collection | 50000 | 1.792 | 1.422 | 1.26x | 20.6% | fail | S3, S9 |
| collection | 100000 | 6.022 | 3.879 | 1.55x | 35.5% | fail | S3, S9 |
| collection | 200000 | 13.824 | 8.972 | 1.54x | 35.1% | fail | S3, S9 |
| collection | 1000000 | 56.808 | 28.102 | 2.02x | 50.5% | fail | S3, S9 |
| string-parts | one run | 0.156 | 0.048 | 3.26x | 69.3% | fail | S3, S9 |
| map-set | one run | 1329.702 | 766.387 | 1.74x | 42.5% | fail | not codegen |

What each group's gap is, and which stage owns it:

- **`levenshtein-matrix` and `levenshtein-rows` (10 rows, 56.7-85.2%).** The
  per-cell loop pays a checked character read (two range tests plus the ASCII
  flag), double induction-counter conversions, and a boxed call boundary.
  S3 owns the memory/string lowering and the call ABI; S9 owns bounds-check
  elision and loop-counter width narrowing. The `levenshtein-rows` 2048 row
  is the outlier: 0.997x in retired instructions yet 2.31x wall time, so its
  gap is time per instruction (cache/code layout), not count -- S9 must
  explain it row by row.
- **`levenshtein-batch` (61.4%).** Same character read and boxed boundary as
  the rows above.
- **`nbody` (17.4% and 21.3%).** The five-body kernel: the boxed numeric ABI
  keeps the inner body from inlining the way clang inlines the C twin. S3's
  typed f64 fast path and S9's leaf inline own it.
- **`collection` (13.8% to 50.5%).** Three closure callbacks per element
  through `tandem_arr_method` plus one heap `Str` per element. S3's call and
  closure lowering and S9's inline own the call path; the allocation is
  runtime work that S5's runtime port must not lose.
- **`string-parts` (69.3%).** A per-character read that still pays the
  code-point guard and the builder's write path; S3 and S9, and the runtime
  write path stays what it is today.
- **`bintree` (passes at 0.68x and 0.62x).** Passing rows: the own backend
  must keep them passing and may not make either more than 2% slower at any
  stage (the bar every change is held to). They sit under 1.00x with 32% and
  38% room.
- **`map-set` (42.5%).** Not a codegen gap. The row builds a million keys as
  `"k" + n`; closing it needs a language representation change (composite
  map keys or short strings inside the value slot) that has been priced and
  declined twice. The own backend must not regress it; S9 reports it but does
  not own it.

Every stage that touches the code generator runs this table against clean main
on `beasted`, carries machine, flags, reps, load and the C baseline per row,
and does not land if a passing row is more than 2% slower. The first pass is
the own backend at its default `-O3` plus the frame-slot `-O0` column, so the
optimizer's contribution is visible as a number rather than claimed. The driver
is `benchmarks/bench-22.sh` (`make bench-22`); the baseline pass it took at
`a066b5ce` — own backend against clean main, all 22 deltas named, plus the
compile-time half against clang `-O3` — is recorded at the top of
`docs/benchmark-results.md`.

## 9. Stages, order, and what "lands green" means

**Calendar:** this is the v5 arc. The document landed with the calendar that no
stage starts before v4.14 ships; on 29 December 2026 Shahzain ordered S1 to S4
done the same day, and then reordered the remaining stages: runtime-in-Tandem
comes forward as S5 and started the same day, arm64 and Mach-O move to S6, the
own linker to S7, delete-LLVM to S8, and optimization drops to the last stage,
S9. S1 to S5 are in flight. Each stage is its own PR (or small stack), lands
green at its head, and leaves `main` shippable.

| stage | what it lands | "lands green" means | status |
| --- | --- | --- | --- |
| S1. Own IR | `compiler/ir.h`, `compiler/ir.c`: typed SSA, passes entry points, verifier; `tandem ir` prints it; verifier runs on every compile | every suite passes unchanged at the head; verifier refusal cases in 2500-2519; the LLVM path still builds until S4 | in flight |
| S2. x86-64 core | `compiler/x64.c`: frame-slot backend, integer core, own assembly listing (`tandem asm`) | all core-tier cases and `examples/01-hello.tdm` (core) build and run under `--backend=own`; `-O0` output compared against the case expectations; default backend unchanged | in flight |
| S3. Full x86-64 | `compiler/x64.c`: f64, tagged values and layouts, runtime calls, GC stack maps, exceptions, coroutines, closures, C ABI | `TANDEM_BACKEND=own` passes `tests/run.sh`, `negative.sh`, `differential.sh`, `cabi.sh`, `no-std.sh`, `gc-tests.sh`, `guard-tests.sh`, `docs.sh` | in flight |
| S4. ELF64 + object reader | `compiler/elf.c`, `compiler/objdump.c`, the `tandem objdump` reader; own objects linked by lld; `--backend=own` becomes the default | suite passes through own objects; `readelf` cross-check of sections/symbols/relocations; a stub-clang compile succeeds with clang not invoked for the program | in flight |
| S5. Runtime in Tandem | runtime files ported one by one, differential against their C twins; release ships Tandem runtime source (prebuilt objects in the interim) | `tests/no-toolchain.sh` and the `debian:trixie-slim` CI job green with no C compiler on `PATH`; no stub invoked; `DT_NEEDED` free of LLVM libraries | in flight — started 29 December 2026 by Shahzain's order |
| S6. arm64 + Mach-O | `compiler/arm64.c` ([encoder](arm64-encoder.md), [core codegen](arm64-codegen.md)), Mach-O writer; macOS CI runs the suite | the same suite green on `macos-15-intel` (and an arm64 runner once added), own writer linking through `ld64.lld` | in flight — arm64 encoder |
| S7. Own linker | integrate the winner from `Unanimous-Inc/tandem-ld` (thread `jam_01MAZHJWR6NP76FBDJC5MNNW4X`); default only if fastest on the published link benchmark | the link-time benchmark table has it first; every linked binary in the suite runs; LLD remains the fallback flag | not started |
| S8. Delete LLVM | remove the LLVM text emitter, clang probes, `llvm-link`/`llc`, clang from `release.yml`, packaging dependencies, and the doc/install text that promises clang | suite green at the head; `tests/no-toolchain.sh` green; release builds and verifies its archive without clang anywhere in the workflow | not started |
| S9. Optimization and the 22 rows | local promotion, folding, leaf inline, DCE, bounds-check elision, counter narrowing; measured pass per row | the 22-row table re-timed on `beasted` against clean main, all 22 deltas named, no passing row >2% slower, each owned row's gap named and closed or still listed; compile time measured against clang -O3 | not started |

**Status.** The status column is the stage's state in this tree, nothing else:
`in flight` while its PRs are open, `not started` before that, and `landed
<PR>@<sha>` only once the gate in its row has passed on `main`, written in the
PR that lands it. The `stages` group in `tests/docs.sh` backs the table up: a
stage marked `landed` whose row names a file this tree does not hold, or a
`tandem` command the compiler's `--help` does not print, fails `make test-docs`.
A stage that is not landed has no claim made about it.

At `216b3fb1`, S1's IR files (#789), S2's frame-slot backend, SysV ABI and
encoder (#791, #795, #792) and S3's exceptions, SSE, runtime calls and
coroutines (#784, #783, #785, #781) are merged on `main`. S5 (runtime in
Tandem) was ordered to start on 29 December 2026 and is in flight; no runtime
file has its ported twin's gate yet. No stage has its whole row's gate yet --
`tandem ir` still prints LLVM IR, plain `tandem asm` still prints clang's
assembly, the string/collection, GC-stack-map and C-ABI lowerings are not in,
there is no ELF writer, and the runtime's C is still compiled by clang -- so
S1 to S5 all read `in flight`.

The gates are cumulative: later stages do not waive earlier ones. Two details
that are part of the green bar rather than a later cleanup:

- **No hidden clang.** From S4 on, a Tandem program compile must not invoke
  clang. Until S5 the runtime's C is still compiled by clang through the cache;
  that is the only remaining clang invocation, and it is named in the PR body
  until S5 removes it.
- **No silent performance change.** S4's switch of the default backend is a
  codegen change: it carries the 22-row table against clean main like any
  other. The own backend may land slower than clang at first; the switch to
  default waits until the table shows no passing row more than 2% slower and
  every over-1.00x row has a named stage that owns its gap.

### Compile time today, and the link-time baseline

Measured on `beasted` (x86-64, Intel Core i7-7600U, 2 cores / 4 threads, 15 GiB;
clang 23.1.7, LLD 23.1.7, gold 1.16, bfd 2.47) on 29 December 2026, with the
compiler binary built at `319bd77` (the clone this document is written on is
`98ea33d`). The 1-minute load average was 10.4 to 10.8 through the compile
runs and 10.41 through the link rounds -- the box is shared, which is why the
link rounds interleave the linkers.

Compile time of a real Tandem program (`benchmarks/map-set.tdm`, runtime IR
cached):

| step | median | notes |
| --- | ---: | --- |
| `tandem check` (parse + analyse) | 4 ms | 5 reps, all 3-5 ms |
| `tandem ir` (program IR emission) | 4 ms | 5 reps; 71,658 bytes of LLVM IR text |
| `tandem build` (warm runtime cache) | 26.7 s | 5 reps: 23.5, 24.1, 26.7, 27.4, 29.4 s |
| `clang -O3 -c` on the merged runtime+program bitcode | 35.4 s | 3 reps: 34.1, 35.4, 39.8 s; 2,991,036 bytes bitcode -> 3,160,768-byte object |
| cold runtime cache (47 `.c` -> `.ll` at `-O1`) | did not finish inside 300 s | 46 of 47 `.ll` files written under load; one-off per runtime content hash |

The backend step is effectively the whole compile: 4 ms of front end and IR
emission on one side, 35.4 s of clang on the other. That is the bar the own
backend is measured against in S9, in both directions: the table above says
what clang's `-O3` costs in compile time; the own compiler's build time is
reported beside it at its first measurement.

**Link time of the same program.** Tandem emits the runtime and the program as
one merged object: 3,160,768 bytes, 5,901 symbols, 28 ELF sections. The link
line its build uses is `clang-23 -fuse-ld=lld program.o -o out -pthread -lm
-ldl -Wl,--export-dynamic -lsqlite3 -lzstd -llzma`. Running the same linker
arguments (crt objects, `-pie`, libraries) directly with each linker, 11
interleaved rounds each, median:

| linker | median | min | max | note |
| --- | ---: | ---: | ---: | --- |
| ld.lld 23.1.7 | 51.4 ms | 45.1 ms | 96.4 ms | today's default |
| ld.gold 1.16 | 68.4 ms | 60.4 ms | 85.2 ms | |
| ld.bfd 2.47 | 103.9 ms | 94.9 ms | 135.2 ms | |
| clang driver + ld.lld | 93.2 ms | 72.9 ms | 192.1 ms | includes ~40 ms of driver |
| mold | not installed | | | the bar from its published numbers |

These are the comparable numbers for the parallel `tandem-ld` effort: the same
program, the same object, the same link line, the same box. The target is to
beat every row above, and mold's and LLD's published numbers on the general
benchmark ("the fastest, not one of the fastest"). The link is 51 ms against
a 27 s compile, so link speed is not the reason for the stage; the reason is
that when the compiler is ours, the linker is the last LLVM binary in the
path, and a 51 ms lld link is the number to beat rather than a promise.

The full 22-row benchmark table is re-timed at S1's start (after v4.14) against
the main it lands on, and again at every stage that changes codegen; the table
above is the pass at `d2f9356` and is the only whole-table timed pass on this
tree today.

## v5.1 — beyond the v5 stages

v5.1 is a separate arc after the v5.0 backend's stages, ordered by Shahzain on
29 December 2026. It is not part of the S1-S9 list, has no row in the stage
table above, and is not counted against the v5.0 gates. It carries two items:

- **Tiny binaries (`tandem build --tiny`).** A build mode that writes no
  section headers, one `PT_LOAD` segment, and an entry point overlapping the
  ELF header: the target is an exit-only program in the 40 to 80 byte range
  and a hello program in a few hundred bytes. Built by the crew thread
  `jam_01MB19PA70VH6Q5W0S7V49SHTT`.
- **A native GUI toolkit.** Shahzain's words: "native gui with syntax that
  doesnt suck". Its syntax is designed first and shown to Shahzain for approval
  before any build work starts.
