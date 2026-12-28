#!/usr/bin/env bash
# Build greet.tdm as a C-ABI shared object, call it from a C program and from a
# Tandem program that declares the interface. See docs/c-abi-modules.md.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
tandem=${TANDEM:-$root/bin/tandem}
cc=${CC:-cc}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

"$tandem" build --c-shared "$here/greet.tdm" -o "$work/libgreet.so" --c-header "$work/libgreet.h"
cp "$here/greet.tdm" "$work/greet.tdm"
$cc "$here/host.c" -o "$work/host-c" -ldl
"$tandem" build "$here/host.tdm" -o "$work/host-tdm"
cd "$work"
./host-c ./libgreet.so
echo "----"
./host-tdm
