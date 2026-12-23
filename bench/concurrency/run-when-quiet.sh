#!/usr/bin/env bash
# The whole set, one quiet window at a time: each stage waits for the 1-minute
# load to sit under 6 before it takes its reading, and results/raw.jsonl is
# appended, so a stage that is interrupted resumes where it stopped.
#
#   setsid ./run-when-quiet.sh > /tmp/conc-quiet.log 2>&1 &
#
# Runs on the device by itself; nothing here needs a terminal.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
cd "$here"
REPS=${REPS:-10} IO_REPS=${IO_REPS:-5} PERF_REPS=${PERF_REPS:-3} ./run-quiet.sh micro
REPS=${REPS:-10} IO_REPS=${IO_REPS:-5} PERF_REPS=${PERF_REPS:-3} ./run-quiet.sh io
REPS=${REPS:-10} IO_REPS=${IO_REPS:-5} PERF_REPS=${PERF_REPS:-3} ./run-quiet.sh perf
python3 run.py report
echo "run-when-quiet: done at $(date -u +%H:%M:%SZ)"
