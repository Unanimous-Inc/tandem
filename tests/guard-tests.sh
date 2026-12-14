#!/usr/bin/env bash
# Driver for tests/guard_test.c, one process per case: a reported stack
# overflow ends the process, and the guard's state is per process.
#
#   ./tests/guard-tests.sh

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# shellcheck disable=SC2086
$cc -O1 -g -std=c11 -Wall -Wextra -pthread -I "$root/runtime" \
    -o "$tmp/guard_test" "$here/guard_test.c" "$root/runtime/guard.c" \
    "$root/runtime/pool.c" || exit 1

fail=0

# check MODE WANT_STATUS [WANT_REGEX]
#
# With a regex the case must exit WANT_STATUS and match it on stderr. Without
# one it must die from the signal (139) and print nothing about an overflow.
check() {
    local mode=$1 want=$2 pattern=${3:-} rc
    local out="$tmp/$mode.err"
    # One case ends by the signal it asserts, and bash reports that on its own
    # stderr; keep that line out of the log.
    exec 3>&2 2>/dev/null
    "$tmp/guard_test" "$mode" >/dev/null 2>"$out"
    rc=$?
    exec 2>&3 3>&-
    if [ "$rc" != "$want" ]; then
        echo "FAIL  $mode: exit $rc, want $want: $(tr '\n' ' ' <"$out")" >&2
        fail=1
        return
    fi
    if [ -n "$pattern" ]; then
        if grep -Eq -- "$pattern" "$out"; then
            echo "ok    $mode"
        else
            echo "FAIL  $mode: stderr: $(tr '\n' ' ' <"$out")" >&2
            fail=1
        fi
    elif grep -Eq -- 'Stack overflow' "$out"; then
        echo "FAIL  $mode: unexpected message: $(tr '\n' ' ' <"$out")" >&2
        fail=1
    else
        echo "ok    $mode"
    fi
}

check chain-then-overflow 1 'Stack overflow'
check overflow 1 'Stack overflow'
check pool-overflow 1 'Stack overflow'
check pool-default 139

exit $fail
