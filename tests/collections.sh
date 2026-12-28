#!/usr/bin/env bash
# The alloc-tier collections surface: StringBuffer, ArrayList and HashMap work
# in a core+alloc program, a core-only program is refused the import, and a
# collection whose arena cannot grow reaches the arena-limit panic path.
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=${TANDEM:-$root/bin/tandem}
export TANDEM_CC=${TANDEM_CC:-clang}

if [ ! -x "$tandem" ]; then
    echo "tests/collections.sh: build the compiler first (make)" >&2
    exit 2
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
pass=0
fail=0

ok() {
    pass=$((pass + 1))
    printf 'ok    %s\n' "$1"
}

bad() {
    fail=$((fail + 1))
    printf 'FAIL  %s\n        %s\n' "$1" "$2"
}

if "$tandem" build "$root/examples/14-collections.tdm" -o "$work/collections" >"$work/build.out" 2>&1; then
    if "$work/collections"; then
        ok "the alloc collections example runs"
    else
        bad "the alloc collections example runs" "exit status $?"
    fi
else
    bad "the alloc collections example builds" "$(tail -3 "$work/build.out")"
fi

cat > "$work/core-import.tdm" <<TDM
#![no_std]
import { ArrayList } from "$root/lib/collections/collections.tdm";
fn main(): i64 { return 0; }
TDM
out=$("$tandem" check "$work/core-import.tdm" 2>&1)
if [ $? -ne 0 ] && printf '%s\n' "$out" | grep -q "'lib/collections/collections.tdm' needs the alloc tier" &&
   printf '%s\n' "$out" | grep -q 'links only the core tier'; then
    ok "a core-only program is refused the collections import"
else
    bad "a core-only program is refused the collections import" "$out"
fi

cat > "$work/oom.tdm" <<TDM
#![tier = "alloc"]
import { ArrayList } from "$root/lib/collections/collections.tdm";
const xs = new ArrayList();
for (let i: i64 = 0; i < 100000; i++) {
  xs.push("item-" + String(i));
}
assert(xs.size() == 100000);
TDM
if "$tandem" build --tier alloc "$work/oom.tdm" -o "$work/oom" >"$work/oom.build" 2>&1; then
    TANDEM_ARENA_LIMIT=4194304 "$work/oom" >"$work/oom.out" 2>"$work/oom.err"
    rc=$?
    if [ "$rc" -eq 1 ] && grep -q 'Tandem: out of memory: arena limit reached' "$work/oom.err"; then
        ok "an exhausted collection reaches the arena-limit panic path"
    else
        bad "an exhausted collection reaches the arena-limit panic path" "exit $rc, stderr: $(tr '\n' '|' <"$work/oom.err")"
    fi
else
    bad "the collection OOM program builds" "$(tail -3 "$work/oom.build")"
fi

printf '\n%d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
