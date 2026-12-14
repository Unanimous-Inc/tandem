#!/usr/bin/env bash
# Tooling tests: the commands that are not "compile a program".
#
#   ./tests/tooling.sh            every check
#   ./tests/tooling.sh fmt        only the groups whose name contains "fmt"
#
# Unlike tests/cases, these are shell-driven assertions on the tool commands
# themselves: `tandem fmt`, `tandem lint`, `tandem check`, `tandem repl` and
# `tandem pkg`. A group is skipped when its command does not exist yet, so the
# file grows one group per feature.
#
# Set TOOLING_FULL=1 to add the slow corpus checks (they compile the whole
# test suite twice); CI leaves those out.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "tests: build the compiler first (make)" >&2
    exit 2
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

pass=0
fail=0
skip=0
filter=${1:-}

ok() {
    pass=$((pass + 1))
    printf 'ok    %s\n' "$1"
}

bad() {
    fail=$((fail + 1))
    printf 'FAIL  %s\n        %s\n' "$1" "$2"
}

skip_group() {
    skip=$((skip + 1))
    printf 'skip  %s (%s)\n' "$1" "$2"
}

wanted() {
    case "$1" in
        *"$filter"*) return 0 ;;
        *) return 1 ;;
    esac
}

# has_command NAME: does this build have the subcommand?
has_command() {
    "$tandem" "$1" --help >/dev/null 2>&1
}

# ---------------------------------------------------------------- formatter

if wanted fmt; then
    if ! has_command fmt; then
        skip_group fmt "no fmt command"
    else
        # A file already in canonical form is left alone and check is quiet.
        mkdir -p "$work/clean"
        cat >"$work/clean/a.tdm" <<'TDM'
// Adds two numbers.
fn add(a: number, b: number): number {
  return a + b;
}

const x = add(1, 2);
println(x);
TDM
        if "$tandem" fmt --check "$work/clean/a.tdm" 2>"$work/clean.err"; then
            if [ -s "$work/clean.err" ]; then
                bad fmt-clean "check wrote to stderr on a clean file"
            else
                ok fmt-clean
            fi
        else
            bad fmt-clean "check failed on a canonical file: $(tr '\n' ' ' <"$work/clean.err")"
        fi

        # A misformatted file is reported, not rewritten, and the exit status
        # is non-zero.
        mkdir -p "$work/dirty"
        printf 'fn f( a:number,b:number ):number{return a+b;}\n' >"$work/dirty/a.tdm"
        cp "$work/dirty/a.tdm" "$work/dirty/before.tdm"
        if "$tandem" fmt --check "$work/dirty" >"$work/dirty.out" 2>"$work/dirty.err"; then
            bad fmt-check-exit "check exited 0 on a misformatted file"
        elif ! cmp -s "$work/dirty/a.tdm" "$work/dirty/before.tdm"; then
            bad fmt-check-writes "check rewrote the file"
        elif ! grep -q "not formatted" "$work/dirty.err"; then
            bad fmt-check-message "no 'not formatted' message: $(tr '\n' ' ' <"$work/dirty.err")"
        else
            ok fmt-check
        fi

        # The same file, formatted for real, comes out canonically.
        "$tandem" fmt "$work/dirty/a.tdm" 2>"$work/fmt.err"
        cat >"$work/dirty/want.tdm" <<'TDM'
fn f(a: number, b: number): number {
  return a + b;
}
TDM
        if cmp -s "$work/dirty/a.tdm" "$work/dirty/want.tdm"; then
            ok fmt-writes
        else
            bad fmt-writes "got: $(tr '\n' '|' <"$work/dirty/a.tdm")"
        fi
        if "$tandem" fmt --check "$work/dirty/a.tdm" 2>/dev/null; then
            ok fmt-fixed-point
        else
            bad fmt-fixed-point "the formatted file is not canonical"
        fi

        # Comments of both kinds survive, where they were, and a trailing
        # comment stays on its line.
        cat >"$work/c.tdm" <<'TDM'
// leading
const a = 1; // trailing
/* block */
const b = 2;
fn g(): number {
  // inner
  return a + b;
}
TDM
        cp "$work/c.tdm" "$work/c.orig.tdm"
        "$tandem" fmt "$work/c.tdm" 2>/dev/null
        if cmp -s "$work/c.tdm" "$work/c.orig.tdm"; then
            ok fmt-comments
        else
            bad fmt-comments "changed: $(diff -u "$work/c.orig.tdm" "$work/c.tdm" | head -n 20 | tr '\n' '|')"
        fi

        # Literals are copied from the source: escapes keep their spelling,
        # and a regular expression or template is untouched.
        cat >"$work/lit.tdm" <<'TDM'
const s = "\x41\t\u00e9";
const r = /a\/b[0-9]+/gi;
const t = `x ${1 + 1} y`;
const n = 0xFF;
println(s);
println(r.source);
println(t);
TDM
        cp "$work/lit.tdm" "$work/lit.orig.tdm"
        "$tandem" fmt "$work/lit.tdm" 2>/dev/null
        if cmp -s "$work/lit.tdm" "$work/lit.orig.tdm"; then
            ok fmt-literals
        else
            bad fmt-literals "changed: $(diff -u "$work/lit.orig.tdm" "$work/lit.tdm" | head -n 20 | tr '\n' '|')"
        fi

        # A file that does not tokenise is refused rather than mangled.
        printf 'const s = "unterminated;\n' >"$work/broken.tdm"
        cp "$work/broken.tdm" "$work/broken.orig.tdm"
        if "$tandem" fmt "$work/broken.tdm" 2>/dev/null; then
            bad fmt-refuses "exited 0 on a file that does not lex"
        elif cmp -s "$work/broken.tdm" "$work/broken.orig.tdm"; then
            ok fmt-refuses
        else
            bad fmt-refuses "wrote to a file that does not lex"
        fi

        # Formatting is a fixed point over the whole corpus. The three cases
        # that are deliberately unlexable are expected to fail and skipped.
        if [ -d "$root/tests/cases" ]; then
            mkdir -p "$work/corpus1"
            for f in "$root"/tests/cases/*.tdm; do
                cp "$f" "$work/corpus1/"
            done
            cp -r "$root/tests/cases/lib" "$work/corpus1/lib"
            "$tandem" fmt "$work/corpus1" >/dev/null 2>"$work/corpus.err"
            cp -r "$work/corpus1" "$work/corpus2"
            "$tandem" fmt "$work/corpus2" >/dev/null 2>&1
            if diff -r "$work/corpus1" "$work/corpus2" >"$work/corpus.diff" 2>&1; then
                ok fmt-corpus-fixed-point
            else
                bad fmt-corpus-fixed-point "$(head -n 5 "$work/corpus.diff" | tr '\n' '|')"
            fi
            # A sample of formatted cases still compiles and prints what the
            # original printed.
            sample="001-arithmetic-and-precedence 058-classes 225-for-in-keys 221-circular-format"
            for name in $sample; do
                if [ ! -f "$work/corpus1/$name.tdm" ]; then continue; fi
                "$tandem" build "$work/corpus1/$name.tdm" -o "$work/new.bin" -O1 \
                    >/dev/null 2>&1 || {
                    bad "fmt-runs-$name" "the formatted case no longer compiles"
                    continue
                }
                "$tandem" build "$root/tests/cases/$name.tdm" -o "$work/old.bin" -O1 \
                    >/dev/null 2>&1 || {
                    bad "fmt-runs-$name" "the original case no longer compiles"
                    continue
                }
                ( cd "$root" && "$work/old.bin" >"$work/old.out" 2>&1 )
                ( cd "$root" && "$work/new.bin" >"$work/new.out" 2>&1 )
                if cmp -s "$work/old.out" "$work/new.out"; then
                    ok "fmt-runs-$name"
                else
                    bad "fmt-runs-$name" "output changed: $(diff "$work/old.out" "$work/new.out" | head -n 4 | tr '\n' '|')"
                fi
            done
        fi
    fi
fi

printf '\n%d/%d passed' "$pass" "$((pass + fail))"
if [ "$skip" -gt 0 ]; then printf ' (%d groups skipped)' "$skip"; fi
printf '\n'
[ "$fail" = 0 ]
