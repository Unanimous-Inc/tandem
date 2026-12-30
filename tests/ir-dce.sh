#!/usr/bin/env bash
# Unit tests for compiler/opt_dce.c: IR dead code elimination and
# unreachable-block removal. Runs without the compiler binary.
#
#   ./tests/ir-dce.sh             normal build
#   IR_ASAN=1 ./tests/ir-dce.sh   AddressSanitizer + UBSan build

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
    -o "$tmp/ir_dce_test" "$here/ir_dce_test.c" "$root/compiler/opt_dce.c" \
    "$root/compiler/ir.c" "$root/compiler/ir_verify.c" || exit 1

"$tmp/ir_dce_test"
