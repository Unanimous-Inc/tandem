#!/usr/bin/env bash
# The no-toolchain gate (docs/without-llvm.md, section 6): build and run a
# Tandem program with no C compiler or LLVM tool on PATH, and check that the
# produced binaries need no LLVM library.
#
# This is the S5 landing gate. It drives the own backend explicitly (the
# default still flips to it at S4) and fails while clang still compiles the C
# runtime; it passes only when a Tandem build starts no C compiler and no LLVM
# tool at all.
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=${TANDEM:-$root/bin/tandem}

if [ ! -x "$tandem" ]; then
    echo "tests/no-toolchain.sh: build the compiler first (make)" >&2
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

# A directory of stubs for every C compiler and LLVM tool a Tandem build could
# reach for. Each records its path and argv and exits 97, so a build that still
# wants one fails loudly instead of passing through a cache or a stray tool.
stubs="$work/stubs"
marker="$work/invoked"
mkdir -p "$stubs"
for tool in clang clang-23 cc gcc llvm-link llc ld.lld ld.gold; do
    cat > "$stubs/$tool" <<EOF
#!/bin/sh
{
    printf '%s' "$stubs/$tool"
    for a in "\$@"; do printf ' %s' "\$a"; done
    printf '\n'
} >> "$marker"
exit 97
EOF
    chmod +x "$stubs/$tool"
done

# The harness must be able to see an invocation before its silence proves
# anything. A stub that never writes the marker would pass this test by
# accident.
PATH="$stubs:$PATH" "$stubs/clang" --control >/dev/null 2>&1
control_rc=$?
if [ "$control_rc" -ne 97 ] || ! grep -q "$stubs/clang --control" "$marker"; then
    echo "tests/no-toolchain.sh: the stub harness did not record a control invocation" >&2
    exit 2
fi
: > "$marker"

resolved=$(PATH="$stubs:$PATH" command -v clang 2>/dev/null || true)
if [ "$resolved" = "$stubs/clang" ]; then
    ok "PATH resolves clang to the recording stub"
else
    bad "PATH resolves clang to the recording stub" "command -v clang answered '$resolved'"
fi

# A fresh cache: a warm runtime cache would hide a clang invocation the first
# build on a new machine would have made.
export PATH="$stubs:$PATH"
export XDG_CACHE_HOME="$work/cache"
unset TANDEM_CC TANDEM_LD TANDEM_TOOLCHAIN TANDEM_RUNTIME TANDEM_BACKEND TANDEM_LINKER TANDEM_LLD

marker_message() {
    local first path argv
    first=$(head -n 1 "$marker")
    path=${first%% *}
    if [ "$path" = "$first" ]; then argv=""; else argv=${first#* }; fi
    printf 'clang was invoked during a build: %s (argv: %s)' "$path" "$argv"
}

cat > "$work/std.tdm" <<'TDM'
println("no-toolchain");
TDM

cat > "$work/core.tdm" <<'TDM'
#![no_std]

fn main(): i64 {
  return 21;
}
TDM

# The own backend is the S5 path; the flag stays until S4 flips the default.
: > "$marker"
"$tandem" build --backend=own "$work/std.tdm" -o "$work/std" >"$work/std.build" 2>&1
std_rc=$?
std_inv=""
if [ -s "$marker" ]; then std_inv=$(marker_message); fi
: > "$marker"
"$tandem" build --backend=own --no-std "$work/core.tdm" -o "$work/core" >"$work/core.build" 2>&1
core_rc=$?
core_inv=""
if [ -s "$marker" ]; then core_inv=$(marker_message); fi

if [ -n "$std_inv" ]; then
    bad "the std build starts no C compiler or LLVM tool" "$std_inv"
    std_invoked=1
else
    ok "the std build starts no C compiler or LLVM tool"
    std_invoked=0
fi
if [ -n "$core_inv" ]; then
    bad "the --no-std core build starts no C compiler or LLVM tool" "$core_inv"
    core_invoked=1
else
    ok "the --no-std core build starts no C compiler or LLVM tool"
    core_invoked=0
fi

if [ "$std_rc" -eq 0 ]; then
    ok "the std program builds"
    out=$("$work/std" 2>&1)
    rc=$?
    if [ "$rc" -eq 0 ] && [ "$out" = "no-toolchain" ]; then
        ok "the std program runs and prints its output"
    else
        bad "the std program runs and prints its output" "exit $rc, output: $(printf '%s' "$out" | tr '\n' '|')"
    fi
else
    detail="exit $std_rc: $(tail -n 3 "$work/std.build" | tr '\n' '|')"
    if [ "$std_invoked" -eq 1 ]; then detail="$detail; $std_inv"; fi
    bad "the std program builds" "$detail"
fi

if [ "$core_rc" -eq 0 ]; then
    ok "the --no-std core program builds"
    "$work/core"
    rc=$?
    if [ "$rc" -eq 21 ]; then
        ok "the core program runs and returns 21"
    else
        bad "the core program runs and returns 21" "exit status was $rc"
    fi
else
    detail="exit $core_rc: $(tail -n 3 "$work/core.build" | tr '\n' '|')"
    if [ "$core_invoked" -eq 1 ]; then detail="$detail; $core_inv"; fi
    bad "the --no-std core program builds" "$detail"
fi

# needed_llvm BIN: print the LLVM-family sonames BIN needs, one per line.
# Returns 2 when no reader is available or the file is not an ELF/Mach-O at
# all. A freestanding tiny ELF with no program headers is clean: objdump -p
# refuses it, but it has no dynamic section and cannot load a shared library.
needed_llvm() {
    local bin=$1 out count magic
    if command -v objdump >/dev/null 2>&1; then
        if ! out=$(objdump -p "$bin" 2>/dev/null); then
            magic=$(od -An -tx1 -N4 "$bin" 2>/dev/null | tr -d ' \n')
            [ "$magic" = "7f454c46" ] || return 2
            return 0
        fi
        count=$(printf '%s\n' "$out" | grep -c 'NEEDED' || true)
        [ "$count" -gt 0 ] || return 0
        printf '%s\n' "$out" | awk '/NEEDED/ { for (i = 1; i <= NF; i++) if ($i ~ /^lib(LLVM|clang|lld)/) print $i }'
    elif command -v otool >/dev/null 2>&1; then
        out=$(otool -L "$bin" 2>/dev/null) || return 2
        printf '%s\n' "$out" | tail -n +2 | awk '{ print $1 }' | grep -E '/lib(LLVM|clang|lld)' || true
    else
        return 2
    fi
}

check_dt_needed() {
    local bin=$1 label=$2 libs
    if libs=$(needed_llvm "$bin"); then
        if [ -n "$libs" ]; then
            bad "$label" "DT_NEEDED names LLVM library(s): $(printf '%s' "$libs" | tr '\n' ' ')"
        else
            ok "$label"
        fi
    else
        bad "$label" "could not read DT_NEEDED from $bin with objdump -p or otool -L"
    fi
}

check_dt_needed "$tandem" "the compiler binary's DT_NEEDED is free of LLVM libraries"
if [ "$std_rc" -eq 0 ]; then
    check_dt_needed "$work/std" "the std binary's DT_NEEDED is free of LLVM libraries"
fi
if [ "$core_rc" -eq 0 ]; then
    check_dt_needed "$work/core" "the core binary's DT_NEEDED is free of LLVM libraries"
fi

printf '\n%d/%d passed\n' "$pass" "$((pass + fail))"
[ "$fail" -eq 0 ]
