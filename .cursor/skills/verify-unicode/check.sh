#!/bin/sh
# Builds the invariant check against the real runtime and runs it.
# Usage: .cursor/skills/verify-unicode/check.sh
set -e
root=$(git rev-parse --show-toplevel)
dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
out=${TMPDIR:-/tmp}/tandem-verify-utf8
cc -O2 -I "$root/runtime" "$dir/check_utf8.c" "$root/runtime/core.c" \
   -ffunction-sections -Wl,--gc-sections -lm -o "$out"
"$out"
