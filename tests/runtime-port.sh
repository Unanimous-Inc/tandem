#!/usr/bin/env bash
# S6 runtime port differentials (docs/without-llvm.md).
#
# Every file under runtime/tdm/ is a Tandem source port of the C file with the
# same name in runtime/. The matching test in tests/runtime-port/ drives both
# implementations on the same inputs and fails on the first byte of
# disagreement. The C version stays the runtime's default behind this switch
# (the port is only selected for the differential); a file is ready to replace
# its C twin only once its differential is clean here.
#
#   ./tests/runtime-port.sh              every port that has a differential
#   ./tests/runtime-port.sh path md      only the named ports
#
# Each test prints one line: `<name> differential: <n> checks, ...`.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "tests: build the compiler first (make)" >&2
    exit 2
fi

pass=0
fail=0

names=("$@")
if [ ${#names[@]} -eq 0 ]; then
    for f in "$here"/runtime-port/*.tdm; do
        [ -e "$f" ] || continue
        names+=("$(basename "$f" .tdm)")
    done
fi

if [ ${#names[@]} -eq 0 ]; then
    echo "tests/runtime-port.sh: no differential tests in tests/runtime-port" >&2
    exit 2
fi

for name in "${names[@]}"; do
    if [ ! -f "$here/runtime-port/$name.tdm" ]; then
        printf 'FAIL  %s\n        no differential at tests/runtime-port/%s.tdm\n' "$name" "$name"
        fail=$((fail + 1))
        continue
    fi
    if [ ! -f "$root/runtime/tdm/$name.tdm" ]; then
        printf 'FAIL  %s\n        no Tandem port at runtime/tdm/%s.tdm\n' "$name" "$name"
        fail=$((fail + 1))
        continue
    fi
    # The produced program's runtime now prefers the Tandem port, so the
    # reference run selects its C twin and the shipped run takes the default.
    # Both must pass and agree on every check.
    if ! c_out=$(TANDEM_RUNTIME_TDM=none "$tandem" run "$here/runtime-port/$name.tdm" 2>&1); then
        printf 'FAIL  %s (C twin)\n        %s\n' "$name" "$(printf '%s' "$c_out" | tr '\n' '|')"
        fail=$((fail + 1))
    elif ! t_out=$("$tandem" run "$here/runtime-port/$name.tdm" 2>&1); then
        printf 'FAIL  %s (shipped runtime)\n        %s\n' "$name" "$(printf '%s' "$t_out" | tr '\n' '|')"
        fail=$((fail + 1))
    elif [ "$c_out" != "$t_out" ]; then
        printf 'FAIL  %s\n        shipped runtime differs from the C twin: %s\n' "$name" \
            "$(diff <(printf '%s\n' "$c_out") <(printf '%s\n' "$t_out") 2>&1 | head -5 | tr '\n' '|')"
        fail=$((fail + 1))
    else
        printf 'ok    %s (%s)\n' "$name" "$(printf '%s' "$c_out" | tail -n 1)"
        pass=$((pass + 1))
    fi
done

printf '%d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
