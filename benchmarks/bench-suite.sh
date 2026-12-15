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
#   * cold = the first run of that binary after the build;
#     warm = one discarded run, then --reps measured runs;
#   * the headline number is the minimum of the measured runs (least
#     interference from the rest of the box); the mean and median are printed
#     beside it so the spread is visible;
#   * "elapsed" is the program's own monotonic timer wrapped around the
#     workload only -- not process start-up, input generation or printing;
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
default_reps=$reps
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

# The toolchain is part of the measurement, so it is captured before any build
# and printed with the table rather than left to whoever copies the numbers.
first_line() { head -n 1 2>/dev/null; }
cc_id=$("$cc" --version 2>/dev/null | first_line)
[ -n "$cc_id" ] || cc_id="$cc (version unknown)"
clang_id=$(command -v clang >/dev/null 2>&1 && clang --version 2>/dev/null | first_line)
[ -n "$clang_id" ] || clang_id="clang: not installed"
py_id=$("$py" -VV 2>&1 | first_line)
[ -n "$py_id" ] || py_id="$py (version unknown)"
cpu_model=$(awk -F': ' '/model name/{print $2; exit}' /proc/cpuinfo)
threads=$(nproc)
cores=$(awk -F: '/^core id/{print $2}' /proc/cpuinfo | sort -u | wc -l)
[ "$cores" -ge 1 ] 2>/dev/null || cores=$threads
kernel=$(uname -sr)
governor=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null)
turbo=$(cat /sys/devices/system/cpu/intel_pstate/no_turbo 2>/dev/null)
[ -n "$turbo" ] && turbo="no_turbo=$turbo" || turbo="turbo state unknown"
# The package temperature, from lm-sensors when it is installed. A benchmark
# that runs after a fifteen-minute build on the same box is measuring the
# thermal state of the CPU as much as the code.
package_temp() { sensors 2>/dev/null | grep -E '^(Package id 0|Tctl|Tdie)' | head -n 1 | sed -n 's/.*: *+\([0-9.]*\)°C.*/\1/p'; }
temp_start=$(package_temp)
tandem_sha=$(git -C "$root" rev-parse HEAD 2>/dev/null)
if [ -z "$tandem_sha" ]; then
    tandem_sha=unknown
elif git -C "$root" status --porcelain --untracked-files=no 2>/dev/null | grep -q .; then
    tandem_sha=$tandem_sha"-dirty"
else
    tandem_sha=$tandem_sha"-clean"
fi
load_start=$(awk '{print $1}' /proc/loadavg)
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

# The quadratic Levenshtein cases already run about a second each, so three
# repetitions are enough to see the spread; the rest get the full count.
reps_for() {
    case $1 in
        levenshtein-matrix|levenshtein-rows) echo 3 ;;
        *) echo "" ;;
    esac
}

workloads="levenshtein-matrix levenshtein-rows levenshtein-batch nbody bintree collection string-parts map-set"

parse_elapsed() { sed -n 's/^elapsed: \([0-9][0-9.]*\) ms$/\1/p' | tail -n 1; }
parse_result()  { grep -v '^elapsed:' ; }

run_bin() { # run_bin <binary> <args...> : prints stdout, fails on nonzero exit
    timeout "$timeout_s" "$@"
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

echo "name,size,lang,cold_ms,min_ms,median_ms,mean_ms,reps,load_before,load_after,run" >"$csv"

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
        work_reps=$(reps_for "$name")
        reps=${work_reps:-$default_reps}
        args=""
        [ "$spec" = "default" ] || args=$spec

        results_tdm="" results_c="" results_py=""
        line_tdm="" line_c="" line_py=""
        results_cpush="" line_cpush=""

        langs="tdm c py"
        [ -f "$here/$name-push.c" ] && langs="tdm c cpush py"
        for lang in $langs; do
            case $lang in
                tdm)   label_lang=tandem ;;
                c)     label_lang=c ;;
                cpush) label_lang=c-push ;;
                py)    label_lang=python ;;
            esac
            case $label_lang in
                tandem) bin=$work/$name-tdm ;;
                c)      bin=$work/$name-c ;;
                c-push) bin=$work/$name-cpush ;;
                python) bin="$py $here/$name.py" ;;
            esac

            load_before=$(awk '{print $1}' /proc/loadavg)
            # cold: the first run of this binary in this session
            if [ "$label_lang" = python ]; then
                out=$(run_bin $bin $args 2>"$work/err")
            else
                out=$(run_bin "$bin" $args 2>"$work/err")
            fi
            rc=$?
            if [ $rc -ne 0 ]; then
                echo "$name $spec $label_lang: run failed (exit $rc)" >&2
                sed -n '1,5p' "$work/err" >&2
                bad=1
                continue
            fi
            cold=$(printf '%s\n' "$out" | parse_elapsed)
            line=$(printf '%s\n' "$out" | parse_result)

            # warm: one discarded run, then $reps measured
            if [ "$label_lang" = python ]; then
                run_bin $bin $args >/dev/null 2>&1
            else
                run_bin "$bin" $args >/dev/null 2>&1
            fi
            : >"$work/rep"
            for _ in $(seq "$reps"); do
                if [ "$label_lang" = python ]; then
                    v=$(run_bin $bin $args 2>/dev/null | parse_elapsed)
                else
                    v=$(run_bin "$bin" $args 2>/dev/null | parse_elapsed)
                fi
                [ -n "$v" ] && printf '%s\n' "$v" >>"$work/rep"
            done
            sort -n "$work/rep" -o "$work/rep-sorted"
            min=$(head -n 1 "$work/rep-sorted")
            mean=$(awk '{s+=$1} END {if (NR) printf "%.3f", s/NR}' "$work/rep")
            median=$(awk '{a[NR]=$1} END {if (NR) printf "%.3f", (NR % 2) ? a[(NR+1)/2] : (a[NR/2]+a[NR/2+1])/2}' "$work/rep-sorted")
            load_after=$(awk '{print $1}' /proc/loadavg)
            printf '%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n' "$name" "$label" \
                "$label_lang" "$cold" "$min" "$median" "$mean" "$reps" \
                "$load_before" "$load_after" "$stamp" >>"$csv"

            case $label_lang in
                tandem) results_tdm=$min line_tdm=$line ;;
                c) results_c=$min line_c=$line ;;
                c-push) results_cpush=$min line_cpush=$line ;;
                python) results_py=$min line_py=$line ;;
            esac
        done
        IFS='|'

        if [ -n "${line_cpush:-}" ] && [ "$line_cpush" != "$line_tdm" ]; then
            echo "$name $spec: c-push result line differs from tandem" >&2
            printf '  tandem: %s\n  c-push: %s\n' "$line_tdm" "$line_cpush" >&2
            bad=1
        fi
        if [ "$line_tdm" != "$line_c" ] || [ "$line_c" != "$line_py" ]; then
            echo "$name $spec: result lines differ" >&2
            printf '  tandem: %s\n  c:      %s\n  python: %s\n' "$line_tdm" "$line_c" "$line_py" >&2
            bad=1
        fi
        printf '%-22s %-10s %s\n' "$name" "$label" "$line_c"
    done
    IFS=$old_ifs
done

# Markdown table from the CSV
temp_end=$(package_temp)
md=$results/$stamp.md
{
    echo "# Benchmarks: tandem vs C (-O2) vs Python 3"
    echo
    echo "Run $stamp. At end: load $(awk '{print $1}' /proc/loadavg), ${governor:-unknown governor}, $turbo${temp_end:+, package ${temp_end}C}."
    echo
    echo "$toolchain"
    echo
    echo "Paste this line with the table. A row without a compiler version is not a row."
    echo "| workload | size | tandem ms | C ms | C push ms | Python ms | tandem/C | tandem/C push | tandem/Python | C/Python |"
    echo "|---|---|---|---|---|---|---|---|---|---|"
    awk -F, '
         function ratio(a, b) { if (a == "" || b == "" || b + 0 == 0) return "-"; return sprintf("%.2fx", a / b) }
         function num(v) {
             if (v == "") return "-";
             if (v + 0 >= 1000) return sprintf("%.2f s", v / 1000);
             if (v + 0 < 1) return sprintf("%.3f", v);
             return sprintf("%.1f", v);
         }
         NR > 1 {
             key = $1 SUBSEP $2;
             if ($3 == "tandem") t[key] = $5;
             else if ($3 == "c") c[key] = $5;
             else if ($3 == "c-push") cp[key] = $5;
             else if ($3 == "python") p[key] = $5;
             order[key] = $1 "|" $2;
         }
         END {
             for (k in order) {
                 split(order[k], f, "|");
                 printf "| %s | %s | %s | %s | %s | %s | %s | %s | %s | %s |\n", f[1], f[2],
                     num(t[k]), num(c[k]), num(cp[k]), num(p[k]), ratio(t[k], c[k]),
                     ratio(t[k], cp[k]), ratio(t[k], p[k]), ratio(c[k], p[k]);
             }
         }' "$csv"
} >"$md"

echo
sed -n '5,$p' "$md"
echo
echo "wrote $csv and $md"
[ "$bad" = 0 ] || exit 1
