#!/usr/bin/env bash
# Driver for tests/gc_test.c: the collector's pointer test, driven from a plain
# C main instead of from generated code.
#
# The runtime is not a library, so the test links the two translation units that
# hold the collector and the objects it marks, and --gc-sections drops the
# functions this test never reaches along with the runtime symbols they would
# otherwise have to resolve.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# shellcheck disable=SC2086
$cc -O2 -g -std=c11 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
    -ffunction-sections -fdata-sections \
    -I "$root/runtime" -Wl,--gc-sections \
    -o "$tmp/gc_test" "$here/gc_test.c" \
    "$root/runtime/core.c" "$root/runtime/objects.c" || exit 1

fail=0
for case_name in freed rooted; do
    if "$tmp/gc_test" "$case_name" >"$tmp/out" 2>"$tmp/err"; then
        printf 'ok    %s\n' "$case_name"
    else
        fail=$((fail + 1))
        printf 'FAIL  %s\n        %s\n' "$case_name" "$(tr '\n' ' ' <"$tmp/out")"
    fi
done

[ "$fail" = 0 ]
