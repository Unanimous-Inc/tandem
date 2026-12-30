# arm64 core-subset code generation

`compiler/arm64_gen.c` and `compiler/arm64_gen.h` lower canonical IR to arm64
instruction words on top of `compiler/arm64.c`'s encoders. This first S6
codegen slice covers the integer core:

- functions and frame slots (prologue/epilogue shape from `arm64.c`);
- i32/i64/word `add`, `sub`, `mul`, `sdiv`, `udiv`, `srem`, `urem`, bitwise
  operations, shifts, `neg`, and `icmp` comparisons;
- `br`, `condbr` and `ret` with parallel phi copies;
- direct calls (recorded as symbol relocations) and indirect `calli`;
- `alloca`, `gep`, loads and stores;
- a textual listing, one line per word, with addresses, encoded words and
  mnemonics.

The frame-slot model mirrors the x86-64 oracle in `compiler/x64.c`: every IR
value gets an 8-byte stack slot, scratch registers are `x9`/`x10`/`x11`, and
the frame is allocated with `arm64_prologue` and released by
`arm64_epilogue`. The core subset does not yet lower f64, globals, memory
intrinsics, `switch`, or runtime-specific hooks; those return a lowering error
instead of silently emitting wrong code.

`tests/arm64_gen_test.c` (run from `tests/ir-tests.sh`) parses small canonical
IR modules and compares the emitted words with expected encodings, including a
branch function with resolved internal label offsets and a direct call carrying
a symbol relocation.
