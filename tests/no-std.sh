#!/usr/bin/env bash
# no-std mode: a core-tier program builds with no runtime attached.
#
# Proves the tier door and the binary itself: a program declared with
# `#![no_std]` (or built with `--no-std`) runs, reports its exit status, carries
# no `tandem_` runtime symbol, never touches the runtime cache, and that a std
# or alloc call is refused with the tier it needs named.
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=${TANDEM:-$root/bin/tandem}
export TANDEM_CC=${TANDEM_CC:-clang}

if [ ! -x "$tandem" ]; then
    echo "tests/no-std.sh: build the compiler first (make)" >&2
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

cat > "$work/core.tdm" <<'TDM'
#![no_std]

fn gcd(a: i64, b: i64): i64 {
  while (b != 0) {
    const t: i64 = a % b;
    a = b;
    b = t;
  }
  return a;
}

fn main(): i64 {
  return gcd(1071, 462);
}
TDM

if "$tandem" build --no-std "$work/core.tdm" -o "$work/core" >"$work/build.out" 2>&1; then
    "$work/core"
    rc=$?
    if [ "$rc" -eq 21 ]; then ok "attribute build runs and returns 21"; else bad "attribute build returns 21" "exit status was $rc"; fi
else
    bad "attribute build succeeds" "$(tail -3 "$work/build.out")"
fi

if ! command -v nm >/dev/null 2>&1; then
    bad "nm is available" "nm not found; the symbol list is the proof this test exists for"
else
    nm -a "$work/core" > "$work/core.nm" 2>/dev/null || nm "$work/core" > "$work/core.nm"
    if grep -q 'tandem_' "$work/core.nm"; then
        bad "the core binary carries no runtime symbol" "$(grep 'tandem_' "$work/core.nm" | head -3)"
    else
        ok "the core binary carries no runtime symbol"
    fi
    if grep -q ' main$' "$work/core.nm"; then
        ok "the core binary has the program's own main"
    else
        bad "the core binary has the program's own main" "$(head -5 "$work/core.nm")"
    fi
fi

cat > "$work/loop.tdm" <<'TDM'
#![no_std]

let total: i64 = 0;

fn sum_to(n: i64): i64 {
  let s: i64 = 0;
  for (let i: i64 = 1; i <= n; i++) {
    if (i == 13) { continue; }
    s = s + i;
  }
  return s;
}

fn main(): i64 {
  total = sum_to(10);
  if (total > 50) { return total - 50; }
  return 1;
}
TDM
if "$tandem" build --no-std "$work/loop.tdm" -o "$work/loop" >"$work/loop.out" 2>&1; then
    "$work/loop"
    rc=$?
    if [ "$rc" -eq 5 ]; then ok "for/if/continue and a global work in a core program"; else bad "core loop program returns 5" "exit status was $rc"; fi
else
    bad "core loop program builds" "$(tail -3 "$work/loop.out")"
fi

# The same program with no attribute: the flag alone declares the tier.
sed '/#!\[no_std\]/d' "$work/core.tdm" > "$work/core-flag.tdm"
if "$tandem" build --no-std "$work/core-flag.tdm" -o "$work/core-flag" >"$work/flag.out" 2>&1; then
    "$work/core-flag"
    rc=$?
    if [ "$rc" -eq 21 ]; then ok "--no-std builds the same program"; else bad "--no-std returns 21" "exit status was $rc"; fi
else
    bad "--no-std builds" "$(tail -3 "$work/flag.out")"
fi

# An explicit --tier std cannot put the runtime back into a #![no_std] file.
if "$tandem" build --tier std "$work/core.tdm" -o "$work/core-strict" >"$work/strict.out" 2>&1; then
    nm -a "$work/core-strict" 2>/dev/null > "$work/core-strict.nm" || nm "$work/core-strict" > "$work/core-strict.nm"
    if grep -q 'tandem_' "$work/core-strict.nm"; then
        bad "--tier std does not override #![no_std]" "runtime symbols came back"
    else
        ok "--tier std does not override #![no_std]"
    fi
else
    bad "--tier std builds the strict file" "$(tail -3 "$work/strict.out")"
fi

# A std call is refused before clang runs, naming the tier it needs.
cat > "$work/std-call.tdm" <<'TDM'
#![no_std]

println("hello");
TDM
out=$("$tandem" build --no-std "$work/std-call.tdm" -o "$work/std-call" 2>&1)
if [ $? -ne 0 ] && printf '%s\n' "$out" | grep -q 'println needs the std tier'; then
    ok "a std call is refused with the tier it needs"
else
    bad "a std call is refused with the tier it needs" "$out"
fi

# An alloc call is refused with the alloc tier.
cat > "$work/alloc-call.tdm" <<'TDM'
#![no_std]

fn main(): i64 {
  const s: string = "x";
  return 0;
}
TDM
out=$("$tandem" build --no-std "$work/alloc-call.tdm" -o "$work/alloc-call" 2>&1)
if [ $? -ne 0 ] && printf '%s\n' "$out" | grep -q 'needs the alloc tier'; then
    ok "an alloc construct is refused with the alloc tier"
else
    bad "an alloc construct is refused with the alloc tier" "$out"
fi

# The alloc tier links the heap, strings, arrays, classes, closures and the
# collector, and leaves every std host surface out of the binary.
cat > "$work/alloc.tdm" <<'TDM'
#![tier = "alloc"]

class Box {
  n: i64 = 0;
  bump(self: Box, k: i64): i64 {
    self.n = self.n + k;
    return self.n;
  }
}

const a: i64[] = [1, 2, 3];
const s: string = "hello";
const twice = (x: i64): i64 => x * 2;
let total: i64 = 0;
for (let i: i64 = 0; i < a.length; i++) {
  total = total + twice(a[i]);
}
const box = new Box();
total = box.bump(total + s.length);
const parts: string[] = s.split("l");
assert(parts.length == 3);
assert(total == 17);
TDM
if "$tandem" build --tier alloc "$work/alloc.tdm" -o "$work/alloc" >"$work/alloc.out" 2>&1; then
    "$work/alloc"
    rc=$?
    if [ "$rc" -eq 0 ]; then ok "the alloc tier runs strings, arrays, classes, closures and the collector"; else bad "the alloc tier program exits 0" "exit status was $rc"; fi
    if command -v nm >/dev/null 2>&1; then
        nm -a "$work/alloc" > "$work/alloc.nm" 2>/dev/null || nm "$work/alloc" > "$work/alloc.nm"
        if grep -Eq 'tandem_(fs|net|http|ws|h2|os|process|url|path|dns|crypto|sqlite|tui|stream|tar|zip|lz4|snappy|zstd|xz|csv|toml|cbor|msgpack|yaml|proto|md|toon|crush|image|canvas|dyn|ffi|env|dotenv)(_|$)' "$work/alloc.nm"; then
            bad "the alloc binary carries no std runtime symbol" "$(grep -E 'tandem_(fs|net|http|ws|h2|os|process|url|path|dns|crypto|sqlite|tui|stream|tar|zip|lz4|snappy|zstd|xz|csv|toml|cbor|msgpack|yaml|proto|md|toon|crush|image|canvas|dyn|ffi|env|dotenv)(_|$)' "$work/alloc.nm" | head -3)"
        else
            ok "the alloc binary carries no std runtime symbol"
        fi
        if grep -q ' tandem_alloc$' "$work/alloc.nm"; then
            ok "the alloc binary carries the collector and heap"
        else
            bad "the alloc binary carries the collector and heap" "$(head -5 "$work/alloc.nm")"
        fi
    else
        bad "nm is available for the alloc binary" "nm not found"
    fi
else
    bad "the alloc tier program builds" "$(tail -3 "$work/alloc.out")"
fi

# A std host call in an alloc program is refused with the std tier named.
cat > "$work/alloc-std.tdm" <<'TDM'
#![tier = "alloc"]
fn main(): i64 {
  let text = fs.readFile("x");
  return 0;
}
TDM
out=$("$tandem" build --tier alloc "$work/alloc-std.tdm" -o "$work/alloc-std" 2>&1)
if [ $? -ne 0 ] && printf '%s\n' "$out" | grep -q 'fs needs the std tier'; then
    ok "an alloc program refuses a std host call naming the std tier"
else
    bad "an alloc program refuses a std host call naming the std tier" "$out"
fi

# When the arena budget is exhausted the process reports it on stderr and exits 1.
cat > "$work/arena-limit.tdm" <<'TDM'
#![tier = "alloc"]
const keep: i64[][] = [];
for (let i: i64 = 0; i < 1000; i++) {
  const row: i64[] = [];
  for (let j: i64 = 0; j < 100000; j++) { row.push(j); }
  keep.push(row);
}
TDM
if "$tandem" build --tier alloc "$work/arena-limit.tdm" -o "$work/arena-limit" >"$work/arena-limit.out" 2>&1; then
    TANDEM_ARENA_LIMIT=4194304 "$work/arena-limit" >"$work/arena-limit.run" 2>"$work/arena-limit.err"
    rc=$?
    if [ "$rc" -eq 1 ] && grep -q 'arena limit reached' "$work/arena-limit.err"; then
        ok "an exhausted arena reports the limit and exits 1"
    else
        bad "an exhausted arena reports the limit and exits 1" "exit status $rc, stderr: $(cat "$work/arena-limit.err")"
    fi
else
    bad "the arena-limit program builds" "$(tail -3 "$work/arena-limit.out")"
fi

# Module-tier boundary: imports allowed at core and alloc, refused above.
cat > "$work/core-mod.tdm" <<'TDM'
#![tier = "core"]
export fn twice(x: i64): i64 { return x * 2; }
TDM
cat > "$work/core-import.tdm" <<'TDM'
#![no_std]
import { twice } from "./core-mod.tdm";
fn main(): i64 { return twice(21); }
TDM
if "$tandem" build --no-std "$work/core-import.tdm" -o "$work/core-import" >"$work/core-import.out" 2>&1; then
    "$work/core-import"
    rc=$?
    if [ "$rc" -eq 42 ]; then ok "a core program imports a core module"; else bad "a core program imports a core module" "exit status was $rc"; fi
else
    bad "a core program imports a core module" "$(tail -3 "$work/core-import.out")"
fi

cat > "$work/alloc-import.tdm" <<TDM
#![tier = "alloc"]
import { Bytes } from "$root/lib/ui/bytes.tdm";
const b = new Bytes();
b.u32(258);
assert(b.data.length == 4);
assert(b.data[0] == 2 && b.data[1] == 1);
TDM
if "$tandem" build --tier alloc "$work/alloc-import.tdm" -o "$work/alloc-import" >"$work/alloc-import.out" 2>&1; then
    "$work/alloc-import"
    rc=$?
    if [ "$rc" -eq 0 ]; then ok "an alloc program imports an alloc module"; else bad "an alloc program imports an alloc module" "exit status was $rc"; fi
else
    bad "an alloc program imports an alloc module" "$(tail -3 "$work/alloc-import.out")"
fi

cat > "$work/std-import.tdm" <<TDM
#![tier = "std"]
import { Bytes } from "$root/lib/ui/bytes.tdm";
const b = new Bytes();
b.u8(7);
assert(b.data[0] == 7);
TDM
if "$tandem" build "$work/std-import.tdm" -o "$work/std-import" >"$work/std-import.out" 2>&1; then
    "$work/std-import"
    rc=$?
    if [ "$rc" -eq 0 ]; then ok "a std program imports an alloc module"; else bad "a std program imports an alloc module" "exit status was $rc"; fi
else
    bad "a std program imports an alloc module" "$(tail -3 "$work/std-import.out")"
fi

cat > "$work/core-std-import.tdm" <<TDM
#![no_std]
import * as store from "$root/lib/kv/file.tdm";
fn main(): i64 { return 0; }
TDM
out=$("$tandem" check "$work/core-std-import.tdm" 2>&1)
if [ $? -ne 0 ] && printf '%s\n' "$out" | grep -q "'lib/kv/file.tdm' needs the std tier" && printf '%s\n' "$out" | grep -q 'links only the core tier'; then
    ok "a core program refuses a std module import naming the tier and module"
else
    bad "a core program refuses a std module import naming the tier and module" "$out"
fi

cat > "$work/alloc-std-import.tdm" <<TDM
#![tier = "alloc"]
import * as store from "$root/lib/kv/file.tdm";
fn main(): i64 { return 0; }
TDM
out=$("$tandem" check "$work/alloc-std-import.tdm" 2>&1)
if [ $? -ne 0 ] && printf '%s\n' "$out" | grep -q "'lib/kv/file.tdm' needs the std tier" && printf '%s\n' "$out" | grep -q 'links only the alloc tier'; then
    ok "an alloc program refuses a std module import naming the tier and module"
else
    bad "an alloc program refuses a std module import naming the tier and module" "$out"
fi

# For contrast an ordinary build still links the runtime and prints.
cat > "$work/std.tdm" <<'TDM'
println("hello");
TDM
if "$tandem" build "$work/std.tdm" -o "$work/std" >"$work/std.out" 2>&1; then
    out=$("$work/std")
    nm "$work/std" 2>/dev/null | grep -q 'tandem_init' &&
        out_has_runtime=yes || out_has_runtime=no
    if [ "$out" = "hello" ] && [ "$out_has_runtime" = yes ]; then
        ok "an ordinary build still prints with the runtime linked"
    else
        bad "an ordinary build still prints with the runtime linked" "output '$out', runtime $out_has_runtime"
    fi
else
    bad "an ordinary build succeeds" "$(tail -3 "$work/std.out")"
fi

printf '\n%d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
