#!/usr/bin/env bash
# The whole suite against the own backend (docs/without-llvm.md, S3), and the
# tally: which suites pass, which fail, and the named reason for every failure.
#
#   ./tests/own-suite.sh                 every suite
#   ./tests/own-suite.sh run negative    only the named suites
#   ./tests/own-suite.sh --out FILE      also write the tally to FILE
#   ./tests/own-suite.sh --list          print the suite names
#
# Every suite runs with TANDEM_BACKEND=own. Before anything runs the switch is
# checked: a compiler that ignores TANDEM_BACKEND would run the LLVM backend and
# report it as the own one, so a compiler that does not refuse a bogus
# TANDEM_BACKEND is refused here with no tally at all.
#
# Failures are grouped by their detail line, so a run where every case fails
# for one missing piece reads as one reason and a count, not a thousand lines.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem
ALL_SUITES=(run negative differential cabi no-std gc-tests guard-tests docs)

suites=()
out=""
while [ $# -gt 0 ]; do
    case "$1" in
        --out)
            [ $# -ge 2 ] || { echo "own-suite: --out needs a path" >&2; exit 2; }
            out=$2
            shift 2
            ;;
        --out=*)
            out=${1#--out=}
            shift
            ;;
        --list)
            printf '%s\n' "${ALL_SUITES[@]}"
            exit 0
            ;;
        -h | --help)
            sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        -*)
            echo "own-suite: unknown option $1" >&2
            exit 2
            ;;
        *)
            suites+=("$1")
            shift
            ;;
    esac
done

known_suite() {
    local want=$1 s
    for s in "${ALL_SUITES[@]}"; do
        [ "$s" = "$want" ] && return 0
    done
    return 1
}

if [ ${#suites[@]} = 0 ]; then
    suites=("${ALL_SUITES[@]}")
fi
for s in "${suites[@]}"; do
    if ! known_suite "$s"; then
        printf 'own-suite: no suite named "%s" (known: %s)\n' "$s" "${ALL_SUITES[*]}" >&2
        exit 2
    fi
done

if [ ! -x "$tandem" ]; then
    echo "own-suite: build the compiler first (make)" >&2
    exit 2
fi

work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT

# The switch must be live: a compiler that ignores TANDEM_BACKEND would build
# this program with clang and every suite would pass for the wrong reason.
printf 'println("own-suite");\n' >"$work/probe.tdm"
if TANDEM_BACKEND=bogus "$tandem" build "$work/probe.tdm" -o "$work/probe" \
        >"$work/probe.log" 2>&1; then
    echo "own-suite: the compiler ignores TANDEM_BACKEND (a bogus backend built a program)" >&2
    exit 2
fi
if ! grep -q "unknown TANDEM_BACKEND" "$work/probe.log"; then
    echo "own-suite: TANDEM_BACKEND=bogus was not refused by name: $(tr '\n' ' ' <"$work/probe.log")" >&2
    exit 2
fi

# A compiler with no own code generator yet cannot measure the own backend:
# an expected-error case would pass on the refusal text and inflate the count.
if ! TANDEM_BACKEND=own "$tandem" build "$work/probe.tdm" -o "$work/own-probe" \
        >"$work/own-probe.log" 2>&1 &&
    grep -q "backend 'own' is not available" "$work/own-probe.log"; then
    echo "own-suite: the own backend is not in this compiler build; nothing to measure" >&2
    exit 1
fi

head=$(git -C "$root" rev-parse --short HEAD 2>/dev/null || echo unknown)
branch=$(git -C "$root" rev-parse --abbrev-ref HEAD 2>/dev/null || echo unknown)
stamp=$(date -u +%Y-%m-%dT%H:%M:%SZ)

tally=$work/tally.md
{
    printf '# Own-backend suite tally\n\n'
    printf 'Tree: `%s` (%s) · `TANDEM_BACKEND=own` · %s\n\n' "$head" "$branch" "$stamp"
    printf '| suite | result | passed | failed |\n'
    printf '| --- | --- | ---: | ---: |\n'
} >"$tally"
details=$work/details.md
: >"$details"

overall=0
for s in "${suites[@]}"; do
    log="$work/$s.log"
    start=$(date +%s)
    TANDEM_BACKEND=own \
    TANDEM_TEST_JOBS=${TANDEM_TEST_JOBS:-2} \
    TANDEM_NEG_JOBS=${TANDEM_NEG_JOBS:-2} \
        bash "$here/$s.sh" >"$log" 2>&1
    rc=$?
    secs=$(( $(date +%s) - start ))

    # Counts: the suite's own summary line when it prints one, else the ok/FAIL
    # lines. tests/run.sh and negative/differential print `P/T passed`; cabi,
    # no-std and docs print `P ok, F failed[, S skipped]`; gc-tests and
    # guard-tests print neither, so their lines are counted.
    counts=$(awk '
        /^[0-9]+\/[0-9]+ passed/ { split($1, a, "/"); ok = a[1] + 0; bad = a[2] - a[1]; seen = 1; next }
        /^[0-9]+ ok, [0-9]+ failed/ { ok = $1 + 0; bad = $3 + 0; seen = 1; next }
        /^[0-9]+ passed, [0-9]+ failed/ { ok = $1 + 0; bad = $3 + 0; seen = 1; next }
        /^ok    / { okline++ }
        /^FAIL  / { failline++ }
        END { if (seen) print ok, bad; else print okline + 0, failline + 0 }
    ' "$log")
    ok=${counts%% *}
    failed=${counts##* }

    # One FAIL record per failure: the name on the FAIL line and any indented
    # detail lines under it. guard-tests prints its reason on the FAIL line
    # itself, which arrives here as the name and an empty detail.
    : >"$work/fails.tsv"
    awk '
        function trim(s) { gsub(/^[ \t]+|[ \t]+$/, "", s); return s }
        function emit() {
            if (name != "") printf "%s\t%s\n", name, trim(detail)
            name = ""
            detail = ""
        }
        /^FAIL  / {
            emit()
            name = substr($0, 7)
            next
        }
        /^[ \t]+/ {
            if (name != "") detail = detail " " $0
            next
        }
        { emit() }
        END { emit() }
    ' "$log" >"$work/fails.tsv"

    if [ "$rc" = 0 ] && [ "$failed" = 0 ]; then
        result=PASS
    else
        result=FAIL
        overall=1
    fi
    printf '| %s.sh | %s | %s | %s |\n' "$s" "$result" "$ok" "$failed" >>"$tally"

    if [ "$result" = FAIL ]; then
        {
            printf '\n## %s.sh — %s (%ss, exit %s)\n\n' "$s" "$result" "$secs" "$rc"
        } >>"$details"
        if [ -s "$work/fails.tsv" ]; then
            {
                printf '%s failures; grouped by reason:\n\n' "$failed"
            } >>"$details"
            awk -F'\t' '
                {
                    reason = $2
                    if (reason == "") reason = $1
                    gsub(/[ \t]+/, " ", reason)
                    gsub(/^ | $/, "", reason)
                    # A compiler diagnostic starts with where it happened; that
                    # location is per case while the sentence is the reason, so
                    # drop it and failures of one kind group together.
                    gsub(/[^ ]*\.tdm:[0-9]+:[0-9]+: /, "", reason)
                    gsub(/[^ ]*\.tdm:[0-9]+: /, "", reason)
                    if (!(reason in count)) order[++n] = reason
                    count[reason]++
                    if (count[reason] <= 3)
                        ex[reason] = ex[reason] (ex[reason] ? ", " : "") $1
                }
                END {
                    for (i = 1; i <= n; i++) {
                        r = order[i]
                        printf "- %d × %s\n", count[r], r
                        printf "  - e.g. %s\n", ex[r]
                    }
                }
            ' "$work/fails.tsv" >>"$details"
        elif [ "$rc" != 0 ]; then
            {
                printf 'The suite exited %s with no FAIL line; last output:\n\n```\n' "$rc"
                tail -n 8 "$log"
                printf '```\n'
            } >>"$details"
        fi
    fi
done

cat "$details" >>"$tally"
cat "$tally"
if [ -n "$out" ]; then
    mkdir -p "$(dirname "$out")"
    cp "$tally" "$out"
fi
exit "$overall"
