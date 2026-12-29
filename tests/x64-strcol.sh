#!/bin/sh
# Exercises the string/array/collection lowering in compiler/x64_strcol.c by
# assembling the emitted x86-64 text and running it against runtime stubs.
set -eu
cd "$(dirname "$0")/.."
if [ ! -f compiler/x64.h ] || [ ! -f compiler/ir.h ]; then
    echo "x64_strcol: skipped (compiler/x64.h is not in this tree yet)"
    exit 0
fi
TMP=${TMPDIR:-/tmp}/x64-strcol.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT
cc -O2 -std=c11 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Icompiler -o "$TMP/emit" tests/x64_strcol_asm.c
"$TMP/emit" "$TMP/strcol.s"
cc -O2 -std=c11 -c -o "$TMP/strcol.o" "$TMP/strcol.s"
cc -O2 -std=c11 -Wall -Wextra -Icompiler -o "$TMP/test" tests/x64_strcol_stub.c "$TMP/strcol.o"
"$TMP/test"
