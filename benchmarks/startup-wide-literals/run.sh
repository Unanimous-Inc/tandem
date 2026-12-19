#!/usr/bin/env bash
# Builds the three start-up programs and measures each: retired instructions for
# the whole run (start-up plus one println) and wall time, three reps, with the
# one-minute load printed beside every number.
#
#   TANDEM=./bin/tandem ./run.sh [entries]
#
# The number that matters is (wide - ascii) / baseline: the share of a start-up
# that allocating the wide literals adds over carrying the same table as const
# data. A table nothing reads is the worst case for the allocation and the best
# case for the control.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
TANDEM=${TANDEM:-$root/bin/tandem}
IC=${IC:-/tmp/icount}
ENTRIES=${1:-1000}
reps=${REPS:-3}
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT

printf 'entries %s   load %s   tree %s   compiler %s\n' "$ENTRIES" \
  "$(cut -d' ' -f1 /proc/loadavg)" "$(git -C "$root" rev-parse --short HEAD)" \
  "$($TANDEM --version 2>/dev/null || echo unknown)"

python3 "$here/gen.py" "$out" "$ENTRIES" >/dev/null
for name in baseline ascii wide; do
  "$TANDEM" build "$out/$name.tdm" -o "$out/$name" >/dev/null
done

for rep in $(seq 1 "$reps"); do
  printf -- '--- rep %s (load %s)\n' "$rep" "$(cut -d' ' -f1 /proc/loadavg)"
  for name in baseline ascii wide; do
    count=$("$IC" "$out/$name" | tail -1)
    ms=$( { TIMEFORMAT='%R'; time "$out/$name" >/dev/null; } 2>&1 | tail -1 )
    printf '%-9s %-34s wall %ss\n' "$name" "$count" "$ms"
  done
done
