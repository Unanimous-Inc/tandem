#!/usr/bin/env bash
# One suite, three languages: the same workload in Tandem, in C at -O2 and in
# Python 3, on identical inputs, timed the same way.
#
#   flock -w 300 /tmp/capy-heavy.lock ./benchmarks/bench-suite.sh
#   flock /tmp/capy-heavy.lock ./benchmarks/bench-suite.sh --reps 9
#   flock /tmp/capy-heavy.lock ./benchmarks/bench-suite.sh --only levenshtein
#   flock /tmp/capy-heavy.lock ./benchmarks/bench-suite.sh --skip collection
#
# Run the whole suite under the heavy lock: the builds are inside it, and a
# compile on another core moves these numbers. The script does not take the
# lock itself, so it cannot deadlock against a caller that already holds it.
#
# Method, in full, in benchmarks/README-bench.md. In short:
#   * every workload is a separate process, sized by argv, so all three
#     languages run the same input;
#   * the languages are interleaved: each round runs tandem, C and Python back
#     to back, and the round is repeated --reps times. Three numbers in a row
#     are therefore measured under the same contention, which is the only way a
#     ratio survives a shared machine. Each run's CPU time is read beside its
#     wall time and the share (cpu/wall) is printed with the row: a share well
#     below 1 says the row measured the queue as much as the code;
#   * cold = the first run of that binary after the build, one per language;
#     warm = one discarded round, then --reps measured rounds;
#   * the headline number is the minimum of the measured runs (least
#     interference from the rest of the box); the mean and median are printed
#     beside it so the spread is visible;
#   * "elapsed" is the program's own monotonic timer wrapped around the
#     workload only -- not process start-up, input generation or printing;
#   * a passing row must time at least 50 ms of Tandem work inside its timed
#     region. A row below that floor is repeated inside the timed region until
#     it clears 50 ms (the harness multiplies the workload's own rounds/pairs
#     argument, or passes BENCH_REPEAT to the program, which runs that many
#     copies inside its own timer), and the reported figure is the total
#     divided by the repeat count. Rows already at or over the floor run once,
#     with their sizes unchanged. The repeat count is printed with every row;
#   * the load average is recorded before and after every workload;
#   * every run names its toolchain -- both C compilers, CPython, the Tandem
#     commit and its dirty state, the cores and the kernel -- on one line that
#     is written to stdout, to the Markdown above the table and to
#     results/<stamp>.meta, and every CSV row carries the run stamp, so a row
#     pasted into a document cannot arrive without the compiler that made it.
#     A row without a compiler version is not a row: on 16 December the
#     published Levenshtein rows were two days and up to 300x stale, and the
#     bintree C column moved 21.5 ms -> 40.6 ms with the same `cc -O2` and the
#     same C source;
#   * the result line each program prints is compared across the three
#     languages, and a mismatch fails the suite: a fast wrong answer is not a
#     benchmark result.

set -u

here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem
cc=${TANDEM_CC:-cc}
py=${TANDEM_PY:-python3}
reps=5
timeout_s=${TANDEM_BENCH_TIMEOUT:-180}
only=""
skip=""
results=$here/results

while [ $# -gt 0 ]; do
    case $1 in
        --reps) reps=$2; shift 2 ;;
        --reps=*) reps=${1#*=}; shift ;;
        --only) only=$2; shift 2 ;;
        --only=*) only=${1#*=}; shift ;;
        --skip) skip=$2; shift 2 ;;
        --skip=*) skip=${1#*=}; shift ;;
        --timeout) timeout_s=$2; shift 2 ;;
        *) echo "usage: $0 [--reps N] [--only NAME] [--skip NAME] [--timeout SECONDS]" >&2; exit 2 ;;
    esac
done
default_reps=$reps

if [ ! -x "$tandem" ]; then
    echo "bench-suite: build the compiler first (make)" >&2
    exit 2
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$results"
stamp=$(date -u +%Y%m%dT%H%M%SZ)
csv=$results/$stamp.csv
bad=0

# Platform compatibility: Linux reads /proc and /sys; Darwin uses sysctl.
# The rest of the suite stays compatible with bash 3.2, which is what
# /usr/bin/env bash finds on a stock macOS.
load1() {
    if [ -r /proc/loadavg ]; then
        awk '{print $1}' /proc/loadavg
    elif [ "$(uname -s)" = "Darwin" ] && command -v sysctl >/dev/null 2>&1; then
        sysctl -n vm.loadavg 2>/dev/null | awk '{print $2}'
    else
        uptime | sed 's/.*load averages*: //' | awk '{print $1}'
    fi
}

case "$(uname -s)" in
    Darwin)
        cpu_model=$(sysctl -n machdep.cpu.brand_string 2>/dev/null)
        threads=$(sysctl -n hw.ncpu 2>/dev/null)
        cores=$(sysctl -n hw.physicalcpu 2>/dev/null)
        ;;
    *)
        cpu_model=$(awk -F': ' '/model name/{print $2; exit}' /proc/cpuinfo 2>/dev/null)
        threads=$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null)
        cores=$(awk -F: '/^core id/{print $2}' /proc/cpuinfo 2>/dev/null | sort -u | wc -l)
        ;;
esac
[ -n "${cpu_model:-}" ] || cpu_model="unknown CPU"
[ -n "${threads:-}" ] || threads=$(getconf _NPROCESSORS_ONLN 2>/dev/null)
[ -n "${threads:-}" ] || threads=1
[ -n "${cores:-}" ] || cores=$threads
[ "$cores" -ge 1 ] 2>/dev/null || cores=$threads

# macOS ships neither GNU timeout nor necessarily coreutils; fall back to
# Perl's alarm, which survives exec and terminates the child.
if command -v timeout >/dev/null 2>&1; then
    run_timeout() { timeout "$timeout_s" "$@"; }
elif command -v gtimeout >/dev/null 2>&1; then
    run_timeout() { gtimeout "$timeout_s" "$@"; }
else
    run_timeout() {
        perl -e 'my $t = shift; alarm $t; exec @ARGV or exit 127' "$timeout_s" "$@"
    }
fi

# The toolchain is part of the measurement, so it is captured before any build
# and printed with the table rather than left to whoever copies the numbers.
first_line() { head -n 1 2>/dev/null; }
cc_id=$("$cc" --version 2>/dev/null | first_line)
[ -n "$cc_id" ] || cc_id="$cc (version unknown)"
clang_id=$(command -v clang >/dev/null 2>&1 && clang --version 2>/dev/null | first_line)
[ -n "$clang_id" ] || clang_id="clang: not installed"
py_id=$("$py" -VV 2>&1 | first_line)
[ -n "$py_id" ] || py_id="$py (version unknown)"
kernel=$(uname -sr)
governor=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null)
turbo=$(cat /sys/devices/system/cpu/intel_pstate/no_turbo 2>/dev/null)
[ -n "$turbo" ] && turbo="no_turbo=$turbo" || turbo="turbo state unknown"
# The package temperature, from lm-sensors when it is installed. A benchmark
# that runs after a fifteen-minute build on the same box is measuring the
# thermal state of the CPU as much as the code.
package_temp() { command -v sensors >/dev/null 2>&1 || return 0; sensors 2>/dev/null | grep -E '^(Package id 0|Tctl|Tdie)' | head -n 1 | sed -n 's/.*: *+\([0-9.]*\)°C.*/\1/p'; }
temp_start=$(package_temp)
tandem_sha=$(git -C "$root" rev-parse HEAD 2>/dev/null)
if [ -z "$tandem_sha" ]; then
    tandem_sha=unknown
elif git -C "$root" status --porcelain --untracked-files=no 2>/dev/null | grep -q .; then
    tandem_sha=$tandem_sha"-dirty"
else
    tandem_sha=$tandem_sha"-clean"
fi
load_start=$(load1)
thermal="${governor:-unknown governor}, $turbo${temp_start:+, package ${temp_start}C}"
toolchain="c compiler: $cc_id | clang: $clang_id | python: $py_id | tandem: $tandem_sha | $threads threads on $cores cores, $cpu_model | $kernel | $thermal | load $load_start at start"
printf '%s\n' "$toolchain" >"$results/$stamp.meta"
printf 'toolchain: %s\n' "$toolchain"

# argv for each timed size, "|"-separated; empty means run the program's own
# defaults. The Levenshtein sizes repeat the same pair so that every size is
# about a second of work on the slowest implementation instead of a rounding
# error; the repeat count is identical in all three languages.
sizes_for() {
    case $1 in
        levenshtein-matrix) echo "8 4000|32 300|128 20|512 1|2048 1" ;;
        levenshtein-rows)   echo "8 4000|32 300|128 20|512 1|2048 1" ;;
        levenshtein-batch)  echo "" ;;
        nbody)              echo "200000|1000000" ;;
        bintree)            echo "14 2|16 4" ;;
        collection)         echo "20000|50000|100000|200000|1000000" ;;
    esac
}

workloads="levenshtein-matrix levenshtein-rows levenshtein-batch nbody bintree collection string-parts map-set"

# Workloads whose timed region already loops a repeat argument (rounds for the
# Levenshtein pairs and bintree, pairs for the batch) take the harness's repeat
# count as a multiplier on that argument instead of a BENCH_REPEAT loop, so the
# measured program stays byte-for-byte the program the earlier tables timed.
scale_args() { # scale_args <name> <args> <repeat> : echoes the argv to run
    local rep=$3
    case $1 in
        levenshtein-matrix|levenshtein-rows)
            set -- $2
            if [ $# -ge 2 ]; then echo "$1 $(( $2 * rep ))"; else echo "$1 $(( 1 * rep ))"; fi ;;
        levenshtein-batch)
            echo "128 $(( 32 * rep ))" ;;
        bintree)
            set -- $2
            if [ $# -ge 2 ]; then echo "$1 $(( $2 * rep ))"; else echo "$1 $(( 8 * rep ))"; fi ;;
        *) echo "$2" ;;
    esac
}

parse_elapsed() { sed -n 's/^elapsed: \([0-9][0-9.]*\) ms$/\1/p' | tail -n 1; }
parse_result()  { grep -v '^elapsed:' ; }

run_bin() { # run_bin <binary> <args...> : prints stdout, fails on nonzero exit
    run_timeout "$@"
}

printf 'building\n'
for name in $workloads; do
    [ -x "$tandem" ] || exit 2
    if ! "$tandem" build "$here/$name.tdm" -o "$work/$name-tdm" >"$work/err" 2>&1; then
        echo "$name: tandem build failed" >&2
        sed -n '1,5p' "$work/err" >&2
        bad=1
    fi
    if ! "$cc" -O2 "$here/$name.c" -o "$work/$name-c" -lm >"$work/err" 2>&1; then
        echo "$name: c build failed" >&2
        sed -n '1,5p' "$work/err" >&2
        bad=1
    fi
    # An optional second C twin, named <workload>-push.c, written in the idiom
    # the Tandem program actually uses rather than the best C can do. Two C
    # numbers are the honest way to report a language difference: one says "C
    # can do this job this fast", the other says "C doing it the way Tandem
    # does is this fast", and the gap between them is what the workload's
    # shape is worth.
    if [ -f "$here/$name-push.c" ]; then
        if ! "$cc" -O2 "$here/$name-push.c" -o "$work/$name-cpush" -lm >"$work/err" 2>&1; then
            echo "$name: c-push build failed" >&2
            sed -n '1,5p' "$work/err" >&2
            bad=1
        fi
    fi
done
[ "$bad" = 0 ] || exit 1

echo "name,size,lang,cold_ms,min_ms,median_ms,mean_ms,reps,repeat,load_before,load_after,cpu_share,run" >"$csv"

# A passing row must time at least this much Tandem work inside its timed
# region. A row below the floor is repeated inside the timed region until it
# clears the floor; the reported time is the total divided by the repeat count.
floor_ms=50

for name in $workloads; do
    if [ -n "$only" ]; then
        case $name in *"$only"*) ;; *) continue ;; esac
    fi
    if [ -n "$skip" ]; then
        case $name in *"$skip"*) continue ;; esac
    fi
    specs=$(sizes_for "$name")
    if [ -z "$specs" ]; then specs="default"; fi
    old_ifs=$IFS
    IFS='|'
    for spec in $specs; do
        IFS=$old_ifs
        label=${spec:-none}
        label=${label// /x}
        reps=$default_reps
        args=""
        [ "$spec" = "default" ] || args=$spec
        run_args=$args

        langs="tdm c py"
        [ -f "$here/$name-push.c" ] && langs="tdm c cpush py"

        cold_tdm="" cold_c="" cold_cpush="" cold_py=""
        line_tdm="" line_c="" line_cpush="" line_py=""

        lang_label() {
            case $1 in
                tdm) echo tandem ;; c) echo c ;; cpush) echo c-push ;; py) echo python ;;
            esac
        }
        invoke() { # invoke <lang> <stdout> <stderr>
            case $1 in
                py)    run_timeout "$py" "$here/$name.py" $run_args >"$2" 2>"$3" ;;
                tdm)   run_timeout "$work/$name-tdm" $run_args >"$2" 2>"$3" ;;
                c)     run_timeout "$work/$name-c" $run_args >"$2" 2>"$3" ;;
                cpush) run_timeout "$work/$name-cpush" $run_args >"$2" 2>"$3" ;;
            esac
        }

        # Pilot the Tandem binary alone to size the repeat count: the fastest
        # of three warm runs, so one lucky run cannot undercount the repeats.
        # A row already at or over the floor keeps its size and runs once.
        pilot_min=""
        for pilot in 1 2 3; do
            if ! BENCH_REPEAT=1 invoke tdm "$work/out" "$work/err"; then
                echo "$name $spec tandem pilot: run failed" >&2
                sed -n '1,5p' "$work/err" >&2
                bad=1
                break 2
            fi
            wall_p=$(sed -n 's/^elapsed: \([0-9][0-9.]*\) ms$/\1/p' "$work/out" | tail -n 1)
            if [ -n "$wall_p" ] && { [ -z "$pilot_min" ] || awk -v a="$wall_p" -v b="$pilot_min" 'BEGIN { exit !(a < b) }'; }; then
                pilot_min=$wall_p
            fi
        done
        repeat=$(awk -v f="$floor_ms" -v p="$pilot_min" 'BEGIN { if (p + 0 > 0 && p + 0 < f) { r = int((f + p - 0.000000001) / p); if (r < 1) r = 1; print r } else print 1 }')
        [ -n "$repeat" ] || repeat=1
        run_args=$(scale_args "$name" "$args" "$repeat")
        attempt=1

        while :; do
            load_before=$(load1)
            rm -f "$work"/rep.*
            # Round 0 is the cold run of each binary, round 1 is discarded as
            # warm, rounds 2..reps+1 are measured. Every language runs inside
            # every round, seconds apart, so the numbers in a row were taken
            # under the same contention. The program repeats its workload
            # BENCH_REPEAT times inside its own timed region; the reported
            # figure is the total divided by that repeat count. TIMEFORMAT
            # gives each run's CPU time beside its wall time, and the load
            # average is read before and after every arm.
            for round in $(seq 0 $((reps + 1))); do
                for lang in $langs; do
                    label_lang=$(lang_label "$lang")
                    arm_load_before=$(load1)
                    TIMEFORMAT='%R %U %S'
                    { time BENCH_REPEAT="$repeat" invoke "$lang" "$work/out" "$work/err"; } 2>"$work/time"
                    rc=$?
                    arm_load_after=$(load1)
                    if [ $rc -ne 0 ]; then
                        echo "$name $spec $label_lang: run failed (exit $rc)" >&2
                        sed -n '1,5p' "$work/err" >&2
                        bad=1
                        break 3
                    fi
                    wall_raw=$(sed -n 's/^elapsed: \([0-9][0-9.]*\) ms$/\1/p' "$work/out" | tail -n 1)
                    wall=$(awk -v w="${wall_raw:-0}" -v r="$repeat" 'BEGIN { printf "%.3f", w / r }')
                    line=$(grep -v '^elapsed:' "$work/out")
                    read -r real user sys <"$work/time"
                    if [ "$round" -eq 0 ]; then
                        printf -v "cold_$lang" '%s' "${wall:-0}"
                        printf -v "line_$lang" '%s' "$line"
                    elif [ "$round" -ge 2 ]; then
                        share=$(awk -v u="$user" -v s="$sys" -v r="$real" 'BEGIN { if (r + 0 > 0) printf "%.2f", (u + s) / r; else print "-" }')
                        [ -n "$wall_raw" ] && printf '%s %s %s %s\n' "$wall" "$share" "$arm_load_before" "$arm_load_after" >>"$work/rep.$lang"
                        prevvar="line_$lang"
                        if [ "${!prevvar}" != "$line" ]; then
                            echo "$name $spec $label_lang: result line changed between rounds" >&2
                            printf '  first: %s\n  now:   %s\n' "${!prevvar}" "$line" >&2
                            bad=1
                        fi
                    fi
                done
            done

            line_tdm=${line_tdm:-} line_c=${line_c:-} line_py=${line_py:-}
            line_cpush=${line_cpush:-}
            if [ -n "$line_cpush" ] && [ "$line_cpush" != "$line_tdm" ]; then
                echo "$name $spec: c-push result line differs from tandem" >&2
                printf '  tandem: %s\n  c-push: %s\n' "$line_tdm" "$line_cpush" >&2
                bad=1
            fi
            if [ "$line_tdm" != "$line_c" ] || [ "$line_c" != "$line_py" ]; then
                echo "$name $spec: result lines differ" >&2
                printf '  tandem: %s\n  c:      %s\n  python: %s\n' "$line_tdm" "$line_c" "$line_py" >&2
                bad=1
            fi

            # The floor is a property of the measured Tandem side: if the
            # measured median times the repeat count is still under the floor,
            # raise the repeat count and take the row again.
            tdm_sorted="$work/rep.tdm.sorted"
            sort -n "$work/rep.tdm" -o "$tdm_sorted" 2>/dev/null
            tdm_median=$(awk '{a[NR]=$1} END {if (NR) printf "%.3f", (NR % 2) ? a[(NR+1)/2] : (a[NR/2]+a[NR/2+1])/2}' "$tdm_sorted" 2>/dev/null)
            if [ "$repeat" -gt 1 ] && awk -v m="${tdm_median:-0}" -v r="$repeat" -v f="$floor_ms" 'BEGIN { exit !(m * r < f) }'; then
                if [ "$attempt" -ge 3 ]; then
                    echo "$name $spec: tandem timed region still under ${floor_ms} ms at repeat $repeat" >&2
                    bad=1
                    break 2
                fi
                repeat=$(awk -v f="$floor_ms" -v m="${tdm_median:-0}" -v r="$repeat" 'BEGIN { r2 = int((f * 1.05) / m); if (r2 <= r) r2 = r + 1; print r2 }')
                run_args=$(scale_args "$name" "$args" "$repeat")
                attempt=$((attempt + 1))
                continue
            fi

            for lang in $langs; do
                label_lang=$(lang_label "$lang")
                sort -n "$work/rep.$lang" -o "$work/rep.$lang.sorted" 2>/dev/null
                min=$(awk 'NR == 1 { print $1 }' "$work/rep.$lang.sorted" 2>/dev/null)
                share=$(awk 'NR == 1 { print $2 }' "$work/rep.$lang.sorted" 2>/dev/null)
                mean=$(awk '{s+=$1} END {if (NR) printf "%.3f", s/NR}' "$work/rep.$lang" 2>/dev/null)
                median=$(awk '{a[NR]=$1} END {if (NR) printf "%.3f", (NR % 2) ? a[(NR+1)/2] : (a[NR/2]+a[NR/2+1])/2}' "$work/rep.$lang.sorted" 2>/dev/null)
                arm_load_lo=$(awk 'NR == 1 { print $3 }' "$work/rep.$lang" 2>/dev/null)
                arm_load_hi=$(awk '{ v = $4 } END { print v }' "$work/rep.$lang" 2>/dev/null)
                coldvar="cold_$lang"
                cold_val=${!coldvar}
                printf '%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n' "$name" "$label" \
                    "$label_lang" "$cold_val" "${min:--}" "${median:--}" "${mean:--}" \
                    "$reps" "$repeat" "${arm_load_lo:--}" "${arm_load_hi:--}" "${share:--}" "$stamp" >>"$csv"
                case $label_lang in
                    tandem) results_tdm=$min ;;
                    c) results_c=$min ;;
                    c-push) results_cpush=$min ;;
                    python) results_py=$min ;;
                esac
            done
            printf '%-22s %-10s repeat=%-4s %s\n' "$name" "$label" "$repeat" "$line_c"
            break
        done
    done
    IFS=$old_ifs
done

# Markdown table from the CSV
temp_end=$(package_temp)
md=$results/$stamp.md
{
    echo "# Benchmarks: tandem vs C (-O2) vs Python 3"
    echo
    echo "Run $stamp. At end: load $(load1), ${governor:-unknown governor}, $turbo${temp_end:+, package ${temp_end}C}."
    echo
    echo "$toolchain"
    echo
    echo "Paste this line with the table. A row without a compiler version is not a row."
    echo "| workload | size | tandem ms | C ms | C push ms | Python ms | tandem/C | tandem/C push | tandem/Python | C/Python | reps | repeat | CPU share t/c/cp/py | load t/c/cp/py |"
    echo "|---|---|---|---|---|---|---|---|---|---|---|---|---|---|"
    awk -F, '
         function ratio(a, b) { if (a == "" || b == "" || b + 0 == 0) return "-"; return sprintf("%.2fx", a / b) }
         function dash(v) { return (v == "") ? "-" : v }
         function num(v) {
             if (v == "") return "-";
             if (v + 0 >= 1000) return sprintf("%.2f s", v / 1000);
             if (v + 0 < 1) return sprintf("%.3f", v);
             return sprintf("%.1f", v);
         }
         NR > 1 {
             key = $1 SUBSEP $2;
             if ($3 == "tandem") { t[key] = $5; ts[key] = $12; tl[key] = $10 "-" $11 }
             else if ($3 == "c") { c[key] = $5; cs[key] = $12; cl[key] = $10 "-" $11 }
             else if ($3 == "c-push") { cp[key] = $5; cps[key] = $12; cpl[key] = $10 "-" $11 }
             else if ($3 == "python") { p[key] = $5; ps[key] = $12; pl[key] = $10 "-" $11 }
             reps[key] = $8; repeat[key] = $9;
             order[key] = $1 "|" $2;
         }
         END {
             for (k in order) {
                 split(order[k], f, "|");
                 printf "| %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s/%s/%s/%s | %s/%s/%s/%s |\n", f[1], f[2],
                     num(t[k]), num(c[k]), num(cp[k]), num(p[k]), ratio(t[k], c[k]),
                     ratio(t[k], cp[k]), ratio(t[k], p[k]), ratio(c[k], p[k]),
                     dash(reps[k]), dash(repeat[k]),
                     dash(ts[k]), dash(cs[k]), dash(cps[k]), dash(ps[k]),
                     dash(tl[k]), dash(cl[k]), dash(cpl[k]), dash(pl[k]);
             }
         }' "$csv"
} >"$md"

echo
sed -n '5,$p' "$md"
echo
echo "wrote $csv and $md"
[ "$bad" = 0 ] || exit 1
