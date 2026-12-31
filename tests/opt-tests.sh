#!/usr/bin/env bash
# Unit tests for the own-IR optimization pipeline (compiler/opt.h, opt.c):
# pass table, -O level mapping, canonical order, per-pass switching, the pass
# record and its trace, and the weak-hook path when no pass unit is linked in.
#
#   ./tests/opt-tests.sh             normal build
#   OPT_ASAN=1 ./tests/opt-tests.sh  AddressSanitizer + UBSan build
#
# When bin/tandem exists, the last check runs the driver on a core-tier program
# and asserts that `tandem ir` records the pipeline for the -O level.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

if [ "${OPT_ASAN:-0}" = 1 ]; then
    cflags="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer"
else
    cflags="-O2 -g"
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# shellcheck disable=SC2086
$cc $cflags -std=c11 -Wall -Wextra -Wno-unused-parameter -DWITH_HOOKS \
    -o "$tmp/opt_hooks_test" "$here/opt_test.c" "$root/compiler/opt.c" \
    "$root/compiler/ir.c" "$root/compiler/ir_verify.c" -lm || exit 1

# shellcheck disable=SC2086
$cc $cflags -std=c11 -Wall -Wextra -Wno-unused-parameter \
    -o "$tmp/opt_nohooks_test" "$here/opt_test.c" "$root/compiler/opt.c" \
    "$root/compiler/ir.c" -lm || exit 1

"$tmp/opt_hooks_test" || exit 1
"$tmp/opt_nohooks_test" || exit 1

tandem=$root/bin/tandem
if [ ! -x "$tandem" ]; then
    echo "opt-tests: bin/tandem not built; driver trace check skipped"
    exit 0
fi

work="$tmp/driver"
mkdir -p "$work"
cat > "$work/core.tdm" <<'TDM'
#![no_std]
fn main(): i64 {
  let sum = 0;
  for (let i = 0; i < 5; i++) sum += i;
  return sum;
}
TDM

if TANDEM_OPT_TRACE=1 "$tandem" ir -O0 "$work/core.tdm" > "$work/o0.ir" 2> "$work/o0.err" &&
    grep -q '^tandem: opt -O0: passes=none changed=none edits=0$' "$work/o0.err"; then
    echo "ok    driver records the -O0 pipeline (no passes run)"
else
    echo "FAIL  driver records the -O0 pipeline"
    sed 's/^/        /' "$work/o0.err"
    exit 1
fi

if TANDEM_OPT_TRACE=1 "$tandem" ir -O2 "$work/core.tdm" > "$work/o2.ir" 2> "$work/o2.err" &&
    grep -q '^tandem: opt -O2: pass promote ' "$work/o2.err" &&
    grep -q '^tandem: opt -O2: passes=' "$work/o2.err"; then
    echo "ok    driver records the -O2 pipeline (one line per pass plus a summary)"
else
    echo "FAIL  driver records the -O2 pipeline"
    sed 's/^/        /' "$work/o2.err"
    exit 1
fi

# A single-pass run names that pass alone.
if TANDEM_OPT_TRACE=1 TANDEM_OPT_PASSES=fold "$tandem" ir -O2 "$work/core.tdm" > "$work/one.ir" 2> "$work/one.err" &&
    grep -q '^tandem: opt -O2: pass fold ' "$work/one.err" &&
    grep -q '^tandem: opt -O2: pass promote skipped (disabled)$' "$work/one.err" &&
    grep -q '^tandem: opt -O2: pass dce skipped (disabled)$' "$work/one.err"; then
    echo "ok    TANDEM_OPT_PASSES narrows the run to one pass"
else
    echo "FAIL  TANDEM_OPT_PASSES narrows the run to one pass"
    sed 's/^/        /' "$work/one.err"
    exit 1
fi

# The own backend records the same pipeline when it builds a core program.
if TANDEM_BACKEND=own TANDEM_OPT_TRACE=1 "$tandem" build "$work/core.tdm" -O0 \
        -o "$work/core.bin" > "$work/build.out" 2> "$work/build.err" &&
    grep -q '^tandem: opt -O0: passes=none changed=none edits=0$' "$work/build.err" &&
    [ "$("$work/core.bin"; echo $?)" = "10" ]; then
    echo "ok    own backend build records the -O0 pipeline and runs the program"
else
    echo "FAIL  own backend build records the -O0 pipeline"
    sed 's/^/        /' "$work/build.err"
    exit 1
fi
