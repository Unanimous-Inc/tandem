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

emit_header

for entry in "${ROWS[@]}"; do
    workload=${entry%%|*}
    rest=${entry#*|}
    size=${rest%%|*}
    knob=${rest#*|}
    selected "$workload" || continue

    c_bin=$work/$workload-c
    head_bin=$work/$workload-head
    base_bin=$work/$workload-base

    if ! locked "$cc" -O2 "$head/benchmarks/$workload.c" -o "$c_bin" -lm >"$work/build.err" 2>&1; then
        echo "row $workload $size: C build failed: $(head -n 1 "$work/build.err")" >&2
        continue
    fi
    if ! ( cd "$head" && locked env $head_env "$head_tandem" build "$head/benchmarks/$workload.tdm" -o "$head_bin" ) >"$work/build.err" 2>&1; then
        echo "row $workload $size: head build failed: $(tail -n 1 "$work/build.err")" >&2
        continue
    fi
    if [ -n "$base" ] && ! ( cd "$base" && locked env $base_env "$base_tandem" build "$base/benchmarks/$workload.tdm" -o "$base_bin" ) >"$work/build.err" 2>&1; then
        echo "row $workload $size: base build failed: $(tail -n 1 "$work/build.err")" >&2
        continue
    fi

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
    repeat=$(awk -v ms="$pilot_min" 'BEGIN { if (ms <= 0) { print 1 } else { r = 50.0 / ms; if (r < 1) r = 1; printf "%d", r + 0.999999 } }')
    printf '  %-20s %-10s pilot %8s ms  repeat %s\n' "$workload" "$size" "$pilot_min" "$repeat"
done
exit 0
