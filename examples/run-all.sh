#!/usr/bin/env bash
# Compiles every example to a native binary and runs it:
#   ./examples/run-all.sh

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "examples: build the compiler first (make)" >&2
    exit 2
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
status=0

for file in "$here"/*.tdm; do
    name=$(basename "$file" .tdm)
    printf '\n=== %s ===\n' "$name"
    if "$tandem" build "$file" -o "$tmp/$name"; then
        if ! "$tmp/$name"; then
            status=1
        fi
    else
        status=1
    fi
done

# The FFI proofs each need a C library, so they have their own runner, which
# skips one whose library is not installed on the machine.
if [ -x "$here/ffi/run.sh" ]; then
    if ! "$here/ffi/run.sh"; then
        status=1
    fi
fi

# A package is a directory with a package.tdm in it: `tandem run` resolves the
# dependencies, then compiles the entry module with them initialised first.
for dir in "$here"/packages/*/; do
    [ -d "$dir" ] || continue
    name=packages/$(basename "$dir")
    printf '\n=== %s ===\n' "$name"
    if ! "$tandem" run "$dir"; then
        status=1
    fi
done
exit $status
