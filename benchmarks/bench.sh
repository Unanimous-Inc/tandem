#!/usr/bin/env bash
# Benchmarks: the same programs in Tandem (native) and in hand-written C.
#
#   ./benchmarks/bench.sh              all benchmarks
#   ./benchmarks/bench.sh fib objects  selected ones
#
# Every program prints its own elapsed time, so process start-up is excluded.
#
# The programs run with no arguments by default, so each measures the size it
# was written with -- a few milliseconds for most of them, which is the right
# default for a suite that has to finish. TANDEM_BENCH_ARGS puts a bigger input
# on the command line when a row needs to resolve a change smaller than the
# millisecond it is printed in: a workload's size is its own argv, so the words
# are handed to both binaries and the row still compares one workload. Unset,
# nothing is passed and the run is exactly what it was before this variable
# existed.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem
cc=${TANDEM_CC:-clang}
args=${TANDEM_BENCH_ARGS:-}

if [ ! -x "$tandem" ]; then
    echo "bench: build the compiler first (make)" >&2
    exit 2
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
status=0

elapsed() { sed -n 's/^elapsed: \([0-9][0-9.]*\) ms$/\1/p' | tail -n 1; }

printf '%-20s %12s %12s %10s\n' "benchmark" "tandem" "c (-O3)" "tandem/c"
printf '%s\n' "------------------------------------------------------"

for tdm in "$here"/*.tdm; do
    name=$(basename "$tdm" .tdm)
    [ -f "$here/$name.c" ] || continue
    if [ $# -gt 0 ]; then
        selected=0
        for want in "$@"; do
            case "$name" in *"$want"*) selected=1 ;; esac
        done
        [ "$selected" = 1 ] || continue
    fi

    if ! "$tandem" build "$tdm" -o "$tmp/$name-tandem" 2>"$tmp/err"; then
        echo "$name: tandem build failed"
        cat "$tmp/err"
        status=1
        continue
    fi
    if ! "$cc" -O3 "$here/$name.c" -o "$tmp/$name-c" -lm 2>"$tmp/err"; then
        echo "$name: c build failed"
        cat "$tmp/err"
        status=1
        continue
    fi

    # shellcheck disable=SC2086  # the arguments are words, split on purpose
    tms=$("$tmp/$name-tandem" $args | elapsed)
    # shellcheck disable=SC2086
    cms=$("$tmp/$name-c" $args | elapsed)
    ratio=$(awk -v t="$tms" -v c="$cms" 'BEGIN { if (t == "" || c == "" || c + 0 == 0) print "-"; else printf "%.1fx", t / c }')
    printf '%-20s %12s %12s %10s\n' "$name" "${tms:-?} ms" "${cms:-?} ms" "$ratio"
done
exit $status
