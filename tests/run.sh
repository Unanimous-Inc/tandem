#!/usr/bin/env bash
# Test suite for the native compiler. **This file is the one implementation of
# the case contract:** what a directive means, and how a result is decided, lives
# here because this is what CI runs. `tandem test` is a caller of it (see
# compiler/testrun.c), so the two entry points cannot answer differently; when
# it had a second implementation of its own they disagreed about anchoring and
# line matching, and 56 cases failed locally that CI called green.
#
#   ./tests/run.sh              every case
#   ./tests/run.sh FILE...      selected cases
#
# Each case in tests/cases is compiled to a binary and run. A case passes when
# the program succeeds, or fails with the expected message, whether the
# compiler or the runtime reports it. Directives are comment lines at the top
# of a case:
#
#   //! expect: <regex>    the program must fail and stderr must match
#   //! stdout: <regex>    stdout must match
#   //! env: NAME=value    extra environment for the program; $ROOT expands
#                         to the repository root
#   //! stdin: text        feed the program these bytes on stdin; \n and \t
#                         escapes are interpreted
#   //! timeout: <secs>    watchdog limit for this case; it is slow by design
#
# With no directive the program must compile and exit with status 0.
#
# Every case program runs in its own session under a watchdog
# (TANDEM_TEST_TIMEOUT, 60 s by default) and is killed by process *group*, never
# by pid: a case that forks leaves grandchildren, and a case that hangs would
# otherwise outlive the run as an orphan -- which is what happened on a shared
# host where two of these binaries spun at half a core each for hours. The
# runner's exit trap kills any group still alive, so a killed runner cleans up
# too. A hanging case is therefore a timeout: exit status 124 and a FAIL line,
# not a suite that never finishes.
CASE_TIMEOUT=${TANDEM_TEST_TIMEOUT:-60}
CASE_GROUPS=()

# TANDEM_TEST_TIMINGS=1 adds one `<case>,<milliseconds>` line per case after the
# summary, which is what a caller needs to order the suite by cost: shards that
# take the same wall clock. Unset, the runner writes and prints exactly what it
# wrote and printed before this existed, because other scripts read this output.
timings=${TANDEM_TEST_TIMINGS:-}

# Milliseconds for the timing lines. GNU date answers nanoseconds; BSD date has
# no %N and returns a literal, so a non-numeric answer falls back to whole
# seconds rather than printing something that looks like a duration and is not.
now_ms() {
    local t
    t=$(date +%s%N 2>/dev/null)
    case $t in
        ''|*[!0-9]*) printf '%s000' "$(date +%s)" ;;
        *) printf '%s' "$((t / 1000000))" ;;
    esac
}

cleanup_groups() {
    local pg
    for pg in ${CASE_GROUPS[@]+"${CASE_GROUPS[@]}"}; do
        kill -TERM -- "-$pg" 2>/dev/null
    done
}
trap cleanup_groups EXIT
trap 'cleanup_groups; exit 130' INT
trap 'cleanup_groups; exit 143' TERM HUP

# Runs a case's binary from the repository root (so relative paths in a case
# resolve) with the environment its directive asks for. Each run is its own
# session (`setsid`), so the pid it is started with is also the process group to
# kill on the way out, and `timeout --foreground` bounds it: --foreground keeps
# the child in that group rather than a group of its own, which is what makes a
# forked grandchild die with the case.
#
# The wrapper runs as the session leader with the runner's pid as $1 and watches
# it: when the runner goes away -- including by SIGKILL, which leaves no trap to
# run -- it kills its own group. That is the leak this closes: the parent died,
# nothing cleaned up, and the case's program kept spinning for hours.
PROG_WRAPPER='
runner=$1; shift
( while kill -0 "$runner" 2>/dev/null; do sleep 1; done; kill -TERM -- -$$ 2>/dev/null ) &
exec "$@"
'

run_prog() {
    local prog=$1 out=$2 err=$3 pg rc limit=${case_limit:-$CASE_TIMEOUT}
    local input=${PROG_STDIN:-/dev/null}
    if [ -n "${PROG_ENVS:-}" ]; then
        ( cd "$root" && exec setsid bash -c "$PROG_WRAPPER" _ "$$" \
            timeout --foreground --kill-after=2 -s TERM "$limit" \
            env $PROG_ENVS "$prog" ) >"$out" 2>"$err" <"$input" &
    else
        ( cd "$root" && exec setsid bash -c "$PROG_WRAPPER" _ "$$" \
            timeout --foreground --kill-after=2 -s TERM "$limit" "$prog" ) >"$out" 2>"$err" <"$input" &
    fi
    pg=$!
    CASE_GROUPS+=("$pg")
    wait "$pg"
    rc=$?
    kill -TERM -- "-$pg" 2>/dev/null
    local keep=() g
    for g in ${CASE_GROUPS[@]+"${CASE_GROUPS[@]}"}; do
        [ "$g" = "$pg" ] || keep+=("$g")
    done
    CASE_GROUPS=(${keep[@]+"${keep[@]}"})
    return "$rc"
}

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "tests: build the compiler first (make)" >&2
    exit 2
fi

run_case() {
    local file=$1 name work expect want_stdout want_timeout status detail built rc started
    name=$(basename "$file" .tdm)
    started=$(now_ms)
    work=$(mktemp -d)
    expect=$(sed -n 's|^//! expect: ||p' "$file" | head -n 1)
    want_stdout=$(sed -n 's|^//! stdout: ||p' "$file" | head -n 1)
    # A case that is legitimately slow from a cold cache says so; everything else
    # gets the hang detector.
    want_timeout=$(sed -n 's|^//! timeout: ||p' "$file" | head -n 1)
    case_limit=${want_timeout:-$CASE_TIMEOUT}
    PROG_ENVS=$(sed -n 's|^//! env: ||p' "$file" | head -n 1)
    PROG_ENVS=${PROG_ENVS//\$ROOT/$root}
    want_stdin=$(sed -n 's|^//! stdin: ||p' "$file" | head -n 1)
    if [ -n "$want_stdin" ]; then
        printf '%b' "$want_stdin" >"$work/stdin"
        PROG_STDIN="$work/stdin"
    else
        PROG_STDIN=""
    fi
    status=ok
    detail=""
    # The same environment reaches the compiler as reaches the program: a
    # module loader reads variables like LOKI_PREFIX while it compiles.
    if env $PROG_ENVS "$tandem" build "$file" -o "$work/prog" -O1 >"$work/build.out" 2>"$work/build.err"; then
        built=1
    else
        built=0
    fi

    if [ -n "$expect" ]; then
        if [ "$built" = 1 ]; then
            if run_prog "$work/prog" "$work/out" "$work/err"; then
                status=fail
                detail="expected an error, but the program ran"
            elif grep -Eq -- "$expect" "$work/err"; then
                :
            else
                status=fail
                detail="unexpected message: $(tr '\n' ' ' <"$work/err")"
            fi
        elif grep -Eq -- "$expect" "$work/build.err"; then
            :
        else
            status=fail
            detail="unexpected message: $(tr '\n' ' ' <"$work/build.err")"
        fi
    elif [ "$built" = 0 ]; then
        status=fail
        detail="compile error: $(tr '\n' ' ' <"$work/build.err")"
    else
        if run_prog "$work/prog" "$work/out" "$work/err"; then
            rc=0
        else
            rc=$?
        fi
        if [ "$rc" != 0 ]; then
            status=fail
            detail="exit status $rc: $(tr '\n' ' ' <"$work/err")"
        elif [ -n "$want_stdout" ] && ! grep -Eq -- "$want_stdout" "$work/out"; then
            status=fail
            detail="stdout did not match /$want_stdout/: $(tr '\n' ' ' <"$work/out")"
        fi
    fi
    rm -rf "$work"
    printf '%s\t%s\t%s\n' "$status" "$name" "$detail" >"$RESULTS/$name"
    # A separate file, so the result record keeps its three fields whether or
    # not this knob is on and the parent's `cut -f3-` still reads the detail.
    # A dot-file, so the loop that reads results by glob does not mistake it for
    # one: a timing line has no status field and would print as a FAIL.
    [ -z "$timings" ] || printf '%s,%s\n' "$name" "$(( $(now_ms) - started ))" >"$RESULTS/.$name.ms"
}

if [ "${1:-}" = "--one" ]; then
    if [ -z "${RESULTS:-}" ]; then
        # No parent to file a result with, so this prints its own line and exits
        # with its own status.
        RESULTS=$(mktemp -d)
        trap 'rm -rf "$RESULTS"; cleanup_groups' EXIT
        run_case "$2"
        result=$RESULTS/*
        printf '%s\n' "$(cat $result)"
        [ "$(cut -f1 $result)" = ok ]
        exit
    fi
    run_case "$2"
    exit 0
fi

export RESULTS
RESULTS=$(mktemp -d)
trap 'rm -rf "$RESULTS"; cleanup_groups' EXIT

if [ $# -gt 0 ]; then
    files=("$@")
else
    files=("$here"/cases/*.tdm)
fi

# Eight compiles at once on a four-core box is why a local suite looks like a
# load spike, and it makes every case slower than it needs to be. When another
# project's CI is on this machine, one case at a time is the only polite number.
jobs=${TANDEM_TEST_JOBS:-8}
if [ -e /tmp/capy-ci-active ] && [ "$jobs" -gt 1 ]; then
    jobs=1
    printf 'tests: /tmp/capy-ci-active is present, so one case at a time\n'
fi

printf '%s\n' "${files[@]}" |
    xargs -P "$jobs" -I{} "$0" --one {}

pass=0
fail=0
for result in "$RESULTS"/*; do
    [ -e "$result" ] || continue
    status=$(cut -f1 "$result")
    name=$(cut -f2 "$result")
    detail=$(cut -f3- "$result")
    if [ "$status" = ok ]; then
        pass=$((pass + 1))
        printf 'ok    %s\n' "$name"
    else
        fail=$((fail + 1))
        printf 'FAIL  %s\n        %s\n' "$name" "$detail"
    fi
done
printf '\n%d/%d passed\n' "$pass" "$((pass + fail))"

# The cost of each case as this run saw it: compile plus run, wall clock, while
# the runner was itself running `$jobs` cases at once. `sort -t, -k2 -n` orders
# it; nothing else in the output matches `^[^ ]+,[0-9]+$`.
if [ -n "$timings" ]; then
    for timing in "$RESULTS"/.*.ms; do
        [ -e "$timing" ] || continue
        cat "$timing"
    done
fi
[ "$fail" = 0 ]
