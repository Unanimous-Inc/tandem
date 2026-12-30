#!/usr/bin/env bash
# The v5.1 tiny writer (compiler/tiny.c): freestanding single-segment ELF
# executables with no section headers, no libc and no linker. It is the own
# backend's default for the core tier; --tiny is accepted and asks for it too,
# while std-tier programs build the richer binary automatically.
#
# Checks the 80-byte constant-exit floor, a write+exit hello, a real core
# program against its normal build, the own-backend default, and the std-tier
# fallback (including --tiny on std).

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "tests: build the compiler first (make)" >&2
    exit 2
fi

work=$(cd "$(mktemp -d)" && pwd -P)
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

cat > "$work/exit.tdm" <<'TDM'
#![no_std]
fn main(): i64 { return 42; }
TDM

cat > "$work/answer.tdm" <<'TDM'
#![no_std]
fn answer(): i64 { return 42; }
fn main(): i64 { return answer(); }
TDM

cat > "$work/hello.tdm" <<'TDM'
#![no_std]
fn main(): i64 {
  writeByte(104);
  writeByte(101);
  writeByte(108);
  writeByte(108);
  writeByte(111);
  writeByte(10);
  return 0;
}
TDM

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

cat > "$work/std.tdm" <<'TDM'
println("not core");
TDM

# 1. The constant-exit floor: the 80-byte header-overlapped ELF runs.
if "$tandem" build --tiny "$work/exit.tdm" -o "$work/exit" >"$work/exit.out" 2>&1; then
    n=$(stat -c '%s' "$work/exit")
    if [ "$n" -le 80 ]; then
        ok "constant exit builds at the 80-byte floor ($n bytes)"
    else
        bad "constant exit builds at the 80-byte floor" "$n bytes"
    fi
    "$work/exit"
    rc=$?
    if [ "$rc" -eq 42 ]; then
        ok "the 80-byte exit binary returns 42"
    else
        bad "the 80-byte exit binary returns 42" "exit status $rc"
    fi
else
    bad "constant exit tiny build" "$(tr '\n' ' ' <"$work/exit.out")"
fi

# 1b. Optimisation inlining must not push a constant exit off the floor.
if "$tandem" build --tiny "$work/answer.tdm" -o "$work/answer" >"$work/answer.out" 2>&1; then
    n=$(stat -c '%s' "$work/answer")
    if [ "$n" -le 80 ]; then
        ok "a constant exit through a helper stays at the 80-byte floor ($n bytes)"
    else
        bad "a constant exit through a helper stays at the 80-byte floor" "$n bytes"
    fi
    "$work/answer"
    rc=$?
    if [ "$rc" -eq 42 ]; then
        ok "the helper constant exit binary returns 42"
    else
        bad "the helper constant exit binary returns 42" "exit status $rc"
    fi
else
    bad "helper constant exit tiny build" "$(tr '\n' ' ' <"$work/answer.out")"
fi

# 2. A write+exit hello: a few hundred bytes, the right output.
if "$tandem" build --tiny "$work/hello.tdm" -o "$work/hello" >"$work/hello.out" 2>&1; then
    n=$(stat -c '%s' "$work/hello")
    if [ "$n" -le 512 ]; then
        ok "hello builds within a few hundred bytes ($n bytes)"
    else
        bad "hello builds within a few hundred bytes" "$n bytes"
    fi
    got=$("$work/hello" 2>&1)
    rc=$?
    if [ "$got" = "hello" ] && [ "$rc" -eq 0 ]; then
        ok "hello prints hello and exits 0"
    else
        bad "hello prints hello and exits 0" "rc=$rc output='$got'"
    fi
    if command -v readelf >/dev/null 2>&1; then
        if readelf -S "$work/hello" 2>&1 | grep -q "There are no sections"; then
            ok "hello carries no section headers"
        else
            bad "hello carries no section headers" "$(readelf -S "$work/hello" 2>&1 | head -2 | tr '\n' ' ')"
        fi
    fi
else
    bad "hello tiny build" "$(tr '\n' ' ' <"$work/hello.out")"
fi

# 2b. The own backend builds a core program small by default, with no flag.
if "$tandem" build --backend own --no-std "$work/exit.tdm" -o "$work/exit-own" >"$work/own.out" 2>&1; then
    n=$(stat -c '%s' "$work/exit-own")
    if [ "$n" -le 80 ]; then
        ok "own backend core default is tiny ($n bytes)"
    else
        bad "own backend core default is tiny" "$n bytes"
    fi
    "$work/exit-own"
    rc=$?
    if [ "$rc" -eq 42 ]; then
        ok "the own-default exit binary returns 42"
    else
        bad "the own-default exit binary returns 42" "exit status $rc"
    fi
else
    bad "own backend core default build" "$(tr '\n' ' ' <"$work/own.out")"
fi

if "$tandem" build --backend own --no-std "$work/hello.tdm" -o "$work/hello-own" >"$work/hello-own.out" 2>&1 &&
   [ "$("$work/hello-own" 2>&1)" = "hello" ]; then
    n=$(stat -c '%s' "$work/hello-own")
    if [ "$n" -le 512 ]; then
        ok "own backend hello default is tiny ($n bytes)"
    else
        bad "own backend hello default is tiny" "$n bytes"
    fi
else
    bad "own backend hello default build" "$(tr '\n' ' ' <"$work/hello-own.out")"
fi

# 2c. --tiny remains accepted on a core program (same freestanding result).
if "$tandem" build --tiny "$work/exit.tdm" -o "$work/exit-flag" >"$work/flag.out" 2>&1; then
    n=$(stat -c '%s' "$work/exit-flag")
    if [ "$n" -le 80 ]; then
        ok "--tiny stays accepted on core ($n bytes)"
    else
        bad "--tiny stays accepted on core" "$n bytes"
    fi
else
    bad "--tiny stays accepted on core" "$(tr '\n' ' ' <"$work/flag.out")"
fi

# 3. A real core-tier program beside its normal build.
if "$tandem" build --tiny "$work/gcd.tdm" -o "$work/gcd.tiny" >"$work/gcd.out" 2>&1 &&
   "$tandem" build "$work/gcd.tdm" -o "$work/gcd.normal" >>"$work/gcd.out" 2>&1; then
    nt=$(stat -c '%s' "$work/gcd.tiny")
    nn=$(stat -c '%s' "$work/gcd.normal")
    if [ "$nt" -lt 1024 ] && [ "$nt" -lt "$nn" ]; then
        ok "gcd tiny is ${nt} bytes beside the normal ${nn} bytes"
    else
        bad "gcd tiny beats its normal build" "tiny=$nt normal=$nn"
    fi
    "$work/gcd.tiny"
    rt=$?
    "$work/gcd.normal"
    rn=$?
    if [ "$rt" -eq 21 ] && [ "$rn" -eq 21 ]; then
        ok "the tiny gcd binary returns the same 21 as the normal build"
    else
        bad "the tiny gcd binary returns the same 21 as the normal build" "tiny=$rt normal=$rn"
    fi
else
    bad "gcd tiny and normal builds" "$(tr '\n' ' ' <"$work/gcd.out")"
fi

# 4. A std-tier program keeps the richer output automatically; --tiny on it
#    must build and run rather than fail.
if "$tandem" build --tiny "$work/std.tdm" -o "$work/std.bin" >"$work/std.out" 2>&1 && [ -x "$work/std.bin" ]; then
    got=$("$work/std.bin" 2>&1)
    if [ "$got" = "not core" ]; then
        ok "--tiny on a std program falls back to the full binary and runs it"
    else
        bad "--tiny on a std program falls back to the full binary and runs it" "output '$got'"
    fi
else
    bad "--tiny on a std program falls back to the full binary and runs it" "$(tr '\n' ' ' <"$work/std.out")"
fi

# 5. The default (LLVM) core path is unchanged by the tiny default.
if "$tandem" build --backend llvm --no-std "$work/exit.tdm" -o "$work/exit-llvm" >"$work/llvm.out" 2>&1 &&
   [ -x "$work/exit-llvm" ]; then
    n=$(stat -c '%s' "$work/exit-llvm")
    "$work/exit-llvm"
    rc=$?
    if [ "$n" -gt 80 ] && [ "$rc" -eq 42 ]; then
        ok "the explicit LLVM core path still builds a full binary ($n bytes)"
    else
        bad "the explicit LLVM core path still builds a full binary" "size=$n rc=$rc"
    fi
else
    bad "the explicit LLVM core path still builds a full binary" "$(tr '\n' ' ' <"$work/llvm.out")"
fi

printf '%s passed, %s failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
