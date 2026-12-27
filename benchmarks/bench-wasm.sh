#!/usr/bin/env bash
# Runs four benchmark rows through the wasm32 target under node with the JSPI
# shim, the same rows reported in docs/benchmark-results.md. Each row is timed
# by the program itself (os.hrtime inside the timed region), repeated
# BENCH_WASM_RUNS times (default 5) and the median is printed. Node startup,
# compilation and the wasm JIT are outside the timed region; they are what the
# whole-process instruction count includes.
#
#   TANDEM_WASI_SYSROOT=~/.local/opt/wasi/wasi-sysroot-35.0+m \
#     benchmarks/bench-wasm.sh
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
tandem=${TANDEM_BIN:-$root/bin/tandem}
runs=${BENCH_WASM_RUNS:-5}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export TANDEM_WASI_SYSROOT=${TANDEM_WASI_SYSROOT:-$HOME/.local/opt/wasi/wasi-sysroot-35.0+m}
if [ -z "${TANDEM_WASI_RESOURCE_DIR:-}" ] && [ -d "$HOME/.local/opt/wasi/clang-res" ]; then
    export TANDEM_WASI_RESOURCE_DIR="$HOME/.local/opt/wasi/clang-res"
fi
printf 'node %s, shim %s, runs %s, compiler %s\n' \
    "$(node --version)" "$root/playground/wasi-shim.js" "$runs" "$("$tandem" --version 2>/dev/null | head -1)"
printf '%-20s %10s\n' workload 'median ms'
median() { sort -n | awk '{a[NR]=$1} END{if(NR) print (NR%2)?a[(NR+1)/2]:(a[NR/2]+a[NR/2+1])/2}'; }
run_row() {
    name=$1; shift
    src=$here/$name.tdm
    out=$tmp/$name.wasm
    if ! "$tandem" wasm "$src" -o "$out" >"$tmp/$name.build" 2>&1; then
        printf '%-20s build failed: %s\n' "$name" "$(tail -1 "$tmp/$name.build")"
        return
    fi
    times=$(for _ in $(seq "$runs"); do node "$root/playground/run-wasm.mjs" "$out" "$@" 2>&1 | sed -n 's/^elapsed: \([0-9.]*\) ms$/\1/p'; done)
    if [ -z "$times" ]; then
        printf '%-20s run failed\n' "$name"
        return
    fi
    printf '%-20s %10s\n' "$name $*" "$(printf '%s\n' "$times" | median)"
}
run_row nbody 200000
run_row bintree 14 2
run_row collection 1000000
run_row levenshtein-rows 2048
