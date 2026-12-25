#!/usr/bin/env bash
# Run the concurrency rows. Everything here compiles and measures, so the whole
# run holds /tmp/capy-heavy.lock: several tandem lanes share this box and a
# benchmark beside someone's build measures the box, not the runtime.
#
#   ./run.sh all      build both sides, then every row
#   ./run.sh micro    spawn, channels, timers, timers' cost, cancellation, block
#   ./run.sh io       echo and http servers at 100, 1000 and 10000 connections
#   ./run.sh perf     the per-operation rows again under perf stat
#   ./run.sh report   rebuild results/tables.md from results/raw.jsonl
#
# Repetitions: REPS (default 10) for the micro rows, IO_REPS (default 5) for the
# servers, PERF_REPS (default 3) for perf. Every number in results/raw.jsonl
# carries the load average it was taken under.

set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
mode=${1:-all}

exec flock -w 1800 /tmp/capy-heavy.lock -c "$here/run-inner.sh $mode"
