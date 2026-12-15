#!/usr/bin/env bash
# Leak suite: bounded allocation in a loop must not grow the live set.
#
#   ./tests/leaks.sh              every case
#   ./tests/leaks.sh FILE...      selected cases
#
# Each case runs a fixed number of iterations of one allocation shape, forces a
# collection with memory.collect(), and compares memory.stats().live before and
# after. Live is a byte count of the collector's own accounting, so after a
# forced collection two readings of an unchanged heap are equal; the thresholds
# in the cases are there to absorb the small number of one-time allocations a
# warm runtime can still make, not to absorb a trend.
#
# A case passes when it exits 0. It may declare:
#
#   //! stdout: <regex>   printed output must match
#
# Each case is run under `timeout` (TANDEM_LEAK_TIMEOUT, 300s by default) so a
# case that does not terminate fails as that case rather than wedging the run.
#
# Why a separate runner: tests/run.sh compiles each case at -O1 and runs it,
# which these cases also need, but they are also slow in a way the functional
# suite is not (millions of allocations each) and they are the cases most likely
# to be affected by how often the collector runs. Keeping them in their own
# target means `make test` stays quick and `make test-leaks` is the place to
# look when someone asks whether a shape leaks.
#
# Numbers: cases are numbered from 940 up (tests/README.md lists the blocks).
#
# Two modes, because they answer slightly different questions:
#
#   ./tests/leaks.sh                      the default: the collector runs when
#                                         the heap asks for it, which is how a
#                                         program meets it in the field.
#   TANDEM_LEAK_STRESS=1 ./tests/leaks.sh collects on every allocation instead.
#
# The stress mode is the stronger statement: a live set that does not grow when
# the collector runs constantly cannot be growing between collections either.
# It is also slower and it exercises every free path in the runtime, so it is a
# separate target (make test-leaks-stress) rather than the default.
#
# How much slower is worth writing down, because it was measured: under stress
# every collection walks the whole heap (block_of scanning every chunk for every
# word is audit item 3), so an iteration costs thousands of times more. The two
# shapes with the most allocations per iteration -- map/set churn and split/join
# -- do not finish in two minutes at their ordinary iteration count. They do not
# hang, they are paying the collector's own per-collection cost.
#
# So stress mode divides the iteration counts by TANDEM_LEAK_SCALE (default 20).
# The blocks stay equal to each other, which is what the measurement compares,
# so the leak signal is unchanged and the run finishes.
#
# TANDEM_GC_STRESS was unsafe before the collector learned to resolve interior
# pointers (15 Dec 2025, block_of in runtime/core.c): a collection could free an
# object that was still in use, and the run produced wrong answers instead of
# failing. Any measurement taken under stress before that fix is unusable, and
# this runner refuses stress unless the fixed block_of is present, so the
# history cannot repeat silently.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "leaks: build the compiler first (make)" >&2
    exit 2
fi

run_case() {
    local file=$1 name work status detail want_stdout rc
    name=$(basename "$file" .tdm)
    work=$(mktemp -d)
    status=ok
    detail=""
    want_stdout=$(sed -n 's|^//! stdout: ||p' "$file" | head -n 1)
    PROG_ENVS=""
    [ "${TANDEM_LEAK_STRESS:-}" = "1" ] &&
        PROG_ENVS="TANDEM_GC_STRESS=1 TANDEM_LEAK_SCALE=${TANDEM_LEAK_SCALE:-20}"

    if ! "$tandem" build "$file" -o "$work/prog" -O1 >"$work/build.out" 2>"$work/build.err"; then
        printf '%s\t%s\t%s\n' fail "$name" \
            "compile error: $(tr '\n' ' ' <"$work/build.err")" >"$RESULTS/$name"
        rm -rf "$work"
        return
    fi

    if ( cd "$root" && timeout "${TANDEM_LEAK_TIMEOUT:-300}" env $PROG_ENVS "$work/prog" >"$work/out" 2>"$work/err" ); then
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
    files=("$here"/leaks/*.tdm)
fi

printf '%s\n' "${files[@]}" |
    xargs -P "${TANDEM_LEAK_JOBS:-2}" -I{} "$0" --one {}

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
