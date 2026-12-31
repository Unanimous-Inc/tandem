# arm64 core-subset code generation

`compiler/arm64_gen.c` and `compiler/arm64_gen.h` lower canonical IR to arm64
instruction words on top of `compiler/arm64.c`'s encoders. This first S6
codegen slice covers the integer core:

- functions and frame slots (prologue/epilogue shape from `arm64.c`);
- i32/i64/word `add`, `sub`, `mul`, `sdiv`, `udiv`, `srem`, `urem`, bitwise
  operations, shifts, `neg`, and `icmp` comparisons;
- f64 `fadd`, `fsub`, `fmul`, `fdiv`, `fneg`, `fcmp` with the ordered and
  unordered NaN predicate table, and signed/unsigned int<->double conversions
  through `scvtf`/`ucvtf` and `fcvtzs`/`fcvtzu`;
- `br`, `condbr` and `ret` with parallel phi copies;
- direct calls (recorded as `BRANCH26` symbol relocations), indirect `calli`,
  and `global` address materialisation as `PAGE21`/`PAGEOFF12` pairs;
- the Darwin arm64 call ABI: integer/pointer arguments in `x0`-`x7`, f64
  arguments in `d0`-`d7`, overflow arguments in an 8-byte-slot outgoing stack
  area rounded to 16 bytes, and variadic anonymous arguments on the stack;
- callee-saved `x19`-`x28` saved in the prologue and restored before every
  return (a conservative 80-byte frame area while the frame-slot lowering
  still uses only temporary registers);
- C runtime (`write`, `exit`, `printf`) and Tandem runtime
  (`tandem_*`) calls validated against `compiler/arm64_rt.c`, whose table
  mirrors the small x64 runtime-call surface;
- `alloca`, `gep`, loads and stores;
- a textual listing, one line per word, with addresses, encoded words and
  mnemonics.

The frame-slot model mirrors the x86-64 oracle in `compiler/x64.c`: every IR
value gets an 8-byte stack slot, scratch registers are `x9`/`x10`/`x11`, f64
values move through `d0`/`d1`, and both `d0`-`d7` and `x0`-`x7` participate in
the call ABI. The frame is allocated with `arm64_prologue` and released by
`arm64_epilogue`; it also carries an 80-byte save area for `x19`-`x28`.
`compiler/arm64_abi.c` classifies call arguments by Darwin's rules, and
`compiler/arm64_rt.c` pins the small runtime call table. The core subset does
not yet lower `frem`, memory intrinsics, `switch`, or runtime-specific hooks;
those return a lowering error instead of silently emitting wrong code.

`tests/arm64_gen_test.c`, `tests/arm64_fp_test.c`, `tests/arm64_abi_test.c`
and `tests/arm64_rt_test.c` (all run from `tests/ir-tests.sh`) parse small
canonical IR modules and compare the emitted words with expected encodings,
including branch label offsets, symbolic calls, f64 arithmetic, the full NaN
predicate table, int<->double conversions, calls with more than eight integer
or floating-point arguments, variadic `printf`-style calls, external symbol
page relocations and callee-saved frame traffic.

## Mach-O objects

`compiler/arm64_macho.c` joins the code generator to the Mach-O writer. It
takes the words and relocation records from `Arm64Code`, puts the functions in
`__TEXT,__text`, lays defined globals out in `__DATA,__const` (read-only) or
`__DATA,__data`, and normalises IR symbols to Mach-O's leading-underscore
names. Direct calls become `BRANCH26`, `global` references become `PAGE21`
plus `PAGEOFF12`, and an IR global declared with `ptr @symbol` gets a zeroed
eight-byte slot with an `UNSIGNED` relocation to its target. Function symbols
carry their word range as size, and the writer orders locals first, then
external definitions, then undefined symbols.

`tests/arm64-macho.sh` lowers a fixed hello module end to end, writes the
object and checks its sections, symbols, symbol order and relocations through
`tandem objdump`; `tests/arm64_macho_test.c` checks the same data in memory.

## Mach-O executables

`compiler/macho_exec.c` takes the arm64 object model and writes a small
`MH_EXECUTE`: `__PAGEZERO`, `__TEXT` with the headers and `__text`, `__DATA`
with `__const`/`__data`, and `__LINKEDIT` with the symbol table and an ad-hoc
`LC_CODE_SIGNATURE`. `LC_MAIN` points at the requested entry offset, segments
are page aligned, and internal `BRANCH26`, `PAGE21`, `PAGEOFF12` and pointer
relocations are resolved while external references are refused until dynamic
binding is implemented. `tandem build --target arm64-darwin <module.ir> -o
<out>` writes the same executable from canonical IR text.

`tests/arm64-macho-exec.sh` pins the byte layout with
`tests/arm64_macho_exec_test.c` (130 checks) and verifies the written file
through `tandem objdump`: load commands, segments, sections, symbols, entry
offset, code-signature slot and zero relocations.
