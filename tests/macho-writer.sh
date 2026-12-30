#!/usr/bin/env bash
# The Mach-O 64 writer (compiler/macho.c) and its reader (`tandem objdump`):
#
#   - refuses duplicate symbols, out-of-range sections, misaligned sections,
#     symbols past their section, overlong names and unnamed symbols;
#   - writes a deterministic fixture and checks the mach_header_64,
#     LC_SEGMENT_64, LC_SYMTAB, LC_BUILD_VERSION, section_64, nlist_64 and
#     string-table bytes field by field;
#   - dumps the same object through `tandem objdump`, so the reader and writer
#     are checked against the same expected fields.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}
tandem=$root/bin/tandem

if [ ! -f "$root/compiler/macho.c" ]; then
    echo "tests: compiler/macho.c is missing" >&2
    exit 2
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

fail=0
bad() {
    fail=1
    printf 'FAIL  %s\n' "$1" >&2
}

if ! $cc -O2 -std=c11 -Wall -Wextra -Wno-unused-parameter -I "$root/compiler" \
    -o "$work/macho_writer_test" "$here/macho_writer_test.c" "$root/compiler/macho.c" \
    "$root/compiler/util.c"; then
    bad "compile macho_writer_test"
    exit 1
fi

if ! "$work/macho_writer_test" bad; then
    bad "negative API checks"
fi

if ! "$work/macho_writer_test" write "$work/object.o"; then
    bad "write and verify fixture object"
    exit 1
fi

if [ -x "$tandem" ]; then
    if ! "$tandem" objdump "$work/object.o" >"$work/dump.txt" 2>"$work/dump.err"; then
        bad "tandem objdump on the Mach-O fixture: $(cat "$work/dump.err")"
    else
        for want in \
            "format: Mach-O 64" \
            "machine: arm64" \
            "type: OBJECT" \
            "commands: 5 sizeofcmds=512" \
            "LC_SEGMENT_64 segname=__TEXT" \
            "section=__TEXT,__text" \
            "section=__DATA,__const" \
            "section=__DATA,__data" \
            "LC_SYMTAB symoff=" \
            "LC_BUILD_VERSION platform=macOS minos=14.0 sdk=14.0 ntools=0" \
            "LC_DYSYMTAB ilocalsym=0 nlocalsym=2 iextdefsym=2 nextdefsym=3 iundefsym=5 nundefsym=1" \
            "symbols: 6" \
            "relocations: 8" \
            "BRANCH26 pcrel=1 length=2 extern=1 symbol=5:_fixture_external" \
            "PAGE21 pcrel=1 length=2 extern=1 symbol=1:_fixture_msg" \
            "PAGEOFF12 pcrel=0 length=2 extern=1 symbol=1:_fixture_msg" \
            "UNSIGNED pcrel=0 length=3 extern=1 symbol=1:_fixture_msg" \
            "SUBTRACTOR pcrel=0 length=3 extern=1 symbol=1:_fixture_msg" \
            "UNSIGNED pcrel=0 length=3 extern=1 symbol=3:_fixture_table" \
            "UNSIGNED pcrel=0 length=3 extern=0 section=2" \
            "_fixture_entry type=SECT bind=GLOBAL sect=1" \
            "_fixture_external type=UNDF bind=GLOBAL sect=0"; do
            if ! grep -qF -- "$want" "$work/dump.txt"; then
                bad "objdump dump lacks \"$want\""
            fi
        done
        if ! grep -qF "_fixture_weak type=SECT bind=WEAK sect=1 desc=0x80" "$work/dump.txt"; then
            bad "objdump dump lacks the weak defined symbol"
        fi
    fi
    if ! "$work/macho_writer_test" scattered "$work/scattered.o"; then
        bad "write and verify the scattered relocation object"
    elif ! "$tandem" objdump "$work/scattered.o" >"$work/scattered.txt" 2>&1 ||
        ! grep -qF "BRANCH26 pcrel=1 length=2 scattered=1 value=0x1000" "$work/scattered.txt"; then
        bad "objdump dump of the scattered relocation object"
    fi
    if ! "$tandem" objdump --write-macho-fixture "$work/from_cli.o" >/dev/null 2>&1 ||
        [ ! -s "$work/from_cli.o" ]; then
        bad "tandem objdump --write-macho-fixture"
    elif ! cmp -s "$work/object.o" "$work/from_cli.o"; then
        bad "fixture from the CLI differs from the test fixture"
    fi
else
    echo "skip  tandem objdump (build bin/tandem first)"
fi

if [ "$fail" = 0 ]; then
    printf 'ok    Mach-O 64 writer: header, load commands, sections, symbols and objdump dump\n'
fi
exit "$fail"
