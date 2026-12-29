#!/usr/bin/env bash
# The ELF64 object writer and its reader.
#
# One fixture object is written through compiler/elf.c, read back through
# `tandem objdump`, cross-checked by binutils' readelf, linked by ld.lld with no
# C driver in the line, and run. The fixture talks to the kernel directly
# (write, exit) so the link needs no libc, and its helper function and data
# pointer exercise R_X86_64_PLT32, R_X86_64_PC32 and R_X86_64_64.
#
# A reader that only agrees with its writer proves nothing, so the readelf
# checks parse the same bytes independently, and the linked binary is the proof
# that a linker accepts the object.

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

skip() {
    printf 'skip  %s (%s)\n' "$1" "$2"
}

# --- write the fixture object ---------------------------------------------

obj=$work/fixture.o
if "$tandem" objdump --write-fixture "$obj" >"$work/write.out" 2>"$work/write.err" &&
   [ -s "$obj" ]; then
    ok "write-fixture"
else
    bad "write-fixture" "$(tr '\n' ' ' <"$work/write.err")"
    printf '%s passed, %s failed\n' "$pass" "$fail"
    exit 1
fi

magic=$(od -An -tx1 -N4 "$obj" | tr -d ' \n')
if [ "$magic" = "7f454c46" ]; then
    ok "fixture begins with the ELF magic"
else
    bad "fixture begins with the ELF magic" "got $magic"
fi

# Writing an object where the directory does not exist is refused with the
# path and the reason, not a bare failure.
if "$tandem" objdump --write-fixture "$work/no/such/dir/x.o" >"$work/bad.out" 2>"$work/bad.err"; then
    bad "write-fixture refuses a missing directory" "exit was 0"
elif grep -q "cannot write" "$work/bad.err"; then
    ok "write-fixture refuses a missing directory"
else
    bad "write-fixture refuses a missing directory" "$(tr '\n' ' ' <"$work/bad.err")"
fi

# --- the reader's own report ----------------------------------------------

if "$tandem" objdump "$obj" >"$work/dump.txt" 2>"$work/dump.err"; then
    ok "objdump reads the fixture"
else
    bad "objdump reads the fixture" "$(tr '\n' ' ' <"$work/dump.err")"
fi

expect_dump() {
    label=$1
    pattern=$2
    if grep -qF -- "$pattern" "$work/dump.txt"; then
        ok "$label"
    else
        bad "$label" "no line matching '$pattern'"
    fi
}

expect_dump "header names the format" "format: ELF64"
expect_dump "header names the machine" "machine: x86-64"
expect_dump "header names the type" "type: REL"
expect_dump ".text is executable and allocated" ".text type=PROGBITS flags=AX size=0x27 align=16"
expect_dump ".rodata is allocated" ".rodata type=PROGBITS flags=A size=0xb align=8"
expect_dump ".data is writable and allocated" ".data type=PROGBITS flags=WA size=0x8 align=8"
expect_dump ".bss is NOBITS" ".bss type=NOBITS flags=WA size=0x10 align=8"
expect_dump ".rela.text targets .text" ".rela.text type=RELA flags=- size=0x30 align=8 offset=0x80 link=7 info=1 entsize=24"
expect_dump ".symtab links .strtab" ".symtab type=SYMTAB flags=- size=0x108 align=8"
expect_dump ".note.GNU-stack is present" ".note.GNU-stack type=PROGBITS flags=- size=0x0 align=1"
expect_dump "null symbol" "[0] (null) type=NOTYPE bind=LOCAL vis=DEFAULT UNDEF value=0x0 size=0x0"
expect_dump "section symbol" "[1] (section .text) type=SECTION bind=LOCAL vis=DEFAULT section=.text value=0x0 size=0x0"
expect_dump "local function" "fixture_helper type=FUNC bind=LOCAL vis=DEFAULT section=.text value=0xe size=0x19"
expect_dump "global function" "fixture_entry type=FUNC bind=GLOBAL vis=DEFAULT section=.text value=0x0 size=0xe"
expect_dump "local object" "msg type=OBJECT bind=LOCAL vis=DEFAULT section=.rodata value=0x0 size=0xb"
expect_dump "global data object" "fixture_pointer type=OBJECT bind=GLOBAL vis=DEFAULT section=.data value=0x0 size=0x8"
expect_dump "global bss object" "fixture_scratch type=OBJECT bind=GLOBAL vis=DEFAULT section=.bss value=0x0 size=0x10"
expect_dump "undefined symbol" "fixture_external type=FUNC bind=GLOBAL vis=DEFAULT UNDEF value=0x0 size=0x0"
expect_dump "PLT32 relocation" "offset=0x1 type=R_X86_64_PLT32 symbol=fixture_helper addend=-4"
expect_dump "PC32 relocation" "offset=0x1b type=R_X86_64_PC32 symbol=msg addend=-4"
expect_dump "R_X86_64_64 relocation" "offset=0x0 type=R_X86_64_64 symbol=msg addend=0"

# --- readelf, independently of our reader ---------------------------------

if command -v readelf >/dev/null 2>&1; then
    if readelf -h -S -s -r "$obj" >"$work/readelf.txt" 2>"$work/readelf.err"; then
        if [ -s "$work/readelf.err" ]; then
            bad "readelf accepts the fixture without warnings" \
                "$(tr '\n' ' ' <"$work/readelf.err")"
        else
            ok "readelf accepts the fixture without warnings"
        fi
    else
        bad "readelf accepts the fixture" "$(tr '\n' ' ' <"$work/readelf.err")"
    fi
    for pat in "REL (Relocatable file)" "Advanced Micro Devices X86-64" \
        ".text             PROGBITS" ".rodata           PROGBITS" \
        ".bss              NOBITS" ".rela.text        RELA" ".rela.data        RELA" \
        ".symtab           SYMTAB" ".strtab           STRTAB" \
        ".shstrtab         STRTAB" ".note.GNU-stack   PROGBITS" \
        "00000000001b  000600000002 R_X86_64_PC32     0000000000000000 msg - 4" \
        "000000000001  000500000004 R_X86_64_PLT32    000000000000000e fixture_helper - 4" \
        "000000000000  000600000001 R_X86_64_64       0000000000000000 msg + 0" \
        "000000000000000e    25 FUNC    LOCAL  DEFAULT    1 fixture_helper" \
        "0000000000000000    14 FUNC    GLOBAL DEFAULT    1 fixture_entry" \
        "0000000000000000    11 OBJECT  LOCAL  DEFAULT    2 msg" \
        "0000000000000000     0 FUNC    GLOBAL DEFAULT  UND fixture_external"; do
        if grep -qF -- "$pat" "$work/readelf.txt"; then
            ok "readelf: $pat"
        else
            bad "readelf: $pat" "not found in readelf output"
        fi
    done
else
    skip "readelf cross-check" "readelf is not on PATH"
fi

# --- ld.lld links it, and the binary runs ---------------------------------

lld=""
for cand in ld.lld ld.lld-23 ld.lld-22 ld.lld-21 ld.lld-20 ld.lld-19 ld.lld-18; do
    if command -v "$cand" >/dev/null 2>&1; then
        lld=$cand
        break
    fi
done

if [ -n "$lld" ]; then
    if "$lld" -o "$work/prog" "$obj" -e fixture_entry >"$work/link.out" 2>"$work/link.err"; then
        ok "ld.lld links the object without a C driver"
        if "$work/prog" >"$work/run.out" 2>"$work/run.err"; then
            got=$(od -An -c "$work/run.out" | tr -d ' \n')
            if [ "$got" = "$(printf 'ownobject\n' | od -An -c | tr -d ' \n')" ]; then
                ok "the linked binary prints \"own object\""
            else
                bad "the linked binary prints \"own object\"" "got $(cat "$work/run.out")"
            fi
        else
            bad "the linked binary runs" "$(tr '\n' ' ' <"$work/run.err")"
        fi
    else
        bad "ld.lld links the object without a C driver" "$(tr '\n' ' ' <"$work/link.err")"
    fi
else
    bad "ld.lld links the object without a C driver" "no ld.lld on PATH"
fi

# --- refusals: what is not an object we wrote -----------------------------

if "$tandem" objdump "$work/not-there.o" >"$work/no.out" 2>"$work/no.err"; then
    bad "objdump refuses a missing file" "exit was 0"
else
    ok "objdump refuses a missing file"
fi

printf 'not an object at all\n' >"$work/plain.txt"
if "$tandem" objdump "$work/plain.txt" >"$work/p.out" 2>"$work/p.err"; then
    bad "objdump refuses a non-ELF file" "exit was 0"
elif grep -q "not an ELF file" "$work/p.err"; then
    ok "objdump refuses a non-ELF file"
else
    bad "objdump refuses a non-ELF file" "$(tr '\n' ' ' <"$work/p.err")"
fi

# A file cut short in the middle of a section: the reader must say the header
# table or a section is truncated, not read past the end.
head -c 80 "$obj" >"$work/truncated.o"
if "$tandem" objdump "$work/truncated.o" >"$work/t.out" 2>"$work/t.err"; then
    bad "objdump refuses a truncated object" "exit was 0"
elif grep -qi "truncated\|no section header table" "$work/t.err"; then
    ok "objdump refuses a truncated object"
else
    bad "objdump refuses a truncated object" "$(tr '\n' ' ' <"$work/t.err")"
fi

if "$tandem" objdump --help >"$work/help.out" 2>&1 &&
   grep -q "tandem objdump" "$work/help.out"; then
    ok "objdump --help"
else
    bad "objdump --help" "usage missing"
fi

printf '%s passed, %s failed\n' "$pass" "$fail"
[ "$fail" = 0 ]
