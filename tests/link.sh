#!/usr/bin/env bash
# Direct linking with ld.lld: compiler/link.c builds the linker's own argv
# (startup objects, dynamic linker path, libraries) with no clang or cc driver.
#
# A C-compiled PIE object stands in for the own emitter's object until the own
# backend produces one; the point under test is the link line and the run.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

if ! command -v "${TANDEM_LLD:-ld.lld}" >/dev/null 2>&1; then
    echo "skip  link (no ld.lld on PATH)"
    exit 0
fi
# Pin the linker this file is named for: link.c defaults to GNU ld now.
TANDEM_LLD=$(command -v "${TANDEM_LLD:-ld.lld}")
export TANDEM_LLD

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

# The driver and the linker source, compiled apart from the compiler binary.
if ! $cc -O2 -std=c11 -Wall -Wextra -I "$root/compiler" -c "$root/compiler/link.c" -o "$work/link.o" 2>"$work/cc.err"; then
    bad "compile link.c" "$(tr '\n' ' ' <"$work/cc.err")"
    printf '%s passed, %s failed\n' "$pass" "$fail"
    exit 1
fi
ok "compile link.c"
if ! $cc -O2 -std=c11 -Wall -Wextra -I "$root/compiler" "$here/link_driver.c" "$work/link.o" -o "$work/link_driver" 2>"$work/cc.err"; then
    bad "compile link_driver" "$(tr '\n' ' ' <"$work/cc.err")"
    printf '%s passed, %s failed\n' "$pass" "$fail"
    exit 1
fi
ok "compile link_driver"

# One PIE object, linked with lld for real.
if ! $cc -O1 -fPIE -c "$here/link_fixture.c" -o "$work/fixture.o" 2>"$work/cc.err"; then
    bad "compile fixture" "$(tr '\n' ' ' <"$work/cc.err")"
    printf '%s passed, %s failed\n' "$pass" "$fail"
    exit 1
fi

if "$work/link_driver" "$work/prog" "$work/fixture.o" >"$work/link.out" 2>"$work/link.err"; then
    ok "ld.lld links the PIE without a C driver"
else
    bad "ld.lld links the PIE without a C driver" "$(tr '\n' ' ' <"$work/link.err")"
fi

if [ -x "$work/prog" ] && "$work/prog" >"$work/run.out" 2>"$work/run.err"; then
    if [ "$(cat "$work/run.out")" = "own link" ]; then
        ok "the linked binary runs and prints its line"
    else
        bad "the linked binary runs and prints its line" "got $(cat "$work/run.out")"
    fi
else
    bad "the linked binary runs and prints its line" "$(tr '\n' ' ' <"$work/run.err")"
fi

if command -v readelf >/dev/null 2>&1; then
    needs=$(readelf -d "$work/prog" 2>/dev/null | grep NEEDED | sed 's/.*\[\(.*\)\]/\1/' | tr '\n' ' ')
    case "$needs" in
        *libLLVM* | *libclang* | *liblld*) bad "binary needs no LLVM libraries" "NEEDED: $needs" ;;
        *) ok "binary needs no LLVM libraries" ;;
    esac
    if readelf -h "$work/prog" 2>/dev/null | grep -q "DYN"; then
        ok "binary is a PIE (DYN)"
    else
        bad "binary is a PIE (DYN)" "readelf -h did not say DYN"
    fi
fi

# An object with an undefined reference must make the link fail and the driver
# report a non-zero status.
if $cc -O1 -fPIE -c "$here/link_fixture_bad.c" -o "$work/bad.o" 2>"$work/cc.err"; then
    if "$work/link_driver" "$work/badprog" "$work/bad.o" >"$work/bad.out" 2>"$work/bad.err"; then
        bad "ld.lld refuses an undefined reference" "link succeeded"
    else
        ok "ld.lld refuses an undefined reference"
    fi
else
    bad "compile the bad fixture" "$(tr '\n' ' ' <"$work/cc.err")"
fi

printf '%s passed, %s failed\n' "$pass" "$fail"
[ "$fail" = 0 ]
