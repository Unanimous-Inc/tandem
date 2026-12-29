#!/usr/bin/env bash
# The SysV x86-64 calling convention module's proof: compiler/x64_abi.c emits
# assembly that the host C compiler links against C probes. Argument registers,
# stack placement, struct eightbytes and returns, callee-saved preservation,
# 16-byte stack alignment, variadic al and the register-save area/va_list, and
# the frame layout with slots, saves, varargs and outgoing stack arguments are
# each checked by running the linked binary.
#
#   ./tests/x64-abi.sh

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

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

cflags="-O2 -std=c11 -Wall -Wextra -fno-omit-frame-pointer -I $root/compiler"

if ! $cc $cflags -o "$work/x64_abi_test" "$here/x64_abi_test.c" \
        "$root/compiler/x64_abi.c" "$root/compiler/util.c" 2>"$work/gen.log"; then
    cat "$work/gen.log" >&2
    bad "the ABI test generator builds" "compile error"
    exit 1
fi
ok "the ABI test generator builds"

if ! "$work/x64_abi_test" 2>"$work/unit.log"; then
    bad "the ABI layout unit assertions" "$(cat "$work/unit.log" | tr '\n' '|')"
else
    ok "the ABI layout unit assertions"
fi

if ! "$work/x64_abi_test" "$work/abi.s" >/dev/null 2>"$work/gen.err"; then
    bad "the ABI assembly is generated" "$(cat "$work/gen.err" | tr '\n' '|')"
else
    ok "the ABI assembly is generated"
fi

if ! $cc -c "$work/abi.s" -o "$work/abi.o" 2>"$work/as.log"; then
    cat "$work/as.log" >&2
    bad "the generated assembly assembles" "assembler error"
    exit 1
fi
ok "the generated assembly assembles"

if ! $cc $cflags -o "$work/probe" "$here/x64_abi_probe.c" "$work/abi.o" \
        2>"$work/link.log"; then
    cat "$work/link.log" >&2
    bad "the C probe links against the generated code" "link error"
    exit 1
fi
ok "the C probe links against the generated code"

if "$work/probe" >"$work/probe.out" 2>"$work/probe.err"; then
    while IFS= read -r line; do
        case "$line" in
            ok\ *) ok "${line#ok    }" ;;
        esac
    done <"$work/probe.out"
else
    cat "$work/probe.err" >&2
    while IFS= read -r line; do
        case "$line" in
            ok\ *) ok "${line#ok    }" ;;
            FAIL\ *) bad "${line#FAIL  }" "see probe stderr" ;;
        esac
    done <"$work/probe.out"
    fail=$((fail + 1))
fi

if [ "$fail" -ne 0 ]; then
    echo "x64-abi: $pass passed, $fail failed" >&2
    exit 1
fi
echo "x64-abi: $pass checks passed"
