#!/usr/bin/env bash
# Unit test for compiler/opt_fold.c: constant folding and algebraic
# simplification on the own IR.
#
#   ./tests/opt-fold-unit.sh

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

$cc -O1 -g -std=c11 -Wall -Wextra -Wno-unused-parameter -I "$root/compiler" \
    -o "$tmp/opt_fold_unit" "$here/opt_fold_unit.c" \
    "$root/compiler/opt_fold.c" "$root/compiler/ir.c" \
    "$root/compiler/ir_verify.c" "$root/compiler/util.c" -lm || exit 1

"$tmp/opt_fold_unit"
