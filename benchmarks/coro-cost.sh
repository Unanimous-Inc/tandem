#!/usr/bin/env bash
# Coroutine, await and timer costs: one shape per process, three runs each.
#
#   ./benchmarks/coro-cost.sh                every shape
#   ./benchmarks/coro-cost.sh timer fanout   selected shapes
#
# One shape per process is the point, not a detail: a row measured after a 10k
# coroutine burst inherits ten thousand pooled stacks and reports a cost 40x its
# own. The runner is therefore also the isolation -- there is no way to add a row
# here that becomes fast or slow because of the row before it.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "coro-cost: build the compiler first (make)" >&2
    exit 2
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

if ! "$tandem" build "$here/coro.tdm" -o "$tmp/coro" >"$tmp/build.log" 2>&1; then
    echo "coro-cost: build failed" >&2
    sed 's/^/  /' "$tmp/build.log" >&2
    exit 1
fi

if [ $# -gt 0 ]; then
    shapes=$*
else
    shapes="call yield spawn suspend fanout shadow timer timeout interval burst-effect"
fi

runs=3
load=$(cut -d' ' -f1 /proc/loadavg)
printf 'coro-cost: %s, load average %s, %s runs each\n\n' "$(uname -n)" "$load" "$runs"
printf '%-36s %11s %11s %11s\n' "shape" "min us/op" "median" "max"
printf '%s\n' "--------------------------------------------------------------------------"

# The baseline, measured in its own process like everything else.
base=""
for i in $(seq "$runs"); do
    us=$("$tmp/coro" call | awk -F'\t' '$1 == "plain call" { print $4 }')
    base="$base $us"
done
base=$(printf '%s\n' $base | sort -n | awk '{ v[NR] = $1 } END { print v[int((NR + 1) / 2)] }')
printf '%-36s %11s %11s %11s\n' "plain function call (baseline)" "$base" "$base" "$base"
printf '%s\n' "--------------------------------------------------------------------------"

for shape in $shapes; do
    [ "$shape" = "call" ] && continue
    values=""
    for i in $(seq "$runs"); do
        out=$("$tmp/coro" "$shape")
        # burst-effect prints two rows; both are kept, prefix and all.
        rows=$(printf '%s\n' "$out" | awk -F'\t' '$1 != "check" && $1 != "plain call" { print $1 "|" $4 }')
        while IFS='|' read -r name us; do
            [ -n "$name" ] || continue
            values="$values
$name|$us"
        done <<<"$rows"
    done
    names=$(printf '%s\n' "$values" | cut -d'|' -f1 | sed '/^$/d' | sort -u)
    while IFS= read -r name; do
        [ -n "$name" ] || continue
        stats=$(printf '%s\n' "$values" | awk -F'|' -v n="$name" '$1 == n { print $2 }' | sort -n |
            awk '{ v[NR] = $1 } END { printf "%.3f %.3f %.3f %.1f", v[1], v[int((NR + 1) / 2)], v[NR], v[int((NR + 1) / 2)] / '"$base"' }')
        printf '%-36s %11s %11s %11s %6sx\n' "$name" $stats
    done <<<"$names"
done

exit 0
