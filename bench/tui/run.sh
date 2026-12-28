#!/usr/bin/env bash
# Builds and runs the tui frame-timing harness.
#
#   ./bench/tui/run.sh [--frames N]
#
# The harness runs without a terminal: tui.present() returns the bytes it
# would have written, and the wall time is the frame the program actually
# spends (clear, draw calls, present).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$(dirname "$here")")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "bench/tui: build the compiler first (make)" >&2
    exit 2
fi

out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
"$tandem" build "$here/timing.tdm" -o "$out/timing"
"$out/timing" "$@"
