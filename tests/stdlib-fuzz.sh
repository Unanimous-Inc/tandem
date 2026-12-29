#!/usr/bin/env bash
# Stdlib text-surface fuzz pass: build a sanitized compiler and runtime, then
# feed adversarial bytes to HTML escaping, URL decoding, router matching and
# cookie/session parsing. Every input must exit 0 without a sanitizer report.
#
#   ./tests/stdlib-fuzz.sh             500 rounds
#   TANDEM_STDLIB_FUZZ_ROUNDS=5000 ./tests/stdlib-fuzz.sh
#   TANDEM_CORPUS_FUZZ_ROUNDS=5000 ./tests/stdlib-fuzz.sh
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${TANDEM_CC:-}
if [ -z "$cc" ]; then
    if command -v clang >/dev/null 2>&1; then cc=clang; else cc=cc; fi
fi
if ! command -v "$cc" >/dev/null 2>&1; then
    echo "FAIL  stdlib-fuzz: no compiler for the sanitized build ($cc)" >&2
    exit 2
fi
work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT
bin="$work/tandem-asan"
if ! "$cc" -O1 -g -std=c11 -fsanitize=address,undefined -fno-omit-frame-pointer \
    -DTANDEM_RUNTIME_DIR=\"$root/runtime\" \
    -o "$bin" "$root"/compiler/*.c -lm >"$work/build.log" 2>&1; then
    echo "FAIL  stdlib-fuzz: the sanitized compiler did not build" >&2
    tail -20 "$work/build.log" >&2
    exit 1
fi
wrapper="$work/cc-sanitize"
cat > "$wrapper" <<EOF
#!/usr/bin/env bash
exec "$cc" -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer "\$@"
EOF
chmod +x "$wrapper"
driver="$work/stdlib-driver"
mkdir -p "$work/cache"
if ! XDG_CACHE_HOME="$work/cache" TANDEM_CC="$wrapper" \
    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
    "$bin" build "$here/fuzz/stdlib_fuzz_driver.tdm" -O1 -g -o "$driver" \
    >"$work/driver.log" 2>&1; then
    echo "FAIL  stdlib-fuzz: the sanitized driver did not build" >&2
    tail -30 "$work/driver.log" >&2
    exit 1
fi
rounds=${TANDEM_STDLIB_FUZZ_ROUNDS:-500}
seed=${TANDEM_STDLIB_FUZZ_SEED:-195936478}
timeout_sec=${TANDEM_STDLIB_FUZZ_TIMEOUT:-5}
if ! python3 "$here/fuzz/stdlib_fuzz.py" --driver "$driver" --rounds "$rounds" \
    --seed "$seed" --timeout "$timeout_sec" --fail-dir "$work/failures"; then
    echo "FAIL  stdlib-fuzz" >&2
    exit 1
fi
corpus_rounds=${TANDEM_CORPUS_FUZZ_ROUNDS:-500}
if ! python3 "$here/fuzz/corpus_fuzz.py" --compiler "$bin" \
    --corpus "$root/tests/cases" --rounds "$corpus_rounds" \
    --seed "$seed" --timeout "$timeout_sec" --fail-dir "$work/corpus-failures"; then
    echo "FAIL  corpus-fuzz" >&2
    exit 1
fi
echo "ok    stdlib-fuzz ($rounds rounds, seed $seed) + corpus-fuzz ($corpus_rounds rounds)"
