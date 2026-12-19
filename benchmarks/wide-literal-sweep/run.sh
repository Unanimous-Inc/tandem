#!/usr/bin/env bash
# Builds the three probes with this tree's compiler and counts retired
# instructions for each, printing the one-minute load average beside every
# number: the count does not move with load, but the tree and the box a number
# was taken on are part of the number.
#
#   IC=~/.capy/work/ii/icount TANDEM=./bin/tandem ./run.sh
#
# Subtract the bare figure from the other two and divide by (2000 * 512) for
# instructions per character.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
TANDEM=${TANDEM:-$root/bin/tandem}
IC=${IC:-/tmp/icount}
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT

load=$(cut -d' ' -f1 /proc/loadavg)
printf 'load %s   tree %s   compiler %s\n' "$load" \
  "$(git -C "$root" rev-parse --short HEAD)" "$($TANDEM --version 2>/dev/null || echo unknown)"

for name in bare literal allocated; do
  "$TANDEM" build "$here/$name.tdm" -o "$out/$name" >/dev/null
  line=$("$IC" "$out/$name" | tail -1)
  printf '%-10s %s\n' "$name" "$line"
done
