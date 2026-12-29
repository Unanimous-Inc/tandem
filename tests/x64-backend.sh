#!/usr/bin/env bash
# The own (frame-slot) x86-64 backend: the integer core and examples/01-hello.tdm.
#
# Every case is built twice, once through the LLVM path and once through
# `--backend=own -O0`, and both the exit status (core tier) or stdout (std
# tier) must match. Requires clang for the runtime and the assembler.
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=${TANDEM:-$root/bin/tandem}
export TANDEM_CC=${TANDEM_CC:-clang}

if [ ! -x "$tandem" ]; then
    echo "tests/x64-backend.sh: build the compiler first (make)" >&2
    exit 2
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
pass=0
fail=0
ok() { pass=$((pass + 1)); printf 'ok    %s\n' "$1"; }
bad() { fail=$((fail + 1)); printf 'FAIL  %s\n        %s\n' "$1" "$2"; }

cat > "$work/gcd.tdm" <<'TDM'
#![no_std]

fn gcd(a: i64, b: i64): i64 {
  while (b != 0) {
    const t: i64 = a % b;
    a = b;
    b = t;
  }
  return a;
}

fn main(): i64 { return gcd(1071, 462); }
TDM

cat > "$work/core.tdm" <<'TDM'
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

cat > "$work/calls.tdm" <<'TDM'
#![no_std]

fn sum8(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64, g: i64, h: i64): i64 {
  return a + b * 2 + c * 3 + d * 4 + e * 5 + f * 6 + g * 7 + h * 8;
}
fn fact(n: i64): i64 {
  if (n <= 1) { return 1; }
  return n * fact(n - 1);
}
fn main(): i64 {
  let x: i64 = sum8(1, 2, 3, 4, 5, 6, 7, 8);
  let f: i64 = fact(5);
  let i: i64 = 0;
  let s: i64 = 0;
  while (i < 10) {
    i = i + 1;
    if (i == 5) { break; }
    s = s + i;
  }
  if (x == 204 && f == 120 && s == 10) { return 42; }
  return 0;
}
TDM

check_exit() {
    local name=$1 file=$2 want=$3
    if ! "$tandem" build --backend=own --no-std -O0 "$file" -o "$work/own" >"$work/own.err" 2>&1; then
        bad "$name builds under --backend=own" "$(tail -2 "$work/own.err")"
        return
    fi
    "$work/own"; local rc=$?
    if [ "$rc" -eq "$want" ]; then ok "$name exits $want"
    else bad "$name exits $want" "own backend returned $rc"; fi
    if "$tandem" build --no-std -O0 "$file" -o "$work/llvm" >"$work/llvm.err" 2>&1; then
        "$work/llvm"; local rc2=$?
        if [ "$rc2" -ne "$want" ]; then bad "$name llvm reference" "llvm returned $rc2"; fi
    fi
}

check_exit "gcd (i64 div/rem, while)" "$work/gcd.tdm" 21
check_exit "core loop (globals, for, continue)" "$work/core.tdm" 5
check_exit "core calls (8 args, recursion, break)" "$work/calls.tdm" 42

# examples/01-hello.tdm: the same stdout through both backends at -O0.
if "$tandem" build --backend=own -O0 "$root/examples/01-hello.tdm" -o "$work/hello-own" >"$work/hello-own.err" 2>&1; then
    "$work/hello-own" >"$work/hello-own.out" 2>"$work/hello-own.errout"
    if "$tandem" build -O0 "$root/examples/01-hello.tdm" -o "$work/hello-llvm" >"$work/hello-llvm.err" 2>&1; then
        "$work/hello-llvm" >"$work/hello-llvm.out" 2>/dev/null
        if cmp -s "$work/hello-own.out" "$work/hello-llvm.out"; then
            ok "01-hello.tdm matches the LLVM path under --backend=own -O0"
        else
            bad "01-hello.tdm matches the LLVM path" "$(diff "$work/hello-llvm.out" "$work/hello-own.out" | head -5)"
        fi
    else
        bad "01-hello.tdm llvm reference builds" "$(tail -2 "$work/hello-llvm.err")"
    fi
else
    bad "01-hello.tdm builds under --backend=own -O0" "$(tail -3 "$work/hello-own.err")"
fi

echo "x64 backend: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
