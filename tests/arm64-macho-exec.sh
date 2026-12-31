#!/usr/bin/env bash
# The arm64 Mach-O executable writer:
#
#   - a canonical IR hello module becomes an MH_EXECUTE with __PAGEZERO,
#     __TEXT/__text, __DATA/__const and __data, __LINKEDIT, LC_MAIN and an
#     ad-hoc LC_CODE_SIGNATURE;
#   - internal branches and page references are resolved and the symbol table
#     stores virtual addresses;
#   - `tandem build --target arm64-darwin` writes the same executable from an
#     IR file;
#   - `tandem objdump` reads the result back and reports every load command,
#     section and symbol.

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
    -o "$work/arm64_macho_exec_test" "$here/arm64_macho_exec_test.c" \
    "$root/compiler/macho_exec.c" "$root/compiler/arm64_macho.c" \
    "$root/compiler/arm64_gen.c" "$root/compiler/arm64_abi.c" \
    "$root/compiler/arm64_rt.c" "$root/compiler/arm64.c" \
    "$root/compiler/macho.c" "$root/compiler/ir.c" \
    "$root/compiler/util.c"; then
    bad "compile arm64_macho_exec_test"
    exit 1
fi

if ! "$work/arm64_macho_exec_test" "$work/hello"; then
    bad "byte-level arm64 Mach-O executable fixture"
    exit 1
fi
[ -s "$work/hello" ] || bad "hello executable was not written"

if [ -x "$tandem" ]; then
    if ! "$tandem" build --target arm64-darwin "$here/arm64_hello.ir" -o "$work/hello_cli"; then
        bad "tandem build --target arm64-darwin"
    elif ! cmp -s "$work/hello" "$work/hello_cli"; then
        bad "driver executable differs from the byte fixture"
    fi
    if ! "$tandem" objdump "$work/hello_cli" >"$work/dump.txt" 2>"$work/dump.err"; then
        bad "tandem objdump on the arm64 executable: $(cat "$work/dump.err")"
    else
        for want in \
            "format: Mach-O 64" \
            "machine: arm64" \
            "type: EXECUTE" \
            "commands: 10 sizeofcmds=728" \
            "LC_SEGMENT_64 segname=__PAGEZERO vmaddr=0x0 vmsize=0x100000000 fileoff=0x0 filesize=0x0 maxprot=0 initprot=0 nsects=0" \
            "LC_SEGMENT_64 segname=__TEXT vmaddr=0x100000000 vmsize=0x4000 fileoff=0x0 filesize=0x4000 maxprot=7 initprot=5 nsects=1" \
            "section=__TEXT,__text addr=0x100000300 size=0x120 offset=0x300 align=4 flags=0x80000400" \
            "LC_SEGMENT_64 segname=__DATA vmaddr=0x100004000 vmsize=0x4000 fileoff=0x4000 filesize=0x18 maxprot=7 initprot=3 nsects=2" \
            "section=__DATA,__const addr=0x100004000 size=0x10 offset=0x4000 align=3 flags=0x0" \
            "section=__DATA,__data addr=0x100004010 size=0x8 offset=0x4010 align=3 flags=0x0" \
            "LC_SEGMENT_64 segname=__LINKEDIT vmaddr=0x100008000 vmsize=0x4000 fileoff=0x8000 filesize=0xe0 maxprot=1 initprot=1 nsects=0" \
            "LC_SYMTAB symoff=0x8000 nsyms=5 stroff=0x8050 strsize=57" \
            "LC_DYSYMTAB ilocalsym=0 nlocalsym=3 iextdefsym=3 nextdefsym=2 iundefsym=5 nundefsym=0" \
            "LC_LOAD_DYLINKER name=/usr/lib/dyld" \
            "LC_MAIN entryoff=0x388 stacksize=0x0" \
            "LC_BUILD_VERSION platform=macOS minos=14.0 sdk=14.0 ntools=0" \
            "LC_CODE_SIGNATURE dataoff=0x8090 datasize=80" \
            "sections: 3" \
            "symbols: 5" \
            "_hello_msg type=SECT bind=LOCAL sect=2 desc=0x0 value=0x100004000" \
            "_hello_descriptor type=SECT bind=LOCAL sect=2 desc=0x0 value=0x100004008" \
            "_hello_count type=SECT bind=LOCAL sect=3 desc=0x0 value=0x100004010" \
            "_helper type=SECT bind=GLOBAL sect=1 desc=0x0 value=0x100000300" \
            "_main type=SECT bind=GLOBAL sect=1 desc=0x0 value=0x100000388" \
            "relocations: 0"; do
            if ! grep -qF -- "$want" "$work/dump.txt"; then
                bad "objdump dump lacks \"$want\""
            fi
        done
    fi
else
    echo "skip  tandem objdump (build bin/tandem first)"
fi

if [ "$fail" = 0 ]; then
    printf 'ok    arm64 Mach-O executable: PAGEZERO, TEXT, DATA, LINKEDIT, LC_MAIN and LC_CODE_SIGNATURE\n'
fi
exit "$fail"
