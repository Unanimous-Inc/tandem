#!/usr/bin/env bash
# The 22-row benchmark table: each workload timed in Tandem and in its C twin,
# interleaved, with the per-row deltas against a clean-main Tandem tree.
#
#   ./benchmarks/bench-22.sh --head . --base /tmp/tandem-main
#   ./benchmarks/bench-22.sh --head . --head-env TANDEM_BACKEND=own --base .
#   ./benchmarks/bench-22.sh --only levenshtein-rows --reps 5
#   ./benchmarks/bench-22.sh --compile-time --head . --base /tmp/tandem-main
#
# What the table means, and how it is taken:
#   * the rows are the twenty-two in docs/benchmark-results.md: workload, argv,
#     and the C twin `benchmarks/<workload>.c` built `-O2 -lm`;
#   * every round runs the arms back to back on the same row (C, the head
#     tree, and the base tree when one is named), rotating which arm goes
#     first so no arm is always the one that pays for the previous one's cache;
#   * the row's figure is the median of the rounds, in the milliseconds each
#     program prints from its own monotonic clock, and the delta column is the
#     median of the per-round paired deltas (head - base) / base;
#   * a passing row must time at least 50 ms of Tandem work inside its timed
#     region. The repeat count comes from a pilot of the head binary alone (the
#     fastest of three warm runs): a row whose timed region already loops a
#     rounds/pairs argv has that argv multiplied, the other rows get
#     BENCH_REPEAT, and the reported figure is the total divided by the repeat
#     count. The repeat and the Tandem timed total are printed beside every row;
#   * the 1-minute load average is read before and after every run and the
#     row's range is printed beside the numbers;
#   * a passing row (Tandem median at or under C, in either tree) whose median
#     delta is more than +2% fails the run with exit 3: that is the merge bar;
#   * a row that does not build or does not print its elapsed line is named
#     with the reason instead of a number, and the run exits 1;
#   * the result line each program prints (everything before `elapsed:`) is
#     compared across the arms and a mismatch fails the row -- a fast wrong
#     answer is not a benchmark result.
#
# Every build in the script takes the shared box lock for the build alone
# (`flock -w 1800 /tmp/capy-heavy.lock`); the timed rounds run outside it.
# `--no-lock` skips the locking for a box that has no such lock.
#
# `--compile-time` measures the other half of the S9 gate against clang -O3:
# `tandem check`, `tandem ir`, `tandem build` (warm runtime cache) and
# `clang -O3 -c` on the merged runtime+program bitcode that `build --keep`
# leaves behind — and, when the own backend can build the program, its build
# time at the default level and at -O0 beside them.

set -u

here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")

cc=${BENCH_CC:-${TANDEM_CC:-clang}}
reps=15
timeout_s=${BENCH_22_TIMEOUT:-600}
lock=${BENCH_22_LOCK-/tmp/capy-heavy.lock}
use_lock=1
base=""
head=$root
head_env=""
base_env=""
only=""
skip=""
csv=""
md=""
compile_time=0
compile_file="benchmarks/map-set.tdm"
compile_reps=5
compile_own=0

while [ $# -gt 0 ]; do
    case $1 in
        --head) head=$2; shift 2 ;;
        --base) base=$2; shift 2 ;;
        --head-env) head_env=$2; shift 2 ;;
        --base-env) base_env=$2; shift 2 ;;
        --reps) reps=$2; shift 2 ;;
        --reps=*) reps=${1#*=}; shift ;;
        --only) only=$2; shift 2 ;;
        --only=*) only=${1#*=}; shift ;;
        --skip) skip=$2; shift 2 ;;
        --skip=*) skip=${1#*=}; shift ;;
        --cc) cc=$2; shift 2 ;;
        --csv) csv=$2; shift 2 ;;
        --md) md=$2; shift 2 ;;
        --timeout) timeout_s=$2; shift 2 ;;
        --no-lock) use_lock=0; shift ;;
        --compile-time) compile_time=1; shift ;;
        --compile-file) compile_file=$2; shift 2 ;;
        --compile-reps) compile_reps=$2; shift 2 ;;
        --compile-own) compile_own=1; shift ;;
        *) echo "usage: $0 [--head DIR] [--base DIR] [--head-env K=V] [--base-env K=V] [--reps N] [--only NAME] [--skip NAME] [--cc CC] [--csv FILE] [--md FILE] [--no-lock] [--compile-time]" >&2; exit 2 ;;
    esac
done

head=$(cd "$head" && pwd)
[ -n "$base" ] && base=$(cd "$base" && pwd)
head_tandem=$head/bin/tandem
if [ ! -x "$head_tandem" ]; then
    echo "bench-22: build the head compiler first ($head_tandem is missing)" >&2
    exit 2
fi
base_tandem=""
if [ -n "$base" ]; then
    base_tandem=$base/bin/tandem
    if [ ! -x "$base_tandem" ]; then
        echo "bench-22: the base tree has no built compiler ($base_tandem is missing)" >&2
        exit 2
    fi
fi

load1() {
    if [ -r /proc/loadavg ]; then awk '{print $1}' /proc/loadavg; else uptime | sed 's/.*load averages*: //' | awk '{print $1}'; fi
}
cpu_model=$(awk -F': ' '/model name/{print $2; exit}' /proc/cpuinfo 2>/dev/null)
[ -n "${cpu_model:-}" ] || cpu_model=$(uname -m)
cores=$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)
kernel=$(uname -sr)
cc_id=$("$cc" --version 2>/dev/null | head -n 1)
[ -n "$cc_id" ] || cc_id="$cc (version unknown)"

tree_id() {
    local dir=$1 commit dirty
    commit=$(git -C "$dir" rev-parse --short HEAD 2>/dev/null || echo unknown)
    dirty=$(git -C "$dir" status --porcelain 2>/dev/null | head -n 1)
    [ -n "$dirty" ] && commit="${commit}+dirty"
    printf '%s' "$commit"
}

# The twenty-two rows: workload | argv | repeat knob.
# `arg` rows loop a rounds/pairs argv inside the timed region; the harness
# multiplies that argv by the repeat count. `env` rows take BENCH_REPEAT.
ROWS=(
    "levenshtein-matrix|8 4000|arg"
    "levenshtein-matrix|32 300|arg"
    "levenshtein-matrix|128 20|arg"
    "levenshtein-matrix|512 1|arg"
    "levenshtein-matrix|2048 1|arg"
    "levenshtein-rows|8 4000|arg"
    "levenshtein-rows|32 300|arg"
    "levenshtein-rows|128 20|arg"
    "levenshtein-rows|512 1|arg"
    "levenshtein-rows|2048 1|arg"
    "levenshtein-batch|one run|batch"
    "nbody|200000|env"
    "nbody|1000000|env"
    "bintree|14 2|arg"
    "bintree|16 4|arg"
    "collection|20000|env"
    "collection|50000|env"
    "collection|100000|env"
    "collection|200000|env"
    "collection|1000000|env"
    "string-parts|one run|env"
    "map-set|one run|env"
)

selected() {
    local name=$1
    if [ -n "$only" ]; then
        case "$name" in *"$only"*) ;; *) return 1 ;; esac
    fi
    if [ -n "$skip" ]; then
        case "$name" in *"$skip"*) return 1 ;; esac
    fi
    return 0
}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# Run a build command under the shared lock when there is one; the timed rounds
# never hold it.
locked() {
    if [ "$use_lock" = 1 ]; then
        flock -w 1800 "$lock" "$@"
    else
        "$@"
    fi
}

run_cmd() {
    local envir=$1; shift
    if command -v timeout >/dev/null 2>&1; then
        if [ -n "$envir" ]; then env $envir timeout "$timeout_s" "$@"; else timeout "$timeout_s" "$@"; fi
    else
        if [ -n "$envir" ]; then env $envir "$@"; else "$@"; fi
    fi
}

elapsed_of() { sed -n 's/^elapsed: \([0-9][0-9.]*\) ms$/\1/p' | tail -n 1; }
result_of() { grep -v '^elapsed:' | head -n 1; }

median() {
    if [ ! -s "$1" ]; then echo ""; return; fi
    sort -n "$1" | awk '{a[NR]=$1} END {
        if (NR % 2) printf "%.4f", a[(NR+1)/2];
        else printf "%.4f", (a[NR/2] + a[NR/2 + 1]) / 2;
    }'
}

# round_argv <workload> <argv> <knob> <repeat>
round_argv() {
    local name=$1 argv=$2 knob=$3 rep=$4
    if [ "$argv" = "one run" ]; then
        [ "$knob" = batch ] && { echo "128 $((32 * rep))"; return; }
        echo "$argv" | sed 's/^one run$//'
        return
    fi
    case $knob in
        arg)
            local a b
            a=${argv%% *}
            b=${argv#* }
            echo "$a $((b * rep))"
            ;;
        batch)
            echo "128 $((32 * rep))"
            ;;
        *)
            echo "$argv"
            ;;
    esac
}

emit_header() {
    echo "bench-22: 22-row table on $(hostname), $cpu_model, $cores logical CPUs, $kernel"
    echo "  cc: $cc_id"
    echo "  head: $head ($(tree_id "$head"))${head_env:+ env $head_env}"
    if [ -n "$base" ]; then
        echo "  base: $base ($(tree_id "$base"))${base_env:+ env $base_env}"
    else
        echo "  base: (none — rows show head against C only)"
    fi
    echo "  reps: $reps  timeout: ${timeout_s}s  load (1m) now: $(load1)"
}

if [ "$compile_time" = 1 ]; then
    if [ ! -f "$head/$compile_file" ]; then
        echo "bench-22: no such program $head/$compile_file" >&2
        exit 2
    fi
    tfile=$head/$compile_file
    out=$work/compile-out
    echo "bench-22: compile time of $compile_file on $(hostname) ($cpu_model, $cores threads), $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "  head: $head ($(tree_id "$head"))   base: ${base:-none}"
    echo "  cc: $cc_id"

    time_median() {
        local label=$1; shift
        local envir=$1; shift
        local n=$compile_reps f=$work/times vals lo hi l0 l1
        case $label in *"clang"*) n=3 ;; esac
        : >"$f"
        l0=$(load1)
        local i=0
        while [ "$i" -lt "$n" ]; do
            local t0 t1
            t0=$(date +%s.%N)
            if ! run_cmd "$envir" "$@" >"$work/ct.err" 2>&1; then
                echo "| $label | failed | $(head -n 1 "$work/ct.err") |" 
                return
            fi
            t1=$(date +%s.%N)
            awk -v a="$t0" -v b="$t1" 'BEGIN { printf "%.3f\n", (b - a) * 1000 }' >>"$f"
            i=$((i + 1))
        done
        l1=$(load1)
        vals=$(sort -n "$f" | awk '{a[NR]=$1} END {printf "%.1f-%.1f", a[1], a[NR]}')
        local med
        if [ "$n" -ge 2 ]; then
            med=$(sort -n "$f" | awk '{a[NR]=$1} END {if (NR%2) printf "%.1f", a[(NR+1)/2]; else printf "%.1f", (a[NR/2]+a[NR/2+1])/2}')
        else
            med=$(awk '{printf "%.1f", $1}' "$f")
        fi
        printf '| %s | %s ms | %s ms | %s | %s reps | %s |\n' "$label" "$med" "$vals" "" "$n" "$l0-$l1"
    }

    echo
    echo "| step | median | min-max | note | reps | load |"
    echo "| --- | ---: | ---: | --- | ---: | --- |"
    time_median "tandem check" "" "$head_tandem" check "$tfile"
    time_median "tandem ir" "" "$head_tandem" ir "$tfile"
    # warm the runtime cache once, then time the warm build with --keep:
    # --keep bypasses the program cache, so the rep actually compiles
    locked env $head_env "$head_tandem" build "$tfile" -o "$out" --keep >/dev/null 2>&1 || echo "warm-up build failed" >&2
    rm -f "$out" "$out.ll" "$out.merged.bc"
    time_median "tandem build (warm runtime)" "$head_env" "$head_tandem" build "$tfile" -o "$out" --keep

    # the clang -O3 step on the merged runtime+program bitcode
    keep=$work/keep-out
    rm -f "$keep" "$keep.ll" "$keep.merged.bc"
    if locked env $head_env "$head_tandem" build "$tfile" -o "$keep" --keep >/dev/null 2>&1; then
        merged=$keep.merged.bc
        if [ ! -f "$merged" ]; then
            merged=$(ls "$keep"*.ll 2>/dev/null | head -n 1)
        fi
        if [ -n "$merged" ] && [ -f "$merged" ]; then
            time_median "clang -O3 -c (merged bitcode)" "" "$cc" -O3 -c "$merged" -o "$work/keep.o"
        else
            echo "| clang -O3 -c (merged bitcode) | failed | no merged IR left by --keep |" 
        fi
    else
        echo "| clang -O3 -c (merged bitcode) | failed | tandem build --keep failed |"
    fi

    if [ "$compile_own" = 1 ] || [ "$head_env" = "TANDEM_BACKEND=own" ]; then
        if locked env TANDEM_BACKEND=own "$head_tandem" build "$tfile" -o "$work/own-out" >"$work/own.err" 2>&1; then
            time_median "own backend -O3 (default)" "TANDEM_BACKEND=own" "$head_tandem" build "$tfile" -o "$work/own-out"
            time_median "own backend -O0" "TANDEM_BACKEND=own" "$head_tandem" build -O0 "$tfile" -o "$work/own-out"
        else
            printf '| own backend | failed | %s |\n' "$(head -n 1 "$work/own.err" | tr '|' '/')"
        fi
    fi
    exit 0
fi

emit_header
echo "  rows: $(printf '%s\n' "${ROWS[@]}" | wc -l | tr -d ' ')"

if [ -n "$csv" ]; then
    echo "row,workload,size,reps,repeat,head_ms,base_ms,c_ms,ratio,delta_pct,verdict,load" >"$csv"
fi

md_body=$work/md.md
: >"$md_body"
if [ -n "$base" ]; then
    printf '| workload | size | head ms | base ms | C ms | head/C | at 1.00x | reps | repeat | head timed total ms | delta vs base | load |\n' >>"$md_body"
    printf '| --- | --- | ---: | ---: | ---: | ---: | :--: | ---: | ---: | ---: | ---: | --- |\n' >>"$md_body"
else
    printf '| workload | size | head ms | C ms | head/C | at 1.00x | reps | repeat | head timed total ms | load |\n' >>"$md_body"
    printf '| --- | --- | ---: | ---: | ---: | :--: | ---: | ---: | ---: | --- |\n' >>"$md_body"
fi

status=0
regressions=0
row_no=0

for entry in "${ROWS[@]}"; do
    workload=${entry%%|*}
    rest=${entry#*|}
    size=${rest%%|*}
    knob=${rest#*|}

    if ! selected "$workload"; then
        continue
    fi
    row_no=$((row_no + 1))

    c_bin=$work/$workload-c
    head_bin=$work/$workload-head
    base_bin=$work/$workload-base

    build_fail=""
    if ! locked "$cc" -O2 "$head/benchmarks/$workload.c" -o "$c_bin" -lm >"$work/build.err" 2>&1; then
        build_fail="C build failed: $(head -n 1 "$work/build.err")"
    fi
    if [ -z "$build_fail" ]; then
        if ! ( cd "$head" && locked env $head_env "$head_tandem" build "$head/benchmarks/$workload.tdm" -o "$head_bin" ) >"$work/build.err" 2>&1; then
            build_fail="head build failed: $(tail -n 1 "$work/build.err")"
        fi
    fi
    if [ -z "$build_fail" ] && [ -n "$base" ]; then
        if ! ( cd "$base" && locked env $base_env "$base_tandem" build "$base/benchmarks/$workload.tdm" -o "$base_bin" ) >"$work/build.err" 2>&1; then
            build_fail="base build failed: $(tail -n 1 "$work/build.err")"
        fi
    fi
    if [ -n "$build_fail" ]; then
        echo "row $workload $size: $build_fail" >&2
        if [ -n "$base" ]; then
            printf '| %s | %s | - | - | - | - | - | - | - | - | - | %s |\n' "$workload" "$size" "$build_fail" >>"$md_body"
        else
            printf '| %s | %s | - | - | - | - | - | - | - | %s |\n' "$workload" "$size" "$build_fail" >>"$md_body"
        fi
        status=1
        continue
    fi

    # Pilot: the head binary alone, three warm runs at repeat 1.
    sub_args=""
    [ "$size" != "one run" ] && sub_args=$size
    pilot_min=""
    i=0
    while [ "$i" -lt 3 ]; do
        if [ "$knob" = env ]; then
            out=$(run_cmd "BENCH_REPEAT=1" "$head_bin" $sub_args 2>/dev/null)
        else
            out=$(run_cmd "" "$head_bin" $(round_argv "$workload" "$size" "$knob" 1) 2>/dev/null)
        fi
        v=$(printf '%s\n' "$out" | elapsed_of)
        if [ -n "$v" ]; then
            if [ -z "$pilot_min" ] || awk -v a="$v" -v b="$pilot_min" 'BEGIN { exit !(a < b) }'; then
                pilot_min=$v
            fi
        fi
        i=$((i + 1))
    done
    if [ -z "$pilot_min" ]; then
        echo "row $workload $size: the head binary printed no elapsed line" >&2
        status=1
        continue
    fi
    repeat=$(awk -v ms="$pilot_min" 'BEGIN { if (ms <= 0) { print 1 } else { r = 50.0 / ms; if (r < 1) r = 1; printf "%d", r + 0.999999 } }')
    [ "$repeat" -lt 1 ] && repeat=1

    rargv=$(round_argv "$workload" "$size" "$knob" "$repeat")

    arms=""
    [ -n "$base" ] && arms="base "
    arms="${arms}head c"
    n_arms=0
    for a in $arms; do n_arms=$((n_arms + 1)); done

    # per-arm round files
    for a in $arms; do : >"$work/val-$a"; done

    round=1
    load_min=""; load_max=""; mismatch=""
    while [ "$round" -le "$reps" ]; do
        # rotate the arm order every round
        start=$(( (round - 1) % n_arms ))
        idx=0
        for a in $arms; do
            if [ "$idx" -ge "$start" ]; then :; fi
            idx=$((idx + 1))
        done
        # build the rotated list in two passes over $arms
        rot=""
        pass=0
        while [ "$pass" -lt 2 ]; do
            idx=0
            for a in $arms; do
                if [ "$pass" -eq 0 ]; then
                    [ "$idx" -ge "$start" ] && rot="$rot $a"
                else
                    [ "$idx" -lt "$start" ] && rot="$rot $a"
                fi
                idx=$((idx + 1))
            done
            pass=$((pass + 1))
        done

        for a in $rot; do
            case $a in
                head) bin=$head_bin; envir=$head_env ;;
                base) bin=$base_bin; envir=$base_env ;;
                c) bin=$c_bin; envir="" ;;
            esac
            l0=$(load1)
            if [ "$knob" = env ]; then
                out=$(run_cmd "BENCH_REPEAT=$repeat $envir" "$bin" $sub_args 2>/dev/null)
            else
                out=$(run_cmd "$envir" "$bin" $rargv 2>/dev/null)
            fi
            l1=$(load1)
            v=$(printf '%s\n' "$out" | elapsed_of)
            if [ -z "$v" ]; then
                echo "row $workload $size round $round arm $a: no elapsed line" >&2
                status=1
                continue
            fi
            # the program timed `repeat` copies inside one region: the row's
            # figure is the per-repetition cost
            v=$(awk -v v="$v" -v r="$repeat" 'BEGIN { printf "%.4f", v / r }')
            res=$(printf '%s\n' "$out" | result_of)
            if [ -z "$mismatch" ]; then
                mismatch="$a:$res"
            else
                if [ "${mismatch#*:}" != "$res" ]; then
                    mismatch="MISMATCH"
                fi
            fi
            echo "$v" >>"$work/val-$a"
            for l in "$l0" "$l1"; do
                if [ -z "$load_min" ] || awk -v a="$l" -v b="$load_min" 'BEGIN { exit !(a < b) }'; then load_min=$l; fi
                if [ -z "$load_max" ] || awk -v a="$l" -v b="$load_max" 'BEGIN { exit !(a > b) }'; then load_max=$l; fi
            done
        done
        round=$((round + 1))
    done

    if [ "$mismatch" = "MISMATCH" ]; then
        echo "row $workload $size: the arms printed different result lines" >&2
        status=1
    fi

    head_ms=$(median "$work/val-head")
    c_ms=$(median "$work/val-c")
    base_ms=""
    delta=""
    if [ -n "$base" ]; then
        base_ms=$(median "$work/val-base")
        : >"$work/delta"
        paste "$work/val-head" "$work/val-base" | awk '{ if ($2 + 0 > 0) printf "%.4f\n", ($1 - $2) / $2 * 100 }' >"$work/delta"
        delta=$(median "$work/delta")
    fi

    ratio=$(awk -v t="$head_ms" -v c="$c_ms" 'BEGIN { if (c + 0 > 0) printf "%.2f", t / c; else print "-" }')
    pass_base=0
    if [ -n "$base" ]; then
        pass_base=$(awk -v t="$base_ms" -v c="$c_ms" 'BEGIN { print (t + 0 <= c + 0) ? 1 : 0 }')
    fi
    pass_head=$(awk -v t="$head_ms" -v c="$c_ms" 'BEGIN { print (t + 0 <= c + 0) ? 1 : 0 }')
    verdict="-"
    if [ "$pass_head" = 1 ]; then verdict="pass"; else verdict="fail"; fi
    if [ -n "$delta" ] && [ "$delta" != "" ]; then
        over=$(awk -v d="$delta" 'BEGIN { print (d + 0 > 2.0) ? 1 : 0 }')
        if [ "$over" = 1 ] && { [ "$pass_head" = 1 ] || [ "$pass_base" = 1 ]; }; then
            verdict="$verdict REGRESSED"
            regressions=$((regressions + 1))
        fi
    fi

    timed_total=$(awk -v ms="$head_ms" -v r="$repeat" 'BEGIN { printf "%.1f", ms * r }')
    loads="$load_min-$load_max"

    if [ -n "$base" ]; then
        printf '| %s | %s | %s | %s | %s | %sx | %s | %s | %s | %s | %+0.1f%% | %s |\n' \
            "$workload" "$size" "$head_ms" "$base_ms" "$c_ms" "$ratio" "$verdict" "$reps" "$repeat" "$timed_total" "$delta" "$loads" >>"$md_body"
        printf '%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n' \
            "$row_no" "$workload" "$size" "$reps" "$repeat" "$head_ms" "$base_ms" "$c_ms" "$ratio" "$delta" "$verdict" "$loads" >>"${csv:-/dev/null}"
    else
        printf '| %s | %s | %s | %s | %sx | %s | %s | %s | %s | %s |\n' \
            "$workload" "$size" "$head_ms" "$c_ms" "$ratio" "$verdict" "$reps" "$repeat" "$timed_total" "$loads" >>"$md_body"
        printf '%s,%s,%s,%s,%s,%s,,%s,%s,,%s,%s\n' \
            "$row_no" "$workload" "$size" "$reps" "$repeat" "$head_ms" "$c_ms" "$ratio" "$verdict" "$loads" >>"${csv:-/dev/null}"
    fi
done

cat "$md_body"
echo
echo "rows measured: $row_no   load range (1m): ${load_min:-?}-${load_max:-?}   passing-row regressions (>2%): $regressions"
if [ -n "$md" ]; then
    { emit_header; cat "$md_body"; } >"$md"
    echo "md: $md"
fi
if [ -n "$csv" ]; then
    echo "csv: $csv"
fi
if [ "$regressions" -gt 0 ]; then
    exit 3
fi
exit $status
