#!/usr/bin/env bash
# Compiles every demo to a native binary and throws it away.
#
#   ./demos/build-all.sh
#
# The demos are the largest Tandem programs in the tree, so they are the ones
# that notice when the compiler stops accepting a construct the language is
# supposed to have. `fn clamp<T extends number>` reached main as
# `fn clamp<Textendsnumber>` -- the formatter hugged the words inside a type
# argument list -- and nothing in `make test` or CI ever compiled a demo, so a
# tree that could not build its own demos stayed green. This is the gate.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "demos: build the compiler first (make)" >&2
    exit 2
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
status=0

for file in "$here"/*.tdm; do
    name=$(basename "$file" .tdm)
    if "$tandem" build "$file" -o "$tmp/$name" >"$tmp/$name.log" 2>&1; then
        printf '  build %s\n' "$name"
    else
        printf 'FAIL  %s\n' "$name"
        sed 's/^/        /' "$tmp/$name.log"
        status=1
    fi
done

exit $status
