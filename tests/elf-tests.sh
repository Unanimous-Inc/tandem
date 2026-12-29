#!/usr/bin/env bash
# ELF64 writer tests (compiler/elf.c).
#
# Builds the fixture object with the writer, cross-checks its sections,
# symbols and relocations against readelf, links it with ld.lld, runs the
# result and compares its output with the same program built by the C
# compiler. The object carries .note.GNU-stack; the linked binary's
# GNU_STACK program header must not be executable.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

fail=0
bad() {
    fail=1
    printf 'FAIL  %s\n' "$1" >&2
}

if ! $cc -O2 -std=c11 -Wall -Wextra -Wno-unused-parameter -I "$root/compiler" \
    -o "$work/elf_test" "$here/elf_test.c" "$root/compiler/elf.c"; then
    bad "compile elf_test"
    exit 1
fi

if ! "$work/elf_test" bad; then
    bad "negative API checks"
fi

if ! "$work/elf_test" write "$work/object.o" "$work/manifest.txt"; then
    bad "write fixture object"
    exit 1
fi

if ! python3 "$here/elf-crosscheck.py" "$work/object.o" "$work/manifest.txt"; then
    bad "readelf cross-check"
    exit 1
fi

cat > "$work/twin.c" <<'EOF'
#include <stdio.h>
int add(int a, int b) { return a + b; }
int main(void) {
    printf("sum=%d\n", add(2, 3));
    return 0;
}
EOF
if ! $cc -O0 "$work/twin.c" -o "$work/twin"; then
    bad "build the C twin"
    exit 1
fi
want=$("$work/twin") || { bad "run the C twin"; exit 1; }

linked=0
if command -v ld.lld >/dev/null 2>&1; then
    crt1=$($cc -print-file-name=crt1.o)
    crti=$($cc -print-file-name=crti.o)
    crtn=$($cc -print-file-name=crtn.o)
    libcdir=$(dirname "$($cc -print-file-name=libc.so)")
    dyn=$($cc -print-file-name=ld-linux-x86-64.so.2)
    [ -f "$dyn" ] || dyn=/lib64/ld-linux-x86-64.so.2
    if [ -f "$crt1" ] && [ -f "$crti" ] && [ -f "$crtn" ] &&
        [ -f "$dyn" ] &&
        ld.lld -m elf_x86_64 -dynamic-linker "$dyn" -o "$work/prog" \
            "$crt1" "$crti" "$work/object.o" -L"$libcdir" -lc "$crtn"; then
        linked=1
        how=ld.lld
    else
        bad "ld.lld link of the own object"
    fi
fi
if [ "$linked" = 0 ] && [ "$fail" = 0 ]; then
    # No ld.lld on this host: link through the system linker instead.
    if $cc -no-pie "$work/object.o" -o "$work/prog"; then
        linked=1
        how="$cc"
    else
        bad "link of the own object"
    fi
fi

if [ "$linked" = 1 ]; then
    got=$("$work/prog") || bad "run the linked object"
    if [ "${got:-}" != "$want" ]; then
        bad "linked object output '$got', expected '$want'"
    else
        printf 'ok    ELF64 writers: readelf cross-check, %s link, run (%s)\n' \
            "$how" "$got"
    fi
    if readelf -lW "$work/prog" | awk '/GNU_STACK/{print $7}' | grep -q E; then
        bad ".note.GNU-stack did not keep the linked stack non-executable"
    fi
fi

exit "$fail"
