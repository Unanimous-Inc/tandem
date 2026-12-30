#!/usr/bin/env bash
# End-to-end check for the bounds-check elision pass: builds a program through
# the own backend at -O3 and -O0 and requires the same output, then checks that
# a genuinely out-of-range constant still fails at both levels.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
exe="$root/bin/tandem"
[ -x "$exe" ] || { echo "opt-bounds: build bin/tandem first" >&2; exit 1; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cat > "$tmp/bounds.tdm" <<'TDM'
const s = "abcdef";
let h = 0;
for (let i = 0; i < s.length; i++) {
  h = h + s.charCodeAt(i);
}
const a = [1, 2, 3, 4, 8];
let t = 0;
for (let j = 0; j < a.length; j++) {
  t = t + a[j];
}
let k = 0;
if (0 < s.length) k = s.charCodeAt(0);
println(h);
println(t);
println(k);
TDM

cat > "$tmp/expect" <<'TXT'
597
18
97
TXT

fail=0
for level in -O3 -O0; do
    if ! "$exe" build --backend own "$level" "$tmp/bounds.tdm" -o "$tmp/bounds$level" >/dev/null 2>"$tmp/err$level"; then
        echo "FAIL  build $level: $(cat "$tmp/err$level")"
        fail=1
        continue
    fi
    if ! out=$("$tmp/bounds$level" 2>"$tmp/runerr$level"); then
        echo "FAIL  run $level: $(cat "$tmp/runerr$level")"
        fail=1
        continue
    fi
    if [ "$out" != "$(cat "$tmp/expect")" ]; then
        echo "FAIL  output $level differs:"
        printf '%s\n' "$out"
        fail=1
    else
        echo "ok    bounds $level"
    fi
done

cat > "$tmp/oob.tdm" <<'TDM'
const s = "abc";
let t = "a" + "b";
println(t.charCodeAt(9));
println(s[9]);
TDM

for level in -O3 -O0; do
    "$exe" build --backend own "$level" "$tmp/oob.tdm" -o "$tmp/oob$level" >/dev/null 2>&1
    if ! out=$("$tmp/oob$level" 2>&1); then
        echo "FAIL  out-of-range run failed at $level: $out"
        fail=1
        continue
    fi
    if [ "$out" != "$(printf 'NaN\nundefined')" ]; then
        echo "FAIL  out-of-range output at $level: $out"
        fail=1
    else
        echo "ok    out-of-range stays unoptimised $level"
    fi
done

if [ "$fail" -ne 0 ]; then
    echo "opt-bounds: FAILED"
    exit 1
fi
echo "opt-bounds: all checks passed"
