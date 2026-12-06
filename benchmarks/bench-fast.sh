#!/usr/bin/env bash
# Repeat each benchmark and report the fastest run, so a single scheduling
# hiccup does not move the numbers. Prints a table plus a geomean ratio.
#
#   ./benchmarks/bench-fast.sh [runs] [name-filter...]
#
# Set TANDEM_BENCH_C=0 to skip the C reference builds (much faster).

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem
cc=${TANDEM_CC:-clang}
runs=${1:-7}
shift || true

if [ ! -x "$tandem" ]; then
    echo "bench: build the compiler first (make)" >&2
    exit 2
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
status=0

elapsed() { sed -n 's/^elapsed: \([0-9][0-9.]*\) ms$/\1/p' | tail -n 1; }

best() { # best <binary> <runs>
    local bin=$1 n=$2 best="" v
    for _ in $(seq "$n"); do
        v=$("$bin" | elapsed)
        if [ -z "$best" ] || awk -v a="$v" -v b="$best" 'BEGIN { exit !(a < b) }'; then
            best=$v
        fi
    done
    printf '%s' "$best"
}

printf '%-20s %12s %12s %10s\n' "benchmark" "tandem" "c (-O3)" "tandem/c"
printf '%s\n' "------------------------------------------------------"

logsum=0
count=0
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

    tms=$(best "$tmp/$name-tandem" "$runs")
    cms=""
    ratio="-"
    if [ "${TANDEM_BENCH_C:-1}" != 0 ] && [ -f "$here/$name.c" ]; then
        if "$cc" -O3 "$here/$name.c" -o "$tmp/$name-c" -lm 2>"$tmp/err"; then
            cms=$(best "$tmp/$name-c" "$runs")
            ratio=$(awk -v t="$tms" -v c="$cms" \
                'BEGIN { if (t == "" || c == "" || c + 0 == 0) print "-"; else printf "%.1fx", t / c }')
            if [ "$ratio" != "-" ]; then
                logsum=$(awk -v s="$logsum" -v r="$ratio" \
                    'BEGIN { printf "%.6f", s + log(r) }')
                count=$((count + 1))
            fi
        fi
    fi
    printf '%-20s %12s %12s %10s\n' "$name" \
        "$(printf '%.3f' "$tms" 2>/dev/null || echo "$tms") ms" \
        "${cms:+$(printf '%.3f' "$cms" 2>/dev/null || echo "$cms") ms}" "$ratio"
done

if [ "$count" -gt 0 ]; then
    geomean=$(awk -v s="$logsum" -v n="$count" 'BEGIN { printf "%.2fx", exp(s / n) }')
    printf '%s\n' "------------------------------------------------------"
    printf 'geomean tandem/c: %s\n' "$geomean"
fi
exit $status
