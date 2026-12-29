#!/usr/bin/env bash
# C-ABI modules: a .tdm built with `--c-shared` as a self-contained shared
# object with plain C exports, called from a C host and from a Tandem program
# that declares the interface. The contract is docs/c-abi-modules.md.
#
#   ./tests/cabi.sh
#
# Builds its own module with --c-shared, so it runs clang a few times and lives
# in a shell script like tests/plugins.sh.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem
cc=${CC:-cc}

if [ ! -x "$tandem" ]; then
    echo "tests: build the compiler first (make)" >&2
    exit 2
fi

work=$(cd "$(mktemp -d)" && pwd -P)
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

expect() {
    if [ "$2" = "$3" ]; then
        ok "$1"
    else
        bad "$1" "got: $(printf '%s' "$2" | tr '\n' '|' ) want: $(printf '%s' "$3" | tr '\n' '|')"
    fi
}

if ! "$tandem" build --c-shared "$root/examples/cabi/greet.tdm" -o "$work/libgreet.so" \
        --c-header "$work/libgreet.h" -O1 2>"$work/build.log"; then
    cat "$work/build.log" >&2
    echo "FAIL  the C ABI module did not build" >&2
    exit 1
fi
ok "a module builds with --c-shared"

if [ -f "$work/libgreet.h" ] && grep -q 'int32_t tdm_greet_add(int32_t a0, int32_t a1);' "$work/libgreet.h"; then
    ok "the generated header carries the prototypes"
else
    bad "the generated header carries the prototypes" "$(cat "$work/libgreet.h" 2>/dev/null | tr '\n' '|')"
fi

if [ -f "$work/libgreet.h" ] && grep -q 'void tdm_greet_free_str(tdm_str s);' "$work/libgreet.h" &&
        grep -q 'void tdm_greet_free_array(tdm_slice s);' "$work/libgreet.h"; then
    ok "the header names both release entries"
else
    bad "the header names both release entries" "$(grep 'free' "$work/libgreet.h" 2>/dev/null | tr '\n' '|')"
fi

if [ -f "$work/libgreet.h" ] &&
        grep -q 'typedef int32_t (\*tdm_greet_cb_apply_0)(int32_t, tdm_str);' "$work/libgreet.h" &&
        grep -q 'int32_t tdm_greet_apply(tdm_greet_cb_apply_0 a0, int32_t a1);' "$work/libgreet.h"; then
    ok "the header spells the callback parameter as a C function pointer"
else
    bad "the header spells the callback parameter as a C function pointer" "$(grep 'apply' "$work/libgreet.h" 2>/dev/null | tr '\n' '|')"
fi

surface=$("$tandem" exports "$work/libgreet.so")
case "$surface" in
    *"name greet"*"abi 2"*"fn add tdm_greet_add (i32, i32) => i32"*"free_str tdm_greet_free_str"*"free_array tdm_greet_free_array"*)
        ok "tandem exports prints the C ABI manifest" ;;
    *)
        bad "tandem exports prints the C ABI manifest" "$(printf '%s' "$surface" | tr '\n' '|')" ;;
esac

if "$tandem" exports --json "$work/libgreet.so" 2>"$work/json.err" | python3 -c '
import json, sys
d = json.load(sys.stdin)
assert d["platform"] == "c-abi", d.get("platform")
assert d["name"] == "greet" and d["abi"] == 2, d
assert d["declared"] == len(d["exports"]), d
assert any(e.get("name") == "hello" and e.get("symbol") == "tdm_greet_hello" and
           e.get("signature") == "(string) => string" for e in d["exports"]), d["exports"]
assert d["entries"]["init"] == "tdm_greet_init"
assert d["entries"]["free_str"] == "tdm_greet_free_str"
assert d["entries"]["free_array"] == "tdm_greet_free_array"
assert d["entries"]["last_error"] == "tdm_greet_last_error"
'; then
    ok "tandem exports --json prints the C ABI surface"
else
    bad "tandem exports --json prints the C ABI surface" "$(cat "$work/json.err" | tr '\n' '|')"
fi

# The object is self-contained: the runtime is inside it, hidden, so a host
# with its own runtime cannot share it and cannot interpose on it.
if command -v nm >/dev/null 2>&1; then
    if nm -D --defined-only "$work/libgreet.so" 2>/dev/null | grep -q ' T tandem_entry'; then
        bad "runtime symbols stay hidden" "tandem_entry is exported"
    else
        ok "runtime symbols stay hidden"
    fi
    if nm -D --defined-only "$work/libgreet.so" 2>/dev/null | grep -q ' T tdm_greet_add'; then
        ok "the C export is visible"
    else
        bad "the C export is visible" "$(nm -D --defined-only "$work/libgreet.so" 2>/dev/null | head)"
    fi
fi

# ---- the C host -----------------------------------------------------------

$cc "$root/examples/cabi/host.c" -o "$work/host-c" -ldl || {
    echo "FAIL  the C host did not compile" >&2
    exit 1
}
out=$(cd "$work" && ./host-c ./libgreet.so 2>&1)
want='add=5
half=2.5
negate=1
char=U+00E9
hello=hello, world!
error_after_ok=none
echo=round trip
join=a-b
blank_len=0
check_error=
last_error=module refused the request
total=10
doubled=2,4,6,8
scaled=3,6,9,12
input_after=1,2,3,4
above=2
spread=36.25
callback=18
callback_error=none
null_callback_ret=0
null_callback_error=callback argument '"'"'cb'"'"' is null
kept_call=0
kept_error=DynError: a C callback is only valid during the call that received it'
expect "the C host calls the module" "$out" "$want"

# ---- ownership: every returned buffer is its own, freed by its own entry ----
cat >"$work/own.c" <<'C'
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct { const char *ptr; size_t len; } tdm_str;
typedef struct { const void *ptr; size_t len; } tdm_slice;
int main(int argc, char **argv) {
    void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!h) return 2;
    tdm_str (*join)(tdm_str, tdm_str, tdm_str) =
        (tdm_str (*)(tdm_str, tdm_str, tdm_str))dlsym(h, "tdm_greet_join");
    void (*free_str)(tdm_str) = (void (*)(tdm_str))dlsym(h, "tdm_greet_free_str");
    tdm_slice (*scale)(tdm_slice, int32_t) =
        (tdm_slice (*)(tdm_slice, int32_t))dlsym(h, "tdm_greet_scale");
    void (*free_array)(tdm_slice) = (void (*)(tdm_slice))dlsym(h, "tdm_greet_free_array");
    if (!join || !free_str || !scale || !free_array) return 3;
    tdm_str a = join((tdm_str){"a", 1}, (tdm_str){"b", 1}, (tdm_str){"-", 1});
    tdm_str b = join((tdm_str){"x", 1}, (tdm_str){"y", 1}, (tdm_str){"+", 1});
    int sdistinct = a.ptr != b.ptr;
    free_str(a);
    int skept = b.len == 3 && memcmp(b.ptr, "x+y", 3) == 0;
    free_str(b);
    int32_t xs[2] = {1, 2};
    tdm_slice in = { xs, 2 };
    tdm_slice c = scale(in, 2);
    tdm_slice d = scale(in, 3);
    int adistinct = c.ptr != d.ptr;
    const int32_t *dp = (const int32_t *)d.ptr;
    free_array(c);
    int akept = d.len == 2 && dp[0] == 3 && dp[1] == 6;
    free_array(d);
    printf("%s %s %s %s\n", sdistinct ? "distinct" : "shared", skept ? "kept" : "lost",
           adistinct ? "distinct" : "shared", akept ? "kept" : "lost");
    return 0;
}
C
if $cc "$work/own.c" -o "$work/own" -ldl; then
    out=$(cd "$work" && ./own ./libgreet.so 2>&1)
    expect "each returned buffer is its own and outlives its neighbour's release" "$out" \
        "distinct kept distinct kept"
else
    bad "each returned buffer is its own" "the ownership probe did not compile"
fi

# ---- the Tandem host ------------------------------------------------------

cp "$root/examples/cabi/greet.tdm" "$work/greet.tdm"
if ! "$tandem" build "$root/examples/cabi/host.tdm" -o "$work/host-tdm" 2>"$work/host.log"; then
    cat "$work/host.log" >&2
    bad "the Tandem host builds" "compile error"
else
    out=$(cd "$work" && ./host-tdm 2>&1)
    want='add=5
half=2.5
negate=true
char=é
hello=hello, world!
kept=hello, alice!
echo=alice
join=a-b
blank_len=0
total=10
doubled=2,4,6,8
scaled=3,6,9,12
above=2
spread=36.25
caught=module refused the request'
    expect "the Tandem host declares the interface and calls the module" "$out" "$want"
fi

# ---- what the loader does when the module is absent or does not match -----

run_case() {
    name=$1
    code=$2
    src=$3
    printf '%s\n' "$src" >"$work/$name.tdm"
    if ! "$tandem" build "$work/$name.tdm" -o "$work/$name" 2>"$work/$name.log"; then
        bad "$name" "compile error: $(cat "$work/$name.log" | tr '\n' '|')"
        return
    fi
    out=$(cd "$work" && ./"$name" 2>&1)
    expect "$name" "$out" "$code"
}

run_case missing-module ENOPATH 'extern module gone from "./absent.so" {
  fn f(): i32;
}
unsafe {
  try {
    gone.f();
  } catch (e) {
    println(e.code);
  }
}'

# The same module with its manifest's ABI number edited to 3.
python3 - "$work/libgreet.so" "$work/libabi.so" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
assert b'\nabi 2\n' in data
open(sys.argv[2], 'wb').write(data.replace(b'\nabi 2\n', b'\nabi 3\n', 1))
PY
run_case abi-mismatch EABI 'extern module greet from "./libabi.so" {
  fn add(a: i32, b: i32): i32;
}
unsafe {
  try {
    greet.add(2, 3);
  } catch (e) {
    println(e.code);
  }
}'

cp "$work/libgreet.so" "$work/libgreet-mismatch.so"
run_case signature-mismatch ESIG 'extern module greet from "./libgreet-mismatch.so" {
  fn add(a: i32, b: i32): f64;
}
unsafe {
  try {
    greet.add(2, 3);
  } catch (e) {
    println(e.code);
  }
}'

if "$tandem" build --shared "$root/examples/plugins/greet.tdm" -o "$work/libplugin.so" 2>/dev/null; then
    if "$tandem" exports --json "$work/libplugin.so" | python3 -c '
import json, sys
d = json.load(sys.stdin)
assert d["platform"] == "tandem-abi", d.get("platform")
assert d["name"] == "greet", d
assert len(d["exports"]) == d["declared"], d
'; then
        ok "tandem exports --json prints a Tandem-ABI plugin too"
    else
        bad "tandem exports --json prints a Tandem-ABI plugin too" "parse failed"
    fi
    run_case tandem-abi-plugin ENOMANIFEST 'extern module greet from "./libplugin.so" {
  fn greet(name: string): string;
}
unsafe {
  try {
    greet.greet("world");
  } catch (e) {
    println(e.code);
  }
}'
fi

printf '\n%d ok, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
