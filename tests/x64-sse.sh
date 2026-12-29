#!/usr/bin/env bash
# Executes the f64/SSE lowering in compiler/x64_sse.c: the C harness emits the
# assembly for every f64 operation through the same hook x64.c calls, assembles
# it with cc into a shared object and runs it, comparing each result with C's
# own IEEE-754 answer.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT
cc -std=c11 -O2 -I "$root/compiler" -o "$work/x64_sse_test" \
    "$here/x64_sse_test.c" "$root/compiler/x64_sse.c" -ldl -lm
"$work/x64_sse_test"
