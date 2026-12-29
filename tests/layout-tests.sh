#!/usr/bin/env bash
# Tagged values and aggregate layouts for the own backend: the compiler's
# layout arithmetic and the machine code its intrinsics emit, checked against
# the runtime's own value helpers and struct offsets (tests/layout_test.c).
#
# The emitter half is real: tests/layout_gen.c runs compiler/x64_layout.c's
# hook and writes the x86-64 wrappers it produces, which are assembled and
# linked into the test binary. Nothing here compiles a Tandem program, so it
# runs without the compiler binary or its runtime cache.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# shellcheck disable=SC2086
$cc -O2 -g -std=c11 -Wall -Wextra -Wno-unused-parameter \
    -I "$root/compiler" -I "$root/runtime" \
    -o "$tmp/layout_gen" "$here/layout_gen.c" "$root/compiler/x64_layout.c" ||
    exit 1

"$tmp/layout_gen" > "$tmp/layout_intrinsics.s" || exit 1
$cc -c "$tmp/layout_intrinsics.s" -o "$tmp/layout_intrinsics.o" || exit 1

# shellcheck disable=SC2086
$cc -O2 -g -std=c11 -Wall -Wextra -Wno-unused-parameter \
    -I "$root/compiler" -I "$root/runtime" \
    -o "$tmp/layout_test" "$here/layout_test.c" "$root/compiler/x64_layout.c" \
    "$tmp/layout_intrinsics.o" -lm || exit 1

"$tmp/layout_test"
