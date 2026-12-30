#!/usr/bin/env bash
# Unit tests for compiler/opt_promote.c: local promotion of non-escaping
# entry-block allocas into SSA values. Runs without the compiler binary.
#
#   ./tests/opt-promote.sh            normal build
#   OPT_ASAN=1 ./tests/opt-promote.sh AddressSanitizer + UBSan build

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

if [ "${OPT_ASAN:-0}" = 1 ]; then
    cflags="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer"
else
    cflags="-O2 -g"
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# shellcheck disable=SC2086
$cc $cflags -std=c11 -Wall -Wextra -Wno-unused-parameter \
    -o "$tmp/opt_promote_test" "$here/opt_promote_test.c" \
    "$root/compiler/ir.c" "$root/compiler/ir_verify.c" \
    "$root/compiler/opt_promote.c" || exit 1

"$tmp/opt_promote_test"
