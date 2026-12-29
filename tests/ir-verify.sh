#!/usr/bin/env bash
# IR verifier refusal suite.
#
#   ./tests/ir-verify.sh              every case in tests/ir
#   ./tests/ir-verify.sh FILE...      selected cases
#
# Each case is canonical Tandem IR text (the form `tandem ir` prints). A case
# carrying `//! expect: <regex>` must be refused by `tandem ir --verify` with a
# diagnostic matching the regex and, when also given, `//! names: <text>` in the
# same line. A case without `//! expect:` must verify clean. `//!` directive
# lines are stripped before the compiler reads the text, so the fixture can
# state its expectation without the parser having to accept comments.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem

if [ ! -x "$tandem" ]; then
    echo "ir-verify: build the compiler first (make)" >&2
    exit 2
fi

declare -a CASES=()
if [ "$#" -gt 0 ]; then
    for f in "$@"; do CASES+=("$f"); done
else
    for f in "$here"/ir/*.ir; do [ -f "$f" ] && CASES+=("$f"); done
fi

pass=0
fail=0
failed=()

run_case() {
    local file=$1 name work expect names rc out err detail
    name=$(basename "$file" .ir)
    work=$(mktemp -d)
    expect=$(sed -n 's|^//! expect: ||p' "$file" | head -n 1)
    names=$(sed -n 's|^//! names: ||p' "$file" | head -n 1)
    grep -v '^//!' "$file" >"$work/case.ir"

    if "$tandem" ir --verify "$work/case.ir" >"$work/out" 2>"$work/err"; then
        rc=0
    else
        rc=$?
    fi
    err=$(cat "$work/err")
    out=$(cat "$work/out")

    if [ -z "$expect" ]; then
        if [ "$rc" = 0 ]; then
            pass=$((pass + 1))
        else
            detail="expected the IR to verify, got exit $rc: $err"
            fail=$((fail + 1)); failed+=("$name: $detail")
            printf 'FAIL\t%s\t%s\n' "$name" "$detail"
        fi
        rm -rf "$work"
        return
    fi

    if [ "$rc" = 0 ]; then
        detail="the verifier accepted this IR"
        fail=$((fail + 1)); failed+=("$name: $detail")
        printf 'FAIL\t%s\t%s\n' "$name" "$detail"
        rm -rf "$work"
        return
    fi
    if ! printf '%s\n' "$err" | grep -Eq -- "$expect"; then
        detail="unexpected diagnostic: $err"
        fail=$((fail + 1)); failed+=("$name: $detail")
        printf 'FAIL\t%s\t%s\n' "$name" "$detail"
        rm -rf "$work"
        return
    fi
    if [ -n "$names" ]; then
        if ! printf '%s\n' "$err" | grep -E -- "$expect" | grep -Fq -- "$names"; then
            detail="diagnostic does not name '$names': $err"
            fail=$((fail + 1)); failed+=("$name: $detail")
            printf 'FAIL\t%s\t%s\n' "$name" "$detail"
            rm -rf "$work"
            return
        fi
    fi
    pass=$((pass + 1))
    rm -rf "$work"
}

for f in "${CASES[@]}"; do
    run_case "$f"
done

printf '\n%s passed, %s failed\n' "$pass" "$fail"
if [ "$fail" -gt 0 ]; then
    for line in "${failed[@]}"; do printf '  %s\n' "$line"; done
    exit 1
fi
exit 0
