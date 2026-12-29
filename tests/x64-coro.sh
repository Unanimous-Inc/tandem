#!/usr/bin/env bash
# Tests compiler/x64_coro.c on its own: lowering shape plus an assembled run
# where a generator yield and an async await switch stacks and resume.
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
cc="${CC:-cc}"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

"$cc" -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -I"$root/compiler" \
  "$root/tests/x64-coro-gen.c" "$root/compiler/x64_coro.c" -o "$tmp/gen"
"$tmp/gen" "$tmp/exec.s"

"$cc" -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter \
  "$root/tests/x64-coro-run.c" "$tmp/exec.s" -o "$tmp/run"
"$tmp/run"
