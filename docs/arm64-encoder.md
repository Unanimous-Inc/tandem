# arm64 instruction encoder

`compiler/arm64.c` and `compiler/arm64.h` are the first S6 unit: the checked
AArch64 instruction encoder the own backend will use after the x86-64 emitter.
It emits the fixed 32-bit instruction words for the forms the typed IR needs
and nothing above that: no instruction selection, register allocation, frame
layout, object file writer or Mach-O relocations live here yet.

## Register model

`Arm64Reg` carries the architectural register number in the low five bits:
`ARM64_X0` through `ARM64_X30` are 0 through 30, `ARM64_XZR` is the zero
register and `ARM64_SP` marks the stack pointer. SP shares the encoded value 31
with XZR where the form permits it; forms that do not allow SP refuse it rather
than silently encoding the zero register. `Arm64Cond` names the sixteen
B.cond codes, and `Arm64PairMode` selects signed-offset, pre-index or post-index
addressing for LDP/STP.

## Forms

- Moves and immediates: `arm64_movz`, `arm64_movk`, `arm64_movn`,
  `arm64_mov_reg`, and `arm64_mov_imm` (a MOVZ followed by the required MOVK
  chunks, one to four words).
- Arithmetic and logic: `arm64_add_imm`, `arm64_add_reg`, `arm64_sub_imm`,
  `arm64_sub_reg`, `arm64_mul`, `arm64_sdiv`, `arm64_udiv`, `arm64_and_reg`,
  `arm64_orr_reg`, `arm64_eor_reg`, `arm64_lslv`, `arm64_lsrv`,
  `arm64_asrv`. Both 32-bit and 64-bit forms are covered.
- Comparisons and branches: `arm64_cmp_imm`, `arm64_cmp_reg`,
  `arm64_b_cond`, `arm64_cbz`, `arm64_cbnz`, `arm64_b`, `arm64_bl`.
- Calls and returns: `arm64_blr`, `arm64_br`, `arm64_ret`,
  `arm64_ret_reg`.
- Loads and stores: `arm64_ldr` and `arm64_str` for 1, 2, 4 and 8 byte
  accesses. A non-negative scaled offset uses the unsigned-offset encoding; a
  signed byte offset in -256..255 falls back to unscaled LDUR/STUR. Pair
  transfers `arm64_ldp` and `arm64_stp` support signed-offset, pre-index and
  post-index modes.
- Frame shape: `arm64_prologue` emits
  `stp x29, x30, [sp, #-16]!; mov x29, sp` and an optional
  `sub sp, sp, #frame`; `arm64_epilogue` emits the matching
  `add sp, sp, #frame; ldp x29, x30, [sp], #16; ret`. The frame size must be a
  multiple of 16 and fit in the 12-bit immediate (at most 4095 bytes).
- `arm64_nop` encodes the canonical NOP word.
- Scalar f64: `arm64_fadd`/`fsub`/`fmul`/`fdiv`, `arm64_fneg`, `arm64_fcmp`,
  signed/unsigned int<->double conversions (`scvtf`, `ucvtf`, `fcvtzs`,
  `fcvtzu`) and D-register `ldr`/`str` forms for frame and memory traffic.

Every encoder returns `false` (or a zero word count for the sequence helpers)
when an operand is out of range, misaligned, or a register is not accepted by
the form. This keeps an unrepresentable instruction from turning into a
different one.

## Tests

`tests/arm64_test.c` pins the encoder forms against words assembled by `llvm-mc
-triple=aarch64`: every form above, the multi-word immediate and frame
sequences, and the refusal paths. `tests/ir-tests.sh` compiles and runs it with
the other own-IR unit tests; the hard-coded expected words are the cross-check,
not a dependency on `llvm-mc` at test time.

The encoder is the arm64 half of the S6 row in `docs/without-llvm.md`; the
Mach-O writer and code generator build on these word encoders.
