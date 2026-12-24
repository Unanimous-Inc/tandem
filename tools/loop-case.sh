#!/usr/bin/env bash
# Run one case binary repeatedly to shake out an intermittent fault.
#
#   tools/loop-case.sh FILE [COUNT] [JOBS]
#
# Builds FILE at -O1 -g with bin/tandem into a temporary directory, then runs
# it COUNT times (default 50), JOBS at a time (default 1). Every non-zero exit
# is reported with its stderr tail; if a run leaves a core file the temporary
# directory is kept and its path printed for `gdb <binary> <core>`. Nothing in
# the repository is modified.
set -u

here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem
file=${1:?usage: tools/loop-case.sh FILE [COUNT] [JOBS]}
count=${2:-50}
jobs=${3:-1}

if [ ! -x "$tandem" ]; then
    echo "loop-case: build the compiler first (make)" >&2
    exit 2
fi
if [ ! -f "$file" ]; then
    echo "loop-case: no such case: $file" >&2
    exit 2
fi
case $jobs in
    ''|*[!0-9]*) echo "loop-case: JOBS must be a positive integer" >&2; exit 2 ;;
esac
case $count in
    ''|*[!0-9]*) echo "loop-case: COUNT must be a positive integer" >&2; exit 2 ;;
esac
[ "$jobs" -ge 1 ] || jobs=1
[ "$count" -ge 1 ] || count=1

tmp=$(mktemp -d)
keep=0
cleanup() { [ "$keep" = 1 ] || rm -rf "$tmp"; }
trap cleanup EXIT
prog=$tmp/prog
if ! "$tandem" build "$file" -o "$prog" -O1 -g; then
    echo "loop-case: build failed" >&2
    exit 1
fi

ulimit -c unlimited 2>/dev/null || true
cd "$tmp" || exit 1
fail=0
pass=0
for ((round = 0; round < count; round += jobs)); do
    pids=()
    for ((j = 0; j < jobs && round + j < count; j++)); do
        "$prog" >"$tmp/out.$j" 2>"$tmp/err.$j" &
        pids+=("$!:$j")
    done
    for entry in "${pids[@]}"; do
        pid=${entry%%:*}
        idx=${entry##*:}
        if wait "$pid"; then
            pass=$((pass + 1))
        else
            rc=$?
            fail=$((fail + 1))
            echo "loop-case: run failed with exit $rc (${pass} passed, ${fail} failed)"
            echo "--- stderr (run $((round + idx + 1))) ---"
            tail -n 20 "$tmp/err.$idx" 2>/dev/null || true
            if compgen -G 'core*' >/dev/null; then
                keep=1
                echo "--- core left in $tmp (binary: $prog) ---"
                ls -l core* 2>/dev/null | head -3
            fi
        fi
    done
done

echo "loop-case: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
