#!/usr/bin/env bash
# Unit tests for compiler/opt_bounds.c: bounds-check elision over the own IR.
# Runs without the compiler binary; the driver is tests/opt_bounds_test.c.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# shellcheck disable=SC2086
$cc -O2 -g -std=c11 -Wall -Wextra -Wno-unused-parameter \
    -o "$tmp/opt_bounds_test" "$here/opt_bounds_test.c" \
    "$root/compiler/opt_bounds.c" "$root/compiler/ir.c" -lm || exit 1

"$tmp/opt_bounds_test"
