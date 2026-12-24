#!/usr/bin/env bash
# Negative type-checker suite.
#
#   ./tests/negative.sh              every case
#   ./tests/negative.sh FILE...      selected cases
#
# tests/cases proves that programs behave; this suite proves that the compiler
# *refuses* programs, and refuses them in the type-checker rather than at run
# time. The distinction matters: tests/run.sh accepts either a build failure or
# a runtime failure for a `//! expect:` case, so a check that quietly moves from
# the analyzer into the interpreter — or out of the compiler altogether, leaving
# a program that compiles and dies on its first line — stays green there. These
# cases fail unless the program is rejected before it is ever run.
#
# Directives are comment lines at the top of a case:
#
#   //! expect: <regex>   stderr must match this (extended regex, so \| works)
#   //! names: <text>     the line that matched must also contain this text,
#                         so a case cannot pass on a diagnostic that names
#                         something else
#   //! line: <n>         the diagnostic must be reported at line n of the case
#
# Every case needs a positive twin, `<case>.ok.tdm`: the same program written
# correctly, which must compile and exit 0. Without the twin a type-checker
# could pass this whole suite by rejecting everything; with it, over-rejection
# fails here. The twin may carry a `//! stdout: <regex>` directive.
#
# No case may be added for a message the compiler merely happens to print: run
# the case by hand first and read the diagnostic, then write the expectation to
# match what it says about the specific thing that is wrong.
#
# Numbering: cases are numbered from 900 up (see tests/README.md for the blocks
# each suite owns) because 001-899 belong to tests/cases.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "negative: build the compiler first (make)" >&2
    exit 2
fi

run_case() {
    local file=$1 name work expect names line status detail built twin rc want_stdout matched
    name=$(basename "$file" .tdm)
    work=$(mktemp -d)
    expect=$(sed -n 's|^//! expect: ||p' "$file" | head -n 1)
    names=$(sed -n 's|^//! names: ||p' "$file" | head -n 1)
    line=$(sed -n 's|^//! line: ||p' "$file" | head -n 1)
    # Extra environment for the compile, as tests/run.sh takes it: the module
    # loader reads LOKI_PREFIX while it compiles, not while the program runs.
    NEG_ENVS=$(sed -n 's|^//! env: ||p' "$file" | head -n 1)
    NEG_ENVS=${NEG_ENVS//\$ROOT/$root}
    status=ok
    detail=""

    if [ -z "$expect" ] || [ -z "$names" ] || [ -z "$line" ]; then
        printf '%s\t%s\t%s\n' fail "$name" \
            "the case is missing one of expect:/names:/line:" >"$RESULTS/$name"
        rm -rf "$work"
        return
    fi

    if env $NEG_ENVS "$tandem" build "$file" -o "$work/prog" -O1 >"$work/build.out" 2>"$work/build.err"; then
        built=1
    else
        built=0
    fi

    if [ "$built" = 1 ]; then
        status=fail
        detail="the compiler accepted this program"
    elif [ -e "$work/prog" ]; then
        status=fail
        detail="the build failed but still wrote an output binary"
    elif ! matched=$(grep -E -- "$expect" "$work/build.err" | head -n 1) || [ -z "$matched" ]; then
        status=fail
        detail="unexpected message: $(tr '\n' ' ' <"$work/build.err")"
    elif ! printf '%s' "$matched" | grep -qF -- "$names"; then
        status=fail
        detail="the diagnostic does not name '$names': $matched"
    elif ! grep -qE -- "^[^:]*${name}\.tdm:${line}:" <<<"$matched"; then
        status=fail
        detail="the diagnostic is not reported at line $line: $matched"
    else
        twin="$here/negative/$name.ok.tdm"
        if [ ! -f "$twin" ]; then
            status=fail
            detail="no positive twin at ${twin#"$root/"}"
        elif ! "$tandem" build "$twin" -o "$work/twin" -O1 >"$work/twin.out" 2>"$work/twin.err"; then
            status=fail
            detail="the positive twin does not compile: $(tr '\n' ' ' <"$work/twin.err")"
        else
            want_stdout=$(sed -n 's|^//! stdout: ||p' "$twin" | head -n 1)
            if ( cd "$root" && "$work/twin" >"$work/twin.run.out" 2>"$work/twin.run.err" ); then
                rc=0
            else
                rc=$?
            fi
            if [ "$rc" != 0 ]; then
                status=fail
                detail="the positive twin exited $rc: $(tr '\n' ' ' <"$work/twin.run.err")"
            elif [ -n "$want_stdout" ] && ! grep -Eq -- "$want_stdout" "$work/twin.run.out"; then
                status=fail
                detail="the positive twin's stdout did not match /$want_stdout/"
            fi
        fi
    fi

    rm -rf "$work"
    printf '%s\t%s\t%s\n' "$status" "$name" "$detail" >"$RESULTS/$name"
}

if [ "${1:-}" = "--one" ]; then
    run_case "$2"
    exit 0
fi

export RESULTS
RESULTS=$(mktemp -d)
trap 'rm -rf "$RESULTS"' EXIT

if [ $# -gt 0 ]; then
    files=("$@")
else
    files=("$here"/negative/*.tdm)
fi

printf '%s\n' "${files[@]}" | grep -v '\.ok\.tdm$' |
    xargs -P "${TANDEM_NEG_JOBS:-4}" -I{} "$0" --one {}

pass=0
fail=0
for result in "$RESULTS"/*; do
    [ -e "$result" ] || continue
    status=$(cut -f1 "$result")
    name=$(cut -f2 "$result")
    detail=$(cut -f3- "$result")
    if [ "$status" = ok ]; then
        pass=$((pass + 1))
        printf 'ok    %s\n' "$name"
    else
        fail=$((fail + 1))
        printf 'FAIL  %s\n        %s\n' "$name" "$detail"
    fi
done
printf '\n%d/%d passed\n' "$pass" "$((pass + fail))"
[ "$fail" = 0 ]
