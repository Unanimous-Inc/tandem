#!/usr/bin/env bash
# Driver for tests/gc_stackmap_test.c and tests/x64_gc_test.c: the collector's
# precise stack map path and the compiler-side map emitter.
#
# The runtime is linked like tests/gc-tests.sh does (collector + objects, with
# --gc-sections), plus the emitter's own self-test.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
cc=${CC:-cc}

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

fail=0

# Compiler-side liveness and record emission.
# shellcheck disable=SC2086
$cc -O1 -std=c11 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
    -I "$root/compiler" -I "$root/runtime" -o "$tmp/x64_gc_test" \
    "$here/x64_gc_test.c" "$root/compiler/x64_gc.c" "$root/compiler/util.c" || exit 1
for case_name in live record; do
    if "$tmp/x64_gc_test" "$case_name" >"$tmp/out" 2>"$tmp/err"; then
        printf 'ok    x64_gc %s\n' "$case_name"
    else
        fail=$((fail + 1))
        printf 'FAIL  x64_gc %s\n        %s %s\n' "$case_name" \
            "$(tr '\n' ' ' <"$tmp/out")" "$(tr '\n' ' ' <"$tmp/err")"
    fi
done

# Runtime precise scan. A frame pointer is required for the rbp walk.
# shellcheck disable=SC2086
$cc -O0 -g -fno-omit-frame-pointer -std=c11 -Wall -Wextra \
    -Wno-unused-function -Wno-unused-parameter \
    -ffunction-sections -fdata-sections \
    -I "$root/runtime" -Wl,--gc-sections -o "$tmp/gc_stackmap_test" \
    "$here/gc_stackmap_test.c" "$root/runtime/core.c" "$root/runtime/objects.c" || exit 1

out_p=$("$tmp/gc_stackmap_test" precise 2>"$tmp/err") || {
    printf 'FAIL  precise run: %s\n' "$(tr '\n' ' ' <"$tmp/err")"; exit 1; }
out_c=$("$tmp/gc_stackmap_test" conservative 2>"$tmp/err") || {
    printf 'FAIL  conservative run: %s\n' "$(tr '\n' ' ' <"$tmp/err")"; exit 1; }

delta_of() { sed -n 's/.*delta=\([0-9-]*\).*/\1/p' <<<"$1"; }
dp=$(delta_of "$out_p")
dc=$(delta_of "$out_c")
printf 'precise: %s\nconservative: %s\n' "$out_p" "$out_c"
if [ -z "$dp" ] || [ -z "$dc" ]; then
    printf 'FAIL  could not read the live-byte deltas\n'
    fail=$((fail + 1))
elif [ "$dp" -lt 120 ] || [ "$dp" -gt 200 ]; then
    printf 'FAIL  precise delta %s: the live slot was lost or the dead slot kept\n' "$dp"
    fail=$((fail + 1))
elif [ "$dc" -lt 350 ]; then
    printf 'FAIL  conservative delta %s: control did not keep both objects\n' "$dc"
    fail=$((fail + 1))
else
    printf 'ok    gc_stackmap precise keeps 128 and frees 256 (delta %s vs %s)\n' "$dp" "$dc"
fi

[ "$fail" = 0 ]
