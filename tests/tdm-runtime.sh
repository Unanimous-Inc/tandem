#!/usr/bin/env bash
# Runtime files ported to Tandem, differential against their C twins.
#
#   ./tests/tdm-runtime.sh
#
# Builds runtime/tdm/{fs,os,process}.tdm as shared libraries, then runs
# tests/tdm-runtime.tdm twice: once with the C runtime files in charge and
# once with TANDEM_RUNTIME_TDM selecting the Tandem modules. The two outputs and
# exit statuses must be identical. An operation outside the ported surface
# falls back to the C twin by design, so this compares the switched paths
# operation by operation.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "tests: build the compiler first (make)" >&2
    exit 2
fi

work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT

pass=0
fail=0
ok() { pass=$((pass + 1)); printf 'ok    %s\n' "$1"; }
bad() { fail=$((fail + 1)); printf 'FAIL  %s\n        %s\n' "$1" "$2"; }

mkdir -p "$work/tdm"
for m in fs os process; do
    if ! "$tandem" build --shared "$root/runtime/tdm/$m.tdm" -o "$work/tdm/$m.so" \
            2>"$work/build-$m.log"; then
        cat "$work/build-$m.log" >&2
        echo "FAIL  runtime/tdm/$m.tdm did not build" >&2
        exit 1
    fi
done
ok "the three Tandem runtime modules build"

if ! "$tandem" build "$here/tdm-runtime.tdm" -o "$work/case" 2>"$work/build-case.log"; then
    cat "$work/build-case.log" >&2
    echo "FAIL  the differential fixture did not build" >&2
    exit 1
fi
ok "the differential fixture builds"

c_log="$work/c-trace.log"
t_log="$work/t-trace.log"
d_log="$work/d-trace.log"
c_out=$(TANDEM_RUNTIME_TDM=none TANDEM_RUNTIME_TDM_LOG="$c_log" "$work/case" 2>&1); c_rc=$?
t_out=$(TANDEM_RUNTIME_TDM_LOG="$t_log" TANDEM_RUNTIME_TDM=fs,os,process \
        TANDEM_RUNTIME_TDM_DIR="$work/tdm" "$work/case" 2>&1); t_rc=$?
# The produced program also links the Tandem modules in and uses them with no
# setting at all; that is the shipped path.
d_out=$(TANDEM_RUNTIME_TDM_LOG="$d_log" "$work/case" 2>&1); d_rc=$?

if [ "$c_rc" = "$t_rc" ]; then
    ok "both runs exit the same ($c_rc)"
else
    bad "both runs exit the same" "C=$c_rc Tandem=$t_rc"
fi

if [ "$c_out" = "$t_out" ]; then
    rows=$(printf '%s\n' "$c_out" | grep -c '=')
    ok "Tandem output matches the C twin ($rows operations)"
else
    bad "Tandem output matches the C twin" \
        "$(diff <(printf '%s\n' "$c_out") <(printf '%s\n' "$t_out") 2>&1 | head -20 | tr '\n' '|')"
fi

if [ ! -s "$c_log" ]; then
    ok "the C twin run logs no Tandem-handled calls"
else
    bad "the C twin run logs no Tandem-handled calls" "$(head -3 "$c_log" | tr '\n' '|')"
fi

# Every ported operation the fixture reaches must be named by the Tandem trace,
# so identical output cannot come from an unnoticed fallback to the C twin.
missing=""
for key in "fs 164" "fs 166" "fs 167" "fs 168" "fs 172" "fs 173" "fs 176" \
           "fs 177" "fs 178" "fs 179" "fs 181" "fs 182" "fs 183" "fs 185" \
           "fs 190" "fs 212" "fs 213" "os 300" "os 307" "os 319" "os 320" \
           "os 321" "os 360" "os 361" "os 362" "os 405" "process 1001" \
           "process 1002" "process 1007" "process 1008"; do
    grep -qx "$key" "$t_log" 2>/dev/null || missing="$missing [$key]"
done
if [ -z "$missing" ]; then
    ok "every ported operation the fixture reaches ran in Tandem"
else
    bad "every ported operation the fixture reaches ran in Tandem" "not handled:$missing"
fi

if [ "$d_rc" = "$c_rc" ] && [ "$d_out" = "$c_out" ]; then
    ok "the linked modules run with no environment setting"
else
    bad "the linked modules run with no environment setting" \
        "exit $d_rc vs $c_rc, output differs: $(diff <(printf '%s\n' "$c_out") <(printf '%s\n' "$d_out") 2>&1 | head -5 | tr '\n' '|')"
fi

if [ -s "$d_log" ] && cmp -s "$d_log" "$t_log"; then
    ok "the default run took the same Tandem-handled calls as the shared-library run"
else
    bad "the default run took the same Tandem-handled calls as the shared-library run" \
        "$(diff "$t_log" "$d_log" 2>&1 | head -5 | tr '\n' '|')"
fi

printf '%d passed, %d failed\n' "$pass" "$fail"
[ "$fail" = 0 ]
