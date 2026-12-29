#!/usr/bin/env bash
# Build every program used by the cross-language benchmark.
#
#   flock -w 1800 /tmp/capy-heavy.lock ./benchmarks/cross-lang/build.sh
#
# The script does not take the lock itself, so it can be called from a lane
# that already holds it. It builds:
#   Tandem (LLVM path and --backend=own) for the four workloads
#   C with gcc -O2
#   Go with go build
#   Bun single executables with bun build --compile
# Node, Deno and `bun run` run the JavaScript sources directly and need no
# build. A build that fails (the own backend does not assemble nbody on this
# tree) is reported and does not stop the rest; bench.py skips the missing
# binary instead of guessing a number.
set -u
here=$(cd "$(dirname "$0")" && pwd)
bench=$(dirname "$here")
root=$(dirname "$bench")
tandem=${TANDEM:-$root/bin/tandem}
out=$here/build
mkdir -p "$out"
rm -f "$out"/hello-tandem-own "$out"/nbody-tandem-own "$out"/string-parts-tandem-own "$out"/collection-tandem-own

src_tdm() {
    case $1 in
        hello) echo "$here/hello.tdm" ;;
        *) echo "$bench/$1.tdm" ;;
    esac
}
src_c() {
    case $1 in
        hello) echo "$here/hello.c" ;;
        *) echo "$bench/$1.c" ;;
    esac
}

build_one() {
    name=$1
    shift
    if "$@" >"$out/$name.log" 2>&1; then
        echo "ok   $name"
    else
        echo "FAIL $name: $(tail -n 1 "$out/$name.log")"
        return 1
    fi
}

status=0
for name in hello nbody string-parts collection; do
    build_one "$name-tandem-llvm" "$tandem" build "$(src_tdm "$name")" -o "$out/$name-tandem-llvm" || status=1
    build_one "$name-tandem-own" "$tandem" build --backend=own "$(src_tdm "$name")" -o "$out/$name-tandem-own" || true
    build_one "$name-c" gcc -O2 "$(src_c "$name")" -o "$out/$name-c" -lm || status=1
    build_one "$name-go" go build -o "$out/$name-go" "$here/$name.go" || status=1
    if command -v bun >/dev/null 2>&1; then
        build_one "$name-bun" bun build --compile "$here/$name.js" --outfile "$out/$name-bun" || status=1
    fi
done
exit "$status"
