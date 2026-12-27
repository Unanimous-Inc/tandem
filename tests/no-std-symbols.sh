#!/usr/bin/env bash
# CI symbol guard for the no-std tiers: the proof is the linked binary's
# symbol table, not a grep of runtime source text.
#
# A core-tier binary must contain no tandem_ symbol and no arena symbol.
# An alloc-tier binary must contain the collector (tandem_alloc) and refer to
# no std host family, whether defined or undefined.
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=${TANDEM:-$root/bin/tandem}
export TANDEM_CC=${TANDEM_CC:-clang}

if [ ! -x "$tandem" ]; then
    echo "tests/no-std-symbols.sh: build the compiler first (make)" >&2
    exit 2
fi
if ! command -v nm >/dev/null 2>&1; then
    echo "tests/no-std-symbols.sh: nm is required for the symbol guard" >&2
    exit 2
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
pass=0
fail=0

ok() {
    pass=$((pass + 1))
    printf 'ok    %s\n' "$1"
}

bad() {
    fail=$((fail + 1))
    printf 'FAIL  %s\n        %s\n' "$1" "$2"
}

# All symbols the binary defines or references.
dump_symbols() {
    nm -a "$1" >"$2" 2>/dev/null || nm "$1" >"$2"
    nm -u "$1" >>"$2" 2>/dev/null || true
}

cat > "$work/core.tdm" <<'TDM'
#![no_std]

fn square(x: i64): i64 {
  return x * x;
}

fn main(): i64 {
  return square(6) - 21;
}
TDM
if "$tandem" build --no-std "$work/core.tdm" -o "$work/core" >"$work/core.build" 2>&1; then
    dump_symbols "$work/core" "$work/core.syms"
    if grep -q 'tandem_' "$work/core.syms"; then
        bad "core binary references no runtime symbol" "$(grep 'tandem_' "$work/core.syms" | head -3)"
    else
        ok "core binary references no runtime symbol"
    fi
    if grep -Eq 'tandem_alloc|tandem_arena|arena_new_chunk' "$work/core.syms"; then
        bad "core binary references no arena symbol" "$(grep -E 'tandem_alloc|tandem_arena|arena_new_chunk' "$work/core.syms" | head -3)"
    else
        ok "core binary references no arena symbol"
    fi
else
    bad "core binary builds for the symbol guard" "$(tail -3 "$work/core.build")"
fi

cat > "$work/alloc.tdm" <<'TDM'
#![tier = "alloc"]

const text: string = "guard";
const nums: i64[] = [1, 2, 3];
let total: i64 = text.length;
for (let i: i64 = 0; i < nums.length; i++) {
  total = total + nums[i];
}
assert(total == 11);
TDM

# The std host families left out of the alloc runtime. A symbol from any of
# them in the linked binary (defined or undefined) defeats the tier.
std_families='fs|net|http|ws|h2|os|process|url|path|dns|crypto|sqlite|tui|stream|tar|zip|lz4|snappy|zstd|xz|csv|toml|cbor|msgpack|yaml|proto|md|toon|crush|image|canvas|dyn|ffi|env|dotenv'
std_pattern="tandem_(${std_families})(_|$)"

if "$tandem" build --tier alloc "$work/alloc.tdm" -o "$work/alloc" >"$work/alloc.build" 2>&1; then
    dump_symbols "$work/alloc" "$work/alloc.syms"
    if grep -Eq "$std_pattern" "$work/alloc.syms"; then
        bad "alloc binary references no std symbol" "$(grep -E "$std_pattern" "$work/alloc.syms" | head -3)"
    else
        ok "alloc binary references no std symbol"
    fi
    if grep -q ' tandem_alloc$' "$work/alloc.syms"; then
        ok "alloc binary carries the collector"
    else
        bad "alloc binary carries the collector" "$(head -5 "$work/alloc.syms")"
    fi
    if grep -q ' tandem_init$' "$work/alloc.syms"; then
        ok "alloc binary carries only the alloc runtime entry"
    else
        bad "alloc binary carries only the alloc runtime entry" "$(head -5 "$work/alloc.syms")"
    fi
else
    bad "alloc binary builds for the symbol guard" "$(tail -3 "$work/alloc.build")"
fi

printf '\n%d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
