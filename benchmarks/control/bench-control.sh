#!/usr/bin/env bash
# The C-control harness: every row is the same workload written twice, once in
# Tandem and once in C, both built -O2, run interleaved five times, medians
# compared, and the ratio published.
#
#   ./benchmarks/control/bench-control.sh              the whole table
#   ./benchmarks/control/bench-control.sh sort hashmap only these rows
#   BENCH_REPS=7 ./benchmarks/control/bench-control.sh more rounds a row
#   BENCH_ARGV_SORT_1M=200000 ./benchmarks/control/bench-control.sh a smaller input
#   BENCH_LEVEL=-O3 ./benchmarks/control/bench-control.sh at a different level
#
# Both sides are built at -O2 by default. Tandem's own default is -O3, and the
# harness passes the level deliberately rather than inheriting it: a row where
# one side was optimised harder than the other is not a comparison. A level is
# part of the measurement, so it is printed with the table and kept in the CSV.
#
# What makes the numbers mean something on a shared box:
#
#   - the two sides are INTERLEAVED, round by round, not blocked: tandem, C,
#     tandem, C ... so both see the same contention;
#   - the headline is the MEDIAN of the rounds, printed beside the minimum and
#     the CPU share of the round that produced the minimum, so a row measured on
#     a busy machine can be told from a row measured on an idle one;
#   - the result line of both sides must agree, and must agree from round to
#     round: a fast wrong answer is not a result. A mismatch fails the run.
#
# Sizes are each row's own `argv`, printed with the table. Override one with
# BENCH_ARGV_<ROW>, upper-cased with dashes as underscores.

set -u -o pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
tandem=$root/bin/tandem
cc=${BENCH_CC:-clang}
reps=${BENCH_REPS:-5}
level=${BENCH_LEVEL:--O2}
build=${BENCH_BUILD_DIR:-$here/.build}
csv=${BENCH_CSV:-$here/results.csv}

rows=${*:-"str-search utf8-validate json-parse hashmap sort-1m str-sort array-reduce field-access string-concat alloc-1m regex-match matmul"}

# The input each row runs at by default. Chosen so the slower side takes a
# couple of hundred milliseconds: long enough that the millisecond clock a
# program has is not the measurement's precision, short enough that the table
# finishes.
default_argv() {
    case $1 in
        str-search)     echo "4000000 256" ;;
        utf8-validate)  echo "2000000" ;;
        json-parse)     echo "120000" ;;
        hashmap)        echo "800000" ;;
        sort-1m)        echo "1000000" ;;
        str-sort)       echo "300000" ;;
        array-reduce)   echo "4000000 16" ;;
        field-access)   echo "1000000" ;;
        string-concat)  echo "500000" ;;
        alloc-1m)       echo "1000000" ;;
        regex-match)    echo "200000" ;;
        matmul)         echo "384" ;;
        *)              echo "" ;;
    esac
}

argv_for() {
    local upper
    upper=$(echo "BENCH_ARGV_$1" | tr 'a-z-' 'A-Z_')
    local override
    eval "override=\${$upper:-}"
    if [ -n "$override" ]; then echo "$override"; else default_argv "$1"; fi
}

if [ ! -x "$tandem" ]; then
    echo "bench-control: build the compiler first (make)" >&2
    exit 2
fi
if ! command -v "$cc" >/dev/null 2>&1; then
    echo "bench-control: no C compiler '$cc' (set BENCH_CC)" >&2
    exit 2
fi

mkdir -p "$build"
status=0
results=$build/results.tsv
: > "$results"

echo "# C-control harness: tandem vs C, both -O2, $reps rounds, medians"
echo "# tandem:   $("$tandem" --version 2>&1 | head -n 1)"
echo "# compiler: $("$cc" --version 2>&1 | head -n 1)"
echo "# level:    $level (both sides)"
echo "# load:     $(cut -d' ' -f1-3 /proc/loadavg) at start"
echo

# --- build both sides -----------------------------------------------------
for row in $rows; do
    tdm=$here/$row.tdm
    csrc=$here/$row.c
    if [ ! -f "$tdm" ] || [ ! -f "$csrc" ]; then
        echo "bench-control: no pair for '$row'" >&2
        status=1
        continue
    fi
    if ! "$tandem" build "$level" "$tdm" -o "$build/$row-tandem" >"$build/$row.tandem.log" 2>&1; then
        echo "bench-control: tandem build failed for $row" >&2
        tail -n 20 "$build/$row.tandem.log" >&2
        status=1
        continue
    fi
    if ! "$cc" "$level" -std=c11 -o "$build/$row-c" "$csrc" >"$build/$row.c.log" 2>&1; then
        echo "bench-control: C build failed for $row" >&2
        tail -n 20 "$build/$row.c.log" >&2
        status=1
        continue
    fi
done
[ "$status" -eq 0 ] || exit $status

# --- measure --------------------------------------------------------------
elapsed_of() { sed -n 's/^elapsed: \([0-9][0-9]*\) ms$/\1/p' | tail -n 1; }
result_of()  { sed -n '/^elapsed: /!p' | tail -n 1; }

# One run of one binary: prints "<ms> <cpu-share-percent> <result line>".
run_once() {
    local bin=$1; shift
    local out share
    TIMEFORMAT=%P
    out=$({ time "$bin" "$@" >"$build/.out" 2>"$build/.err"; } 2>"$build/.time") || true
    share=$(tr -d '\n' < "$build/.time")
    local ms
    ms=$(elapsed_of < "$build/.out")
    local res
    res=$(result_of < "$build/.out")
    echo "$ms $share $res"
}

median() {
    printf '%s\n' "$@" | sort -n | awk '
        { a[NR] = $1 }
        END {
            if (NR == 0) { print ""; exit }
            if (NR % 2) { print a[(NR + 1) / 2] }
            else { printf "%.1f\n", (a[NR / 2] + a[NR / 2 + 1]) / 2 }
        }'
}

minimum() { printf '%s\n' "$@" | sort -n | head -n 1; }

printf '| %-14s | %8s | %8s | %8s | %-9s | %s\n' row "tandem" "c" "ratio" "verdict" "argv"
printf '|%s|%s|%s|%s|%s|%s\n' "----------------" "---------:" "---------:" "---------:" "-----------" "------"

for row in $rows; do
    set -- $(argv_for "$row")
    tms_list=""; cms_list=""; tmin_share=-; cmin_share=-
    tmin=; cmin=; expect=
    ok=1

    r=1
    while [ "$r" -le "$reps" ]; do
        tr=$(run_once "$build/$row-tandem" "$@")
        cr=$(run_once "$build/$row-c" "$@")
        tms=$(echo "$tr" | cut -d' ' -f1)
        cms=$(echo "$cr" | cut -d' ' -f1)
        tsh=$(echo "$tr" | cut -d' ' -f2)
        csh=$(echo "$cr" | cut -d' ' -f2)
        tres=$(echo "$tr" | cut -d' ' -f3-)
        cres=$(echo "$cr" | cut -d' ' -f3-)

        if [ -z "$tms" ] || [ -z "$cms" ]; then
            echo "bench-control: $row round $r produced no elapsed line" >&2
            ok=0
            break
        fi
        if [ "$tres" != "$cres" ]; then
            echo "bench-control: $row round $r DISAGREES" >&2
            echo "  tandem: $tres" >&2
            echo "  c:      $cres" >&2
            ok=0
            break
        fi
        if [ -n "$expect" ] && [ "$tres" != "$expect" ]; then
            echo "bench-control: $row round $r changed its answer: '$expect' -> '$tres'" >&2
            ok=0
            break
        fi
        expect=$tres
        tms_list="$tms_list $tms"
        cms_list="$cms_list $cms"
        if [ -z "$tmin" ] || [ "$tms" -lt "$tmin" ]; then tmin=$tms; tmin_share=$tsh; fi
        if [ -z "$cmin" ] || [ "$cms" -lt "$cmin" ]; then cmin=$cms; cmin_share=$csh; fi
        r=$((r + 1))
    done

    if [ "$ok" -eq 0 ]; then
        status=1
        printf '| %-14s | %8s | %8s | %8s | %-9s | %s\n' "$row" "-" "-" "-" "MISMATCH" "$*"
        continue
    fi

    # shellcheck disable=SC2086  # the lists are word-split on purpose
    tmed=$(median $tms_list)
    # shellcheck disable=SC2086
    cmed=$(median $cms_list)
    ratio=$(awk -v t="$tmed" -v c="$cmed" 'BEGIN { if (c <= 0) print "-"; else printf "%.2f", t / c }')
    verdict=$(awk -v r="$ratio" 'BEGIN {
        if (r == "-") { print "-"; exit }
        if (r <= 0.95) printf "%.2fx faster", 1 / r
        else if (r < 1.05) printf "parity"
        else printf "%.2fx slower", r
    }')

    printf '| %-14s | %8s | %8s | %8s | %-9s | %s\n' "$row" "$tmed" "$cmed" "$ratio" "$verdict" "$*"
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
        "$row" "$*" "$tmed" "$cmed" "$ratio" "$tmin" "$tmin_share" "$cmin" "$cmin_share" "$reps" "$expect" >> "$results"
done

echo
echo "# load: $(cut -d' ' -f1-3 /proc/loadavg) at end"
echo "# a row is a measurement only if both CPU shares are near 100%; below that it is a direction."
echo "# csv: $csv"
if [ -s "$results" ]; then
    {
        echo "row,argv,tandem_median_ms,c_median_ms,ratio,tandem_min_ms,tandem_min_cpu_pct,c_min_ms,c_min_cpu_pct,rounds,result"
        cat "$results"
    } > "$csv"
fi

exit $status
