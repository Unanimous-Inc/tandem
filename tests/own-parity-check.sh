#!/usr/bin/env bash
# Guard the own-backend parity ledger (docs/own-parity.md).
#
#   ./tests/own-parity-check.sh
#   ./tests/own-parity-check.sh --ledger FILE
#   ./tests/own-parity-check.sh --tally FILE
#
# The ledger is the v5 own-backend bar: every suite tests/own-suite.sh knows
# needs a row, with the LLVM status, the own-backend status and the counts at
# the named commit. This check fails when:
#
# - the suite table is missing a suite the runner knows, or names a suite the
#   runner does not know;
# - a suite row's status or count is not one of the forms the ledger uses;
# - a PASS suite row is not ticked green, or a FAIL row claims green;
# - the ledger does not name the full commit its counts were recorded at, or
#   that commit is not in this tree's history (in a shallow clone whose history
#   stops before that commit, the check accepts the sha's shape and says so);
# - --tally FILE is given and a row's result, passed or failed count differs
#   from that run's tally (the file tests/own-suite.sh writes with --out).
#
# A ledger check needs no compiler build: it reads the ledger and the runner's
# own suite list, so it runs in tests/tooling.sh before the suite.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
ledger=$root/docs/own-parity.md
tally=""

while [ $# -gt 0 ]; do
    case "$1" in
        --ledger)
            [ $# -ge 2 ] || { echo "own-parity-check: --ledger needs a path" >&2; exit 2; }
            ledger=$2
            shift 2
            ;;
        --ledger=*)
            ledger=${1#--ledger=}
            shift
            ;;
        --tally)
            [ $# -ge 2 ] || { echo "own-parity-check: --tally needs a path" >&2; exit 2; }
            tally=$2
            shift 2
            ;;
        --tally=*)
            tally=${1#--tally=}
            shift
            ;;
        -h | --help)
            sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "own-parity-check: unknown option $1" >&2
            exit 2
            ;;
    esac
done

if [ ! -f "$ledger" ]; then
    echo "own-parity-check: no ledger at $ledger" >&2
    exit 1
fi
if [ -n "$tally" ] && [ ! -f "$tally" ]; then
    echo "own-parity-check: no tally at $tally" >&2
    exit 1
fi

fail=0
err() {
    fail=1
    printf 'own-parity-check: %s\n' "$1" >&2
}

work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT

# The suite names the runner owns, one per line, in the `.sh` form the tally
# and the ledger use.
"$here/own-suite.sh" --list | sed 's/$/.sh/' > "$work/known"
known=$(sed '/^[[:space:]]*$/d' "$work/known")

# A ledger suite row is `| suite.sh | LLVM | own | passed | failed | state |`.
rows_of() {
    awk -F'|' '
        function trim(s) { gsub(/^[ \t\r]+|[ \t\r]+$/, "", s); return s }
        /^\|/ {
            name = trim($2)
            if (name ~ /^[a-z0-9-]+\.sh$/) {
                printf "%s\t%s\t%s\t%s\t%s\t%s\n", name, trim($3), trim($4), trim($5), trim($6), trim($7)
            }
        }
    ' "$1"
}
rows_of "$ledger" > "$work/ledger-rows"

# Every suite the runner knows must have a row, and no row may name a suite
# the runner does not know. `sort -u` catches a suite listed twice.
cut -f1 "$work/ledger-rows" | sort > "$work/listed"
missing=$(comm -23 <(printf '%s\n' "$known" | sort) "$work/listed")
unknown=$(comm -13 <(printf '%s\n' "$known" | sort) "$work/listed")
if [ -n "$missing" ]; then
    err "suite(s) tests/own-suite.sh knows without a ledger row: $(printf '%s' "$missing" | tr '\n' ' ')"
fi
if [ -n "$unknown" ]; then
    err "ledger suite row(s) tests/own-suite.sh does not know: $(printf '%s' "$unknown" | tr '\n' ' ')"
fi
dups=$(cut -f1 "$work/ledger-rows" | sort | uniq -d | tr '\n' ' ')
if [ -n "$dups" ]; then
    err "suite row(s) listed more than once: $dups"
fi

# Shape of every row: statuses PASS/FAIL, whole-number counts, state green/open
# and consistent with the own-backend status.
bad_rows=$(awk -F'\t' '
    $2 != "PASS" && $2 != "FAIL" { print $1 ": LLVM status is \"" $2 "\""; next }
    $3 != "PASS" && $3 != "FAIL" { print $1 ": own status is \"" $3 "\""; next }
    $4 !~ /^[0-9]+$/ { print $1 ": passed is not a number: \"" $4 "\""; next }
    $5 !~ /^[0-9]+$/ { print $1 ": failed is not a number: \"" $5 "\""; next }
    $6 != "green" && $6 != "open" { print $1 ": state is \"" $6 "\""; next }
    $3 == "PASS" && $6 != "green" { print $1 ": own PASS is not ticked green"; next }
    $3 == "FAIL" && $6 == "green" { print $1 ": own FAIL is ticked green" }
' "$work/ledger-rows")
if [ -n "$bad_rows" ]; then
    err "malformed ledger row(s): $(printf '%s' "$bad_rows" | tr '\n' '; ')"
fi

# The capability table has the same PASS/green consistency rule and a cases
# column that is either a passed/total pair or a dash. A ledger with no
# capability rows is not a ledger.
awk -F'|' '
    function trim(s) { gsub(/^[ \t\r]+|[ \t\r]+$/, "", s); return s }
    /^## / { in_cap = ($0 ~ /^## Capabilities/); next }
    in_cap && /^\|/ {
        name = trim($2)
        if (name == "" || name == "capability") next
        if (name ~ /^-+$/ || name ~ /:-/) next
        printf "%s\t%s\t%s\t%s\t%s\n", name, trim($3), trim($4), trim($5), trim($6)
    }
' "$ledger" > "$work/cap-rows"
if [ ! -s "$work/cap-rows" ]; then
    err "the ledger has no capability rows under its Capabilities heading"
fi
bad_caps=$(awk -F'\t' '
    $2 != "PASS" && $2 != "FAIL" { print $1 ": LLVM status is \"" $2 "\""; next }
    $3 != "PASS" && $3 != "FAIL" { print $1 ": own status is \"" $3 "\""; next }
    $4 !~ /^([0-9]+\/[0-9]+|—|-)$/ { print $1 ": cases is \"" $4 "\""; next }
    $5 != "green" && $5 != "open" { print $1 ": state is \"" $5 "\""; next }
    $3 == "PASS" && $5 != "green" { print $1 ": own PASS is not ticked green"; next }
    $3 == "FAIL" && $5 == "green" { print $1 ": own FAIL is ticked green" }
' "$work/cap-rows")
if [ -n "$bad_caps" ]; then
    err "malformed capability row(s): $(printf '%s' "$bad_caps" | tr '\n' '; ')"
fi

# The counts belong to a named commit. A short hash is refused: it can collide
# or be misread, and the point is to be able to re-read that exact tree.
commit=$(awk -F'`' '/^Counts recorded at commit / { print $2; exit }' "$ledger")
commit_note=""
if ! printf '%s' "$commit" | grep -qE '^[0-9a-f]{40,64}$'; then
    err "the ledger does not name the commit its counts were recorded at (a line: Counts recorded at commit \`<full sha>\`)"
elif printf '%s' "$commit" | grep -qE '^0+$'; then
    err "the recorded commit $commit is not in this tree's history"
elif ! git -C "$root" cat-file -e "$commit^{commit}" 2>/dev/null; then
    if [ "$(git -C "$root" rev-parse --is-shallow-repository 2>/dev/null)" = "true" ]; then
        commit_note=" (commit object absent in this shallow clone; sha shape checked only)"
    else
        err "the recorded commit $commit is not in this tree's history"
    fi
fi

# With a tally from a real run, the counts in the table must be exactly that
# run's numbers. The tally row is `| suite.sh | result | passed | failed |`.
if [ -n "$tally" ]; then
    awk -F'|' '
        function trim(s) { gsub(/^[ \t\r]+|[ \t\r]+$/, "", s); return s }
        /^\|/ {
            name = trim($2)
            if (name ~ /^[a-z0-9-]+\.sh$/) {
                printf "%s\t%s\t%s\t%s\n", name, trim($3), trim($4), trim($5)
            }
        }
    ' "$tally" > "$work/tally-rows"
    diffs=$(awk -F'\t' '
        NR == FNR {
            lown[$1] = $3; lpass[$1] = $4; lfail[$1] = $5
            next
        }
        {
            seen[$1] = 1
            if (!($1 in lown)) { print $1 ": in the tally but not in the ledger"; next }
            if ($2 != lown[$1] || $3 != lpass[$1] || $4 != lfail[$1]) {
                printf "%s: ledger %s %s/%s, tally %s %s/%s\n", $1, lown[$1], lpass[$1], lfail[$1], $2, $3, $4
            }
        }
        END {
            for (n in lown) if (!seen[n]) print n ": in the ledger but not in the tally"
        }
        ' <(cat "$work/ledger-rows") "$work/tally-rows")
    if [ -n "$diffs" ]; then
        err "ledger counts do not match the tally $(basename "$tally"): $(printf '%s' "$diffs" | tr '\n' '; ')"
    fi
fi

if [ "$fail" != 0 ]; then
    exit 1
fi
short=$(printf '%s' "$commit" | cut -c1-8)
count=$(printf '%s\n' "$known" | grep -c .)
printf 'own-parity-check: %s suites listed; counts recorded at %s%s\n' "$count" "$short" "$commit_note"
exit 0
