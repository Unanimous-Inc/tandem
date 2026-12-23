#!/usr/bin/env bash
# Wait for a quiet box, then take the reading.
#
#   ./run-quiet.sh micro|io|perf|all
#
# The crew rule for this box is that a reading taken while the load average is
# above 6 is not a reading. This waits for the 1-minute load to sit under 6,
# then runs the rows under /tmp/capy-heavy.lock like run.sh does, and appends to
# results/raw.jsonl. Waits up to six hours; prints what it saw while waiting.

set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
mode=${1:-micro}
deadline=$(( $(date +%s) + 6 * 3600 ))

while :; do
    load=$(cut -d' ' -f1 /proc/loadavg)
    if awk -v l="$load" 'BEGIN { exit !(l < 6.0) }'; then
        break
    fi
    if [ "$(date +%s)" -ge "$deadline" ]; then
        echo "run-quiet: still load $load after six hours, giving up" >&2
        exit 3
    fi
    echo "$(date +%H:%M:%S) load $load, waiting" >&2
    sleep 60
done

echo "$(date +%H:%M:%S) load $load, starting $mode" >&2
exec "$here/run.sh" "$mode"
