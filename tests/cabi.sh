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

surface=$("$tandem" exports "$work/libgreet.so")
case "$surface" in
    *"name greet"*"abi 1"*"fn add tdm_greet_add (i32, i32) => i32"*)
        ok "tandem exports prints the C ABI manifest" ;;
    *)
        bad "tandem exports prints the C ABI manifest" "$(printf '%s' "$surface" | tr '\n' '|')" ;;
esac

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
check_error=
last_error=module refused the request
total=10
doubled=2,4,6,8'
expect "the C host calls the module" "$out" "$want"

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
total=10
doubled=2,4,6,8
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

# The same module with its manifest's ABI number edited to 2.
python3 - "$work/libgreet.so" "$work/libabi.so" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
assert b'\nabi 1\n' in data
open(sys.argv[2], 'wb').write(data.replace(b'\nabi 1\n', b'\nabi 2\n', 1))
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
