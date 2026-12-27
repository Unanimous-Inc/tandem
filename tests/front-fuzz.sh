#!/usr/bin/env bash
# Front-end fuzz pass: build a sanitized compiler (ASan + UBSan), then feed
# the lexer, parser and checker random bytes and mutations of valid programs.
# Every input must end in a normal diagnostic or exit 0; a sanitizer report,
# signal or timeout fails the run.
#
#   ./tests/front-fuzz.sh             500 rounds
#   TANDEM_FRONT_FUZZ_ROUNDS=5000 ./tests/front-fuzz.sh
#   TANDEM_FRONT_FUZZ_SEED=1 ./tests/front-fuzz.sh
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${TANDEM_CC:-}
if [ -z "$cc" ]; then
    if command -v clang >/dev/null 2>&1; then cc=clang; else cc=cc; fi
fi
if ! command -v "$cc" >/dev/null 2>&1; then
    echo "FAIL  front-fuzz: no compiler for the sanitized build ($cc)" >&2
    exit 2
fi
work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT
bin="$work/tandem-asan"
if ! "$cc" -O1 -g -std=c11 -fsanitize=address,undefined -fno-omit-frame-pointer \
    -DTANDEM_RUNTIME_DIR=\"$root/runtime\" \
    -o "$bin" "$root"/compiler/*.c -lm >"$work/build.log" 2>&1; then
    echo "FAIL  front-fuzz: the sanitized compiler did not build" >&2
    tail -20 "$work/build.log" >&2
    exit 1
fi
rounds=${TANDEM_FRONT_FUZZ_ROUNDS:-500}
seed=${TANDEM_FRONT_FUZZ_SEED:-12648430}
timeout_sec=${TANDEM_FRONT_FUZZ_TIMEOUT:-5}
if ! python3 "$here/fuzz/front_fuzz.py" --compiler "$bin" --rounds "$rounds" \
    --seed "$seed" --timeout "$timeout_sec" --fail-dir "$work/failures"; then
    echo "FAIL  front-fuzz" >&2
    exit 1
fi
echo "ok    front-fuzz ($rounds rounds, seed $seed)"
