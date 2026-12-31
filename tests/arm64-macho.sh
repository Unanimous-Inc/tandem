#!/usr/bin/env bash
# The arm64 code generator wired to the Mach-O writer:
#
#   - a fixed hello IR module lowers through arm64_gen and becomes an
#     MH_OBJECT in compiler/arm64_macho.c;
#   - its text has call and page relocations, its constants and pointer slot
#     live in __DATA,__const, and the pointer slot carries UNSIGNED;
#   - `tandem objdump` reads the written object back and sees the sections,
#     symbols in local/extdef/undef order and every relocation.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}
tandem=$root/bin/tandem

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

fail=0
bad() {
    fail=1
    printf 'FAIL  %s\n' "$1" >&2
}

if ! $cc -O2 -g -std=c11 -Wall -Wextra -Wno-unused-parameter -I "$root/compiler" \
    -o "$work/arm64_macho_test" "$here/arm64_macho_test.c" \
    "$root/compiler/arm64_macho.c" "$root/compiler/arm64_gen.c" \
    "$root/compiler/arm64_abi.c" "$root/compiler/arm64_rt.c" \
    "$root/compiler/arm64.c" "$root/compiler/ir.c" "$root/compiler/macho.c" \
    "$root/compiler/util.c"; then
    bad "compile arm64_macho_test"
    exit 1
fi

if ! "$work/arm64_macho_test" "$work/hello.o"; then
    bad "end-to-end IR -> arm64 -> Mach-O hello"
    exit 1
fi
[ -s "$work/hello.o" ] || bad "hello object was not written"

if [ -x "$tandem" ]; then
    if ! "$tandem" objdump "$work/hello.o" >"$work/dump.txt" 2>"$work/dump.err"; then
        bad "tandem objdump on the generated hello object: $(cat "$work/dump.err")"
    else
        for want in \
            "format: Mach-O 64" \
            "machine: arm64" \
            "type: OBJECT" \
            "section=__TEXT,__text" \
            "section=__DATA,__const" \
            "sections: 2" \
            "LC_DYSYMTAB ilocalsym=0 nlocalsym=2 iextdefsym=2 nextdefsym=1 iundefsym=3 nundefsym=2" \
            "symbols: 5" \
            "relocations: 5" \
            "[0] _hello_msg type=SECT bind=LOCAL sect=2" \
            "[1] _hello_descriptor type=SECT bind=LOCAL sect=2" \
            "[2] _hello type=SECT bind=GLOBAL sect=1" \
            "[3] _write type=UNDF bind=GLOBAL sect=0" \
            "[4] _exit type=UNDF bind=GLOBAL sect=0" \
            "PAGE21 pcrel=1 length=2 extern=1 symbol=0:_hello_msg" \
            "PAGEOFF12 pcrel=0 length=2 extern=1 symbol=0:_hello_msg" \
            "BRANCH26 pcrel=1 length=2 extern=1 symbol=3:_write" \
            "BRANCH26 pcrel=1 length=2 extern=1 symbol=4:_exit" \
            "UNSIGNED pcrel=0 length=3 extern=1 symbol=0:_hello_msg"; do
            if ! grep -qF -- "$want" "$work/dump.txt"; then
                bad "objdump dump lacks \"$want\""
            fi
        done
        order=$(awk '/^symbols:/{inside=1; next} inside && /^  \[[0-9]+\] /{sub(/^  \[[0-9]+\] /, ""); split($0, a, " "); print a[1]} /^relocations:/{inside=0}' "$work/dump.txt" | tr '\n' ' ')
        if [ "$order" != "_hello_msg _hello_descriptor _hello _write _exit " ]; then
            bad "symbol table order is \"$order\""
        fi
    fi
else
    echo "skip  tandem objdump (build bin/tandem first)"
fi

if [ "$fail" = 0 ]; then
    printf 'ok    arm64 Mach-O: IR -> arm64 -> MH_OBJECT sections, symbols and relocations\n'
fi
exit "$fail"
