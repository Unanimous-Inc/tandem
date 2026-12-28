#!/usr/bin/env bash
# Measure the core-tier guide examples: binary bytes and tandem_ symbols.
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
tandem=${TANDEM:-$root/bin/tandem}
export TANDEM_CC=${TANDEM_CC:-clang}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

cat > "$work/hello.tdm" <<'TDM'
#![no_std]
fn main(): i64 { return 0; }
TDM
cat > "$work/echo.tdm" <<'TDM'
#![no_std]
fn main(): i64 {
  while (true) {
    const c: i64 = readByte();
    if (c < 0) break;
    if (writeByte(c) != 1) return 1;
  }
  return 0;
}
TDM
cat > "$work/upper.tdm" <<'TDM'
#![no_std]
fn main(): i64 {
  while (true) {
    const c: i64 = readByte();
    if (c < 0) break;
    let out: i64 = c;
    if (c >= 97 && c <= 122) out = c - 32;
    if (writeByte(out) != 1) return 1;
  }
  return 0;
}
TDM

printf '| program | binary bytes | tandem_ symbols |\n'
printf '| --- | ---: | ---: |\n'
for name in hello echo upper; do
    "$tandem" build --no-std "$work/$name.tdm" -o "$work/$name" >/dev/null 2>&1 || {
        echo "build failed: $name" >&2
        exit 1
    }
    size=$(wc -c < "$work/$name")
    syms=$(nm -a "$work/$name" 2>/dev/null | awk '{print $3}' | grep -c '^tandem_' || true)
    printf '| %s | %s | %s |\n' "$name" "$size" "$syms"
done
