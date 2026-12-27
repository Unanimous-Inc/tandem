#!/usr/bin/env bash
# Runtime fuzz pass: malformed text and bytes into every throwing parser under
# a deterministic generator, optionally with the collector running on every
# allocation. The program is compiled once and exits non-zero if any input
# crashes the runtime.
#
#   ./tests/fuzz.sh                 default 200 rounds
#   TANDEM_FUZZ_ROUNDS=500 ./tests/fuzz.sh
#   TANDEM_FUZZ_GC_STRESS=1 ./tests/fuzz.sh
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=${TANDEM:-$root/bin/tandem}
if [ ! -x "$tandem" ]; then
    echo "tests/fuzz.sh: build the compiler first (make)" >&2
    exit 2
fi
work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT
if ! "$tandem" build "$here/fuzz/runtime-fuzz.tdm" -o "$work/fuzz" -O1 >"$work/build.out" 2>"$work/build.err"; then
    echo "FAIL  runtime-fuzz did not compile"
    cat "$work/build.err"
    exit 1
fi
envs="TANDEM_FUZZ_ROUNDS=${TANDEM_FUZZ_ROUNDS:-200}"
if [ "${TANDEM_FUZZ_GC_STRESS:-}" = "1" ]; then
    envs="$envs TANDEM_GC_STRESS=1"
fi
if env $envs timeout "${TANDEM_FUZZ_TIMEOUT:-120}" "$work/fuzz" >"$work/out" 2>"$work/err"; then
    out=$(cat "$work/out")
    if [ "$out" = "fuzz ok" ]; then
        echo "ok    runtime-fuzz ($envs)"
        exit 0
    fi
    echo "FAIL  runtime-fuzz: unexpected output '$out'"
    exit 1
fi
rc=$?
echo "FAIL  runtime-fuzz exited $rc"
tail -20 "$work/err"
exit 1
