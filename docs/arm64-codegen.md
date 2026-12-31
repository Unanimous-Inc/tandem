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
- `alloca`, `gep`, loads and stores;
- a textual listing, one line per word, with addresses, encoded words and
  mnemonics.

The frame-slot model mirrors the x86-64 oracle in `compiler/x64.c`: every IR
value gets an 8-byte stack slot, scratch registers are `x9`/`x10`/`x11`, f64
values move through `d0`/`d1`, and both `d0`-`d7` and `x0`-`x7` participate in
the call ABI. The frame is allocated with `arm64_prologue` and released by
`arm64_epilogue`. The core subset does not yet lower `frem`, memory intrinsics,
`switch`, or runtime-specific hooks; those return a lowering error instead of
silently emitting wrong code.

`tests/arm64_gen_test.c` and `tests/arm64_fp_test.c` (both run from
`tests/ir-tests.sh`) parse small canonical IR modules and compare the emitted
words with expected encodings, including branch label offsets, symbolic calls,
f64 arithmetic, the full NaN predicate table and int<->double conversions.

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
