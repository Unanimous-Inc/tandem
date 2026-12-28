#!/usr/bin/env bash
# Build and run one alloc-tier program per collection, then print the binary
# size and the allocator's own counters (TANDEM_HEAP_STATS=1). Repro:
#   TANDEM_CC=clang-23 tools/measure-collections.sh
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
tandem=${TANDEM:-$root/bin/tandem}
export TANDEM_CC=${TANDEM_CC:-clang}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

write_case() {
    local name=$1 body=$2
    cat > "$work/$name.tdm" <<TDM
#![tier = "alloc"]
import { StringBuffer, ArrayList, HashMap } from "$root/lib/collections/collections.tdm";
$body
TDM
}

write_case baseline ''
write_case stringbuffer '
const s = new StringBuffer();
for (let i: i64 = 0; i < 200; i++) s.append("chunk-").append(String(i)).append(";");
assert(s.len() > 0);
'
write_case arraylist '
const xs = new ArrayList();
for (let i: i64 = 0; i < 500; i++) xs.push("item-" + String(i));
assert(xs.size() == 500);
'
write_case hashmap '
const m = new HashMap();
for (let i: i64 = 0; i < 500; i++) m.set("key-" + String(i), i);
assert(m.size() == 500 && m.get("key-499") == 499);
'
write_case combined '
const s = new StringBuffer();
const xs = new ArrayList();
const m = new HashMap();
for (let i: i64 = 0; i < 100; i++) {
  s.append("k").append(String(i));
  xs.push(i);
  m.set("key-" + String(i), "value-" + String(i));
}
assert(s.len() > 0 && xs.size() == 100 && m.size() == 100);
'

printf '| workload | binary bytes | allocs | allocated bytes | live bytes | collections |\n'
printf '| --- | ---: | ---: | ---: | ---: | ---: |\n'
for name in baseline stringbuffer arraylist hashmap combined; do
    "$tandem" build --tier alloc "$work/$name.tdm" -o "$work/$name" >/dev/null 2>&1 || {
        echo "build failed: $name" >&2
        exit 1
    }
    size=$(wc -c < "$work/$name")
    TANDEM_HEAP_STATS=1 "$work/$name" 2>"$work/$name.err" || {
        echo "run failed: $name" >&2
        cat "$work/$name.err" >&2
        exit 1
    }
    line=$(sed -n 's/^Tandem heap: //p' "$work/$name.err")
    allocs=$(printf '%s\n' "$line" | sed -n 's/.*allocs=\([0-9]*\).*/\1/p')
    bytes=$(printf '%s\n' "$line" | sed -n 's/.*bytes=\([0-9]*\).*/\1/p')
    live=$(printf '%s\n' "$line" | sed -n 's/.*live=\([0-9]*\).*/\1/p')
    runs=$(printf '%s\n' "$line" | sed -n 's/.*collections=\([0-9]*\).*/\1/p')
    printf '| %s | %s | %s | %s | %s | %s |\n' "$name" "$size" "$allocs" "$bytes" "$live" "$runs"
done
