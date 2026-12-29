#!/usr/bin/env bash
# The own backend's C-ABI call planner: compiler/x64_cabi.c builds the SysV
# x86-64 placement of every argument and the return value (including structs
# passed and returned by value, the hidden sret pointer and the variadic %al
# count). tests/x64_cabi_test.c asserts the plans and then compiles and runs a
# generated assembly caller against C functions built by the system compiler,
# plus a generated assembly callee called from C, so a wrong register or stack
# slot shows up as a wrong value.
#
#   ./tests/x64-cabi.sh

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT

if ! "$cc" -std=c11 -Wall -Wextra -O2 -I"$root/compiler" \
        "$here/x64_cabi_test.c" "$root/compiler/x64_cabi.c" \
        "$root/compiler/x64_abi.c" "$root/compiler/util.c" \
        -o "$work/x64_cabi_test" 2>"$work/build.err"; then
    cat "$work/build.err" >&2
    echo "FAIL  the x64 C-ABI planner unit test did not build" >&2
    exit 1
fi

if out=$(CC="$cc" "$work/x64_cabi_test" "$work" 2>&1); then
    printf 'ok    x64 C-ABI classification and call plans match the platform C ABI\n'
else
    printf 'FAIL  x64 C-ABI classification and call plans\n%s\n' "$out" >&2
    exit 1
fi
