#!/usr/bin/env bash
# Unit tests for compiler/ir.c: the v5 typed SSA IR, its arena-backed builder,
# canonical text printer and text parser. Runs without the compiler binary.
#
#   ./tests/ir-tests.sh          normal build
#   IR_ASAN=1 ./tests/ir-tests.sh  AddressSanitizer + UBSan build

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

if [ "${IR_ASAN:-0}" = 1 ]; then
    cflags="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer"
else
    cflags="-O2 -g"
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# shellcheck disable=SC2086
$cc $cflags -std=c11 -Wall -Wextra -Wno-unused-parameter \
    -o "$tmp/ir_test" "$here/ir_test.c" "$root/compiler/ir.c" || exit 1

"$tmp/ir_test"

# The leaf-inline pass: unit tests over the IR builder/parser and verifier.
# shellcheck disable=SC2086
$cc $cflags -std=c11 -Wall -Wextra -Wno-unused-parameter \
    -o "$tmp/opt_inline_test" "$here/opt_inline_test.c" \
    "$root/compiler/ir.c" "$root/compiler/ir_verify.c" \
    "$root/compiler/opt_inline.c" || exit 1

"$tmp/opt_inline_test"

# The counter-narrowing pass: its own unit cases over canonical IR.
# shellcheck disable=SC2086
$cc $cflags -std=c11 -Wall -Wextra -Wno-unused-parameter \
    -o "$tmp/opt_narrow_test" "$here/opt_narrow_test.c" \
    "$root/compiler/ir.c" "$root/compiler/ir_verify.c" \
    "$root/compiler/opt_narrow.c" || exit 1

"$tmp/opt_narrow_test"

# The arm64 instruction encoder: known-good words assembled by llvm-mc.
# shellcheck disable=SC2086
$cc $cflags -std=c11 -Wall -Wextra -Wno-unused-parameter \
    -o "$tmp/arm64_test" "$here/arm64_test.c" "$root/compiler/arm64.c" || exit 1

"$tmp/arm64_test"

# The arm64 IR lowering: expected words for frames, arithmetic, branches and
# symbolic calls.
# shellcheck disable=SC2086
$cc $cflags -std=c11 -Wall -Wextra -Wno-unused-parameter \
    -o "$tmp/arm64_gen_test" "$here/arm64_gen_test.c" \
    "$root/compiler/arm64_gen.c" "$root/compiler/arm64_abi.c" \
    "$root/compiler/arm64_rt.c" "$root/compiler/arm64.c" \
    "$root/compiler/ir.c" "$root/compiler/util.c" || exit 1

"$tmp/arm64_gen_test"

# The arm64 f64 lowering: expected words for arithmetic, comparisons and
# conversions.
# shellcheck disable=SC2086
$cc $cflags -std=c11 -Wall -Wextra -Wno-unused-parameter \
    -o "$tmp/arm64_fp_test" "$here/arm64_fp_test.c" \
    "$root/compiler/arm64_gen.c" "$root/compiler/arm64_abi.c" \
    "$root/compiler/arm64_rt.c" "$root/compiler/arm64.c" \
    "$root/compiler/ir.c" "$root/compiler/util.c" || exit 1

"$tmp/arm64_fp_test"

# The arm64 Darwin calling convention: expected words for stack arguments,
# variadic calls, external page relocations and callee-saved frame traffic.
# shellcheck disable=SC2086
$cc $cflags -std=c11 -Wall -Wextra -Wno-unused-parameter \
    -o "$tmp/arm64_abi_test" "$here/arm64_abi_test.c" \
    "$root/compiler/arm64_gen.c" "$root/compiler/arm64_abi.c" \
    "$root/compiler/arm64_rt.c" "$root/compiler/arm64.c" \
    "$root/compiler/ir.c" "$root/compiler/util.c" || exit 1

"$tmp/arm64_abi_test"

# The arm64 runtime call table and C/Tandem runtime call lowering.
# shellcheck disable=SC2086
$cc $cflags -std=c11 -Wall -Wextra -Wno-unused-parameter \
    -o "$tmp/arm64_rt_test" "$here/arm64_rt_test.c" \
    "$root/compiler/arm64_gen.c" "$root/compiler/arm64_abi.c" \
    "$root/compiler/arm64_rt.c" "$root/compiler/arm64.c" \
    "$root/compiler/ir.c" "$root/compiler/util.c" || exit 1

"$tmp/arm64_rt_test"
