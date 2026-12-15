#!/usr/bin/env bash
# Test suite for the native compiler. **This file is the one implementation of
# the case contract:** what a directive means, and how a result is decided, lives
# here because this is what CI runs. `tandem test` is a caller of it (see
# compiler/testrun.c), so the two entry points cannot answer differently; when
# it had a second implementation of its own they disagreed about anchoring and
# line matching, and 56 cases failed locally that CI called green.
#
#   ./tests/run.sh              every case
#   ./tests/run.sh FILE...      selected cases
#
# Each case in tests/cases is compiled to a binary and run. A case passes when
# the program succeeds, or fails with the expected message, whether the
# compiler or the runtime reports it. Directives are comment lines at the top
# of a case:
#
#   //! expect: <regex>    the program must fail and stderr must match
#   //! stdout: <regex>    stdout must match
#   //! env: NAME=value    extra environment for the program; $ROOT expands
#                         to the repository root
#
# With no directive the program must compile and exit with status 0.

# Runs a case's binary from the repository root (so relative paths in a case
# resolve) with the environment its directive asks for.
run_prog() {
    local prog=$1 out=$2 err=$3
    if [ -n "${PROG_ENVS:-}" ]; then
        ( cd "$root" && env $PROG_ENVS "$prog" >"$out" 2>"$err" )
    else
        ( cd "$root" && "$prog" >"$out" 2>"$err" )
    fi
}

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "tests: build the compiler first (make)" >&2
    exit 2
fi

run_case() {
    local file=$1 name work expect want_stdout status detail built rc
    name=$(basename "$file" .tdm)
    work=$(mktemp -d)
    expect=$(sed -n 's|^//! expect: ||p' "$file" | head -n 1)
    want_stdout=$(sed -n 's|^//! stdout: ||p' "$file" | head -n 1)
    PROG_ENVS=$(sed -n 's|^//! env: ||p' "$file" | head -n 1)
    PROG_ENVS=${PROG_ENVS//\$ROOT/$root}
    status=ok
    detail=""
    if "$tandem" build "$file" -o "$work/prog" -O1 >"$work/build.out" 2>"$work/build.err"; then
        built=1
    else
        built=0
    fi

    if [ -n "$expect" ]; then
        if [ "$built" = 1 ]; then
            if run_prog "$work/prog" "$work/out" "$work/err"; then
                status=fail
                detail="expected an error, but the program ran"
            elif grep -Eq -- "$expect" "$work/err"; then
                :
            else
                status=fail
                detail="unexpected message: $(tr '\n' ' ' <"$work/err")"
            fi
        elif grep -Eq -- "$expect" "$work/build.err"; then
            :
        else
            status=fail
            detail="unexpected message: $(tr '\n' ' ' <"$work/build.err")"
        fi
    elif [ "$built" = 0 ]; then
        status=fail
        detail="compile error: $(tr '\n' ' ' <"$work/build.err")"
    else
        if run_prog "$work/prog" "$work/out" "$work/err"; then
            rc=0
        else
            rc=$?
        fi
        if [ "$rc" != 0 ]; then
            status=fail
            detail="exit status $rc: $(tr '\n' ' ' <"$work/err")"
        elif [ -n "$want_stdout" ] && ! grep -Eq -- "$want_stdout" "$work/out"; then
            status=fail
            detail="stdout did not match /$want_stdout/: $(tr '\n' ' ' <"$work/out")"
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
    files=("$here"/cases/*.tdm)
fi

printf '%s\n' "${files[@]}" |
    xargs -P "${TANDEM_TEST_JOBS:-8}" -I{} "$0" --one {}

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
