#!/usr/bin/env bash
# Unit test for compiler/x64_eh.c (exception lowering for the own backend).
# Builds the compiler's IR builder, the exception lowering and the test, runs
# it, and keeps the binary in a temp directory.
#
#   ./tests/eh-unit.sh

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# shellcheck disable=SC2086
$cc -O1 -g -std=c11 -Wall -Wextra -Wno-unused-parameter -I "$root/compiler" \
    -o "$tmp/eh_unit" "$here/eh_unit.c" "$root/compiler/x64_eh.c" \
    "$root/compiler/ir.c" "$root/compiler/util.c" -lm || exit 1

"$tmp/eh_unit"
