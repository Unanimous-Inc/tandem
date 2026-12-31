#!/usr/bin/env bash
# The own backend end to end through our own objects (S4 of
# docs/without-llvm.md): the x64 emitter's text is assembled by our own
# assembler into an ELF64 object, written by compiler/elf.c, and linked by
# ld.lld with no C compiler driver.
#
# The proof that clang is not on the path is a stub directory whose clang, cc,
# gcc, llvm-link and llc write their argv to a log and exit 97. The runtime
# cache is warmed once with the real compiler (until S5 the runtime's C is the
# one remaining clang invocation), then both a core and a std program are built
# with the stub first on PATH and must succeed with an empty log.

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
export XDG_CACHE_HOME="$work/cache"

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

skip=0
skip_group() {
    skip=$((skip + 1))
    printf 'skip  %s (%s)\n' "$1" "$2"
}

# The own link drives the linker TANDEM_LLD names, or GNU ld when it is unset;
# this suite pins ld.lld while it is the scaffold. Find it the way the release
# build does: the TANDEM_LLD override, the bundled toolchain beside the
# compiler, then PATH. A runner with no linker skips the link-dependent std
# groups instead of reporting red; the v5 path allows LLD as the scaffold until
# the own linker lands.
find_lld() {
    if [ -n "${TANDEM_LLD:-}" ]; then
        if [ -x "$TANDEM_LLD" ]; then printf '%s\n' "$TANDEM_LLD"; return 0; fi
        if command -v "$TANDEM_LLD" >/dev/null 2>&1; then
            command -v "$TANDEM_LLD"
            return 0
        fi
    fi
    exe_dir=$(dirname "$tandem")
    for dir in "$exe_dir/toolchain" "$exe_dir/../toolchain" "$exe_dir/../lib/tandem/toolchain"; do
        if [ -x "$dir/bin/ld.lld" ]; then
            printf '%s\n' "$dir/bin/ld.lld"
            return 0
        fi
    done
    if command -v ld.lld >/dev/null 2>&1; then command -v ld.lld; return 0; fi
    return 1
}

lld=$(find_lld || true)
if [ -n "$lld" ]; then
    export TANDEM_LLD="$lld"
fi

# The stub directory: every C compiler and LLVM tool records and refuses.
stub=$work/stub
mkdir -p "$stub"
for tool in clang clang-23 cc gcc llvm-link llc; do
    cat > "$stub/$tool" <<EOF
#!/bin/sh
echo "$tool \$*" >> "$work/invoked.log"
exit 97
EOF
    chmod +x "$stub/$tool"
done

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

cat > "$work/std.tdm" <<'TDM'
println("own objects");
TDM

# Warm the runtime cache through the ordinary own build (clang is allowed for
# the runtime's C until S5).
if [ -z "$lld" ]; then
    skip_group "own std build warms the runtime cache" "no ld.lld for the own link"
elif "$tandem" build --backend own "$work/std.tdm" -o "$work/std-warm" >"$work/warm.out" 2>&1; then
    ok "own std build warms the runtime cache"
else
    bad "own std build warms the runtime cache" "$(tr '\n' ' ' <"$work/warm.out")"
fi
rm -f "$work/invoked.log"

# Core tier: no runtime at all, so this build must never reach clang.
if PATH="$stub:$PATH" TANDEM_CC="$stub/clang" "$tandem" build --backend own --no-std \
        "$work/core.tdm" -o "$work/core" >"$work/core.out" 2>&1 &&
   [ -x "$work/core" ]; then
    if [ ! -e "$work/invoked.log" ]; then
        ok "own core build with a clang stub does not invoke clang"
    else
        bad "own core build with a clang stub does not invoke clang" \
            "$(tr '\n' ' ' <"$work/invoked.log")"
    fi
    "$work/core"
    rc=$?
    if [ "$rc" -eq 21 ]; then
        ok "the core binary runs and returns 21"
    else
        bad "the core binary runs and returns 21" "exit status was $rc"
    fi
else
    bad "own core build with a clang stub succeeds" "$(tr '\n' ' ' <"$work/core.out")"
fi

# Std tier with the runtime cached: the program compile must not reach clang.
rm -f "$work/invoked.log"
# Drop the compiled Tandem port objects so this build must build them itself;
# only the C runtime objects stay cached.
rm -rf "$XDG_CACHE_HOME"/tandem/tdm-runtime-*
if [ -z "$lld" ]; then
    skip_group "own std build with a clang stub does not invoke clang for the program" \
        "no ld.lld for the own link"
    skip_group "the std binary prints its line" "no ld.lld for the own link"
elif PATH="$stub:$PATH" TANDEM_CC="$stub/clang" "$tandem" build --backend own \
        "$work/std.tdm" -o "$work/std" >"$work/std.out" 2>&1 &&
   [ -x "$work/std" ]; then
    if [ ! -e "$work/invoked.log" ]; then
        ok "own std build with a clang stub does not invoke clang for the program"
    else
        bad "own std build with a clang stub does not invoke clang for the program" \
            "$(tr '\n' ' ' <"$work/invoked.log")"
    fi
    got=$("$work/std" 2>&1)
    if [ "$got" = "own objects" ]; then
        ok "the std binary prints its line"
    else
        bad "the std binary prints its line" "got: $got"
    fi
else
    bad "own std build with a clang stub succeeds" "$(tr '\n' ' ' <"$work/std.out")"
fi

# The object the build wrote is an ELF64 relocatable that our reader and
# readelf both accept.
if "$tandem" build --backend own --no-std --keep "$work/core.tdm" -o "$work/kept" \
        >"$work/kept.out" 2>&1 && [ -f "$work/kept.o" ]; then
    if "$tandem" objdump "$work/kept.o" >"$work/kept.dump" 2>"$work/obj.err" &&
       grep -q "format: ELF64" "$work/kept.dump" &&
       grep -q "\.text type=PROGBITS flags=AX" "$work/kept.dump" &&
       grep -q "type: REL" "$work/kept.dump"; then
        ok "the kept object is ELF64 and tandem objdump reads it"
    else
        bad "the kept object is ELF64 and tandem objdump reads it" \
            "$(tr '\n' ' ' <"$work/obj.err")"
    fi
    if command -v readelf >/dev/null 2>&1; then
        if readelf -h -S "$work/kept.o" >"$work/readelf.txt" 2>"$work/readelf.err" &&
           [ ! -s "$work/readelf.err" ] &&
           grep -q "REL (Relocatable file)" "$work/readelf.txt" &&
           grep -q "\.text " "$work/readelf.txt"; then
            ok "readelf accepts the kept object without warnings"
        else
            bad "readelf accepts the kept object without warnings" \
                "$(tr '\n' ' ' <"$work/readelf.err")"
        fi
    fi
else
    bad "own build --keep writes the object" "$(tr '\n' ' ' <"$work/kept.out")"
fi

# The LLVM path still builds and runs (S4 keeps it until S8 removes it).
if "$tandem" build --backend llvm --no-std "$work/core.tdm" -o "$work/core-llvm" \
        >"$work/llvm.out" 2>&1; then
    "$work/core-llvm"
    rc=$?
    if [ "$rc" -eq 21 ]; then
        ok "--backend llvm still builds and runs"
    else
        bad "--backend llvm still builds and runs" "exit status was $rc"
    fi
else
    bad "--backend llvm still builds and runs" "$(tr '\n' ' ' <"$work/llvm.out")"
fi

printf '%s passed, %s failed' "$pass" "$fail"
if [ "$skip" -gt 0 ]; then printf ', %s skipped' "$skip"; fi
printf '\n'
[ "$fail" = 0 ]
