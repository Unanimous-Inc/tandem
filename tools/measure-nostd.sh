#!/usr/bin/env bash
# Measure a hello-world binary for the core, alloc and std tiers.
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
tandem=${TANDEM:-$root/bin/tandem}
export TANDEM_CC=${TANDEM_CC:-clang}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cat > "$work/core.tdm" <<'TDM'
#![no_std]
fn main(): i64 { return 0; }
TDM
cat > "$work/alloc.tdm" <<'TDM'
#![tier = "alloc"]
const s: string = "hello";
assert(s.length == 5);
TDM
cat > "$work/std.tdm" <<'TDM'
println("hello");
TDM
printf '| tier | binary bytes | tandem_ symbols |\n| --- | ---: | ---: |\n'
for t in core alloc std; do
    "$tandem" build "$work/$t.tdm" -o "$work/$t" >/dev/null 2>&1 || { echo "build failed: $t" >&2; exit 1; }
    size=$(wc -c < "$work/$t")
    syms=$(nm -a "$work/$t" 2>/dev/null | awk '{print $3}' | grep -c '^tandem_' || true)
    printf '| %s | %s | %s |\n' "$t" "$size" "$syms"
done
