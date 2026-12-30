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
    bad "objdump refuses a non-object file" "exit was 0"
elif grep -q "not an ELF or Mach-O file" "$work/p.err"; then
    ok "objdump refuses a non-object file"
else
    bad "objdump refuses a non-object file" "$(tr '\n' ' ' <"$work/p.err")"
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


# --- the reader on a foreign toolchain's object ---------------------------
#
# The fallback path reads objects the host C compiler wrote, not only the ones
# our writer emits: a different section layout (.data.rel.local, .eh_frame, a
# note section), a FILE symbol, a weak symbol, and relocations against section
# symbols. readelf is the independent parser the rows are compared against.

if ! command -v cc >/dev/null 2>&1; then
    skip "foreign object" "cc is not on PATH"
else
    cat >"$work/foreign.c" <<'SRC'
static int helper(int x) { return x * 3 + 1; }
int add(int a, int b) { return helper(a) + b; }
extern int ext_fn(int);
__attribute__((weak)) int weak_hook(int x) { return x; }
int call_ext(int x) { return ext_fn(x) + weak_hook(x); }
const char greeting[] = "hello";
int counter = 7;
int zeroed[4];
int (*fp)(int, int) = add;
int use(void) { return counter + zeroed[1] + greeting[0] + fp(1, 2); }
SRC
    foreign=$work/foreign.o
    if ! cc -c -O0 -g -o "$foreign" "$work/foreign.c" 2>"$work/foreign-cc.err"; then
        skip "foreign object" "cc could not build the fixture object"
    else
        ok "cc built the foreign fixture object"

        if "$tandem" objdump "$foreign" >"$work/foreign.dump" 2>"$work/foreign.err"; then
            ok "objdump reads the foreign object"
        else
            bad "objdump reads the foreign object" "$(tr '\n' ' ' <"$work/foreign.err")"
        fi

        expect_foreign() {
            label=$1
            pattern=$2
            if grep -qE -- "$pattern" "$work/foreign.dump"; then
                ok "$label"
            else
                bad "$label" "no line matching /$pattern/"
            fi
        }
        expect_foreign "foreign header" '^format: ELF64$'
        expect_foreign "foreign .text" '^  \[[0-9]+\] \.text type=PROGBITS flags=[A-Z]*X'
        expect_foreign "foreign .data.rel.local" '^  \[[0-9]+\] \.data\.rel\.local type=PROGBITS flags=WA'
        expect_foreign "foreign .bss" '^  \[[0-9]+\] \.bss type=NOBITS'
        expect_foreign "foreign .eh_frame" '^  \[[0-9]+\] \.eh_frame type=PROGBITS'
        expect_foreign "foreign weak symbol" '\] weak_hook type=FUNC bind=WEAK vis=DEFAULT section=\.text'
        expect_foreign "foreign file symbol" '\] foreign\.c type=FILE bind=LOCAL vis=DEFAULT ABS'
        expect_foreign "foreign extern symbol" '\] ext_fn type=NOTYPE bind=GLOBAL vis=DEFAULT UNDEF'
        expect_foreign "foreign rodata object" '\] greeting type=OBJECT bind=GLOBAL vis=DEFAULT section=\.rodata .*size=0x6$'
        expect_foreign "foreign PLT32 relocation" 'type=R_X86_64_PLT32 symbol=ext_fn addend=-4$'
        expect_foreign "foreign pointer relocation" 'type=R_X86_64_64 symbol=add addend=0$'

        if command -v readelf >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1; then
            if python3 "$here/elf-foreign-check.py" "$tandem" "$foreign" \
                    >"$work/foreign-xcheck.out" 2>&1; then
                ok "readelf agrees with the foreign object's dump"
            else
                bad "readelf agrees with the foreign object's dump" \
                    "$(tr '\n' ' ' <"$work/foreign-xcheck.out" | cut -c1-400)"
            fi
        else
            skip "readelf agrees with the foreign object's dump" "needs readelf and python3"
        fi

        # Neither ELF64 little-endian nor a Mach-O object: named refusals, not
        # zeroes.
        printf 'hello\n' >"$work/foreign-text.o"
        { printf '\177ELF\001\001\001'; dd if=/dev/zero bs=1 count=57 2>/dev/null; } >"$work/foreign-elf32.o"
        { printf '\177ELF\002\002\001'; dd if=/dev/zero bs=1 count=57 2>/dev/null; } >"$work/foreign-be.o"
        for pair in "text:not an ELF or Mach-O file" "elf32:64-bit ELF" "be:little-endian ELF"; do
            kind=${pair%%:*}
            want=${pair#*:}
            if out=$("$tandem" objdump "$work/foreign-$kind.o" 2>&1); then
                bad "objdump refuses foreign-$kind" "exit was 0"
            elif printf '%s' "$out" | grep -qF -- "$want"; then
                ok "objdump refuses foreign-$kind"
            else
                bad "objdump refuses foreign-$kind" "refusal did not name '$want': $out"
            fi
        done

        # A Mach-O 64 object is part of the reader now: the fixture the writer
        # makes dumps, and a Mach-O magic cut short in the header is refused.
        if "$tandem" objdump --write-macho-fixture "$work/foreign-macho.o" \
                >"$work/macho-write.out" 2>"$work/macho-write.err" &&
           "$tandem" objdump "$work/foreign-macho.o" >"$work/foreign-macho.dump" \
                2>"$work/foreign-macho.err"; then
            if grep -q '^format: Mach-O 64$' "$work/foreign-macho.dump" &&
               grep -q '^machine: arm64$' "$work/foreign-macho.dump" &&
               grep -q '^symbols: 6$' "$work/foreign-macho.dump"; then
                ok "objdump reads a Mach-O 64 object"
            else
                bad "objdump reads a Mach-O 64 object" \
                    "the dump lacks the Mach-O format, machine or symbols line"
            fi
        else
            bad "objdump reads a Mach-O 64 object" \
                "$(tr '\n' ' ' <"$work/macho-write.err" 2>/dev/null; tr '\n' ' ' <"$work/foreign-macho.err" 2>/dev/null)"
        fi
        { printf '\317\372\355\376'; dd if=/dev/zero bs=1 count=20 2>/dev/null; } >"$work/foreign-macho-short.o"
        if out=$("$tandem" objdump "$work/foreign-macho-short.o" 2>&1); then
            bad "objdump refuses a truncated Mach-O header" "exit was 0"
        elif printf '%s' "$out" | grep -qF -- "truncated Mach-O header"; then
            ok "objdump refuses a truncated Mach-O header"
        else
            bad "objdump refuses a truncated Mach-O header" \
                "refusal did not name 'truncated Mach-O header': $out"
        fi
    fi
fi

printf '%s passed, %s failed\n' "$pass" "$fail"
[ "$fail" = 0 ]
