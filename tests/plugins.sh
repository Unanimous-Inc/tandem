#!/usr/bin/env bash
# Dynamic libraries: a running Tandem program loading a compiled Tandem library
# it was not linked against. The contract is docs/dynamic-libraries.md.
#
#   ./tests/plugins.sh
#
# Every case builds its own library with `tandem build --shared` into a scratch
# directory, so this suite is slower than a case file (one clang per library)
# and lives in a shell script like tests/tooling.sh rather than in tests/cases.

set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
tandem=$root/bin/tandem
version=$(cat "$root/VERSION")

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

# expect NAME OUTPUT WANT: the program's stdout must be exactly WANT.
expect() {
    if [ "$2" = "$3" ]; then
        ok "$1"
    else
        bad "$1" "got: $(printf '%s' "$2" | tr '\n' '|' ) want: $(printf '%s' "$3" | tr '\n' '|')"
    fi
}

# ---- the two libraries ---------------------------------------------------

# The examples' own plugins, so the suite proves what the example promises.
mkdir -p "$work/plugins" "$work/vendor/mathx/lib"
if ! "$tandem" build --shared "$root/examples/plugins/greet.tdm" -o "$work/plugins/greet.so" 2>"$work/build.log"; then
    cat "$work/build.log" >&2
    echo "FAIL  the greet plugin did not build" >&2
    exit 1
fi
if ! "$tandem" build --shared "$root/examples/plugins/mathx.tdm" -o "$work/vendor/mathx/lib/mathx.so" 2>>"$work/build.log"; then
    cat "$work/build.log" >&2
    echo "FAIL  the mathx plugin did not build" >&2
    exit 1
fi
ok "two libraries build"

# ---- the surface is describable from the file ----------------------------

surface=$("$tandem" exports "$work/plugins/greet.so")
want_surface="name greet
abi 1
runtime $version
exports 4
fn greet (string) => string
fn salute (string, string) => string
const LIMIT number
fn refuse (string) => string"
expect "tandem exports prints the manifest" "$surface" "$want_surface"

# A library's own runtime symbols are undefined: the host supplies them, so
# there is one heap and one collector on both sides of the boundary.
if command -v nm >/dev/null 2>&1; then
    undef=$(nm -D --undefined-only "$work/plugins/greet.so" 2>/dev/null | grep -c ' U tandem_')
    defd=$(nm -D --defined-only "$work/plugins/greet.so" 2>/dev/null | grep -c ' T tandem_')
    if [ "$undef" -ge 1 ] && [ "$defd" -eq 0 ]; then
        ok "the library leaves the runtime to the host"
    else
        bad "the library leaves the runtime to the host" "undefined=$undef defined=$defd"
    fi
    # The generated internal names must not be visible: two plugins in one
    # program both have a t_fn_1, and neither may bind to the other's.
    if nm -D --defined-only "$work/plugins/greet.so" 2>/dev/null | grep -q ' t_fn_'; then
        bad "internal symbols stay hidden" "t_fn_ is exported"
    else
        ok "internal symbols stay hidden"
    fi
fi

# ---- the host: two plugins, one by path and one by name ------------------

cat >"$work/main.tdm" <<'TDM'
const greet_lib = dyn.open("plugins/greet.so");
println("name", greet_lib.name, "abi", greet_lib.abi, "exports", greet_lib.exports.length);
const greet = dyn.sym(greet_lib, "greet", "(string) => string");
println(greet("world"));
const salute = dyn.sym(greet_lib, "salute", "(string, string) => string");
println(salute("hi", "there"));
const limit = dyn.value(greet_lib, "LIMIT", "number");
println("limit", limit);

const mathx = dyn.open("mathx");
println("mathx", mathx.name);
const add = dyn.sym(mathx, "add", "(number, number) => number");
println("add", add(2, 40));
const scale = dyn.sym(mathx, "scale", "(number[], number) => number[]");
const scaled = scale([1, 2, 3], 2);
println("scaled", scaled);
const describe = dyn.sym(mathx, "describe", "(number[]) => Record<string, number>");
const stats = describe(scaled);
println("stats", stats.count, stats.total, stats.mean);

let seen: number[] = [];
const each = dyn.sym(mathx, "each", "(number[], (value: number) => void) => number");
const count = each(scaled, (v: number) => { seen.push(v + 1); });
println("each", count, seen);
TDM

out=$(cd "$work" && "$tandem" run main.tdm 2>&1)
want="name greet abi 1 exports 4
hello, world (call 1)
hi, there!
limit 3
mathx mathx
add 42
scaled 2,4,6
stats 3 12 4
each 3 3,5,7"
expect "two plugins load and are called" "$out" "$want"

# ---- typed errors, all catchable ------------------------------------------

# A library that lies about the runtime it was built against: the same bytes
# with the version digits in its manifest replaced, so the loader sees a
# manifest the compiler that built it did not write.
python3 - "$work/plugins/greet.so" "$work/plugins/liar.so" <<'PY'
import sys
src, dst = sys.argv[1], sys.argv[2]
raw = open(src, 'rb').read()
marker = b'runtime '
at = raw.find(marker)
assert at >= 0
i = at + len(marker)
end = raw.find(b'\n', i)
ver = bytearray(raw[i:end])
for k in range(len(ver)):
    if 48 <= ver[k] <= 57:
        ver[k] = ord('9')
raw = raw[:i] + bytes(ver) + raw[end:]
open(dst, 'wb').write(raw)
PY

echo "not a library" >"$work/plugins/plain.so"

cat >"$work/errors.tdm" <<'TDM'
fn code_of(f: () => void): string {
  try {
    f();
  } catch (e) {
    return e.code;
  }
  return "none";
}

println("missing", code_of(() => { dyn.open("plugins/nothing-here.so"); }));
println("not a tandem library", code_of(() => { dyn.open("plugins/plain.so"); }));
println("lies about its version", code_of(() => { dyn.open("plugins/liar.so"); }));

const lib = dyn.open("plugins/greet.so");
println("no such symbol", code_of(() => { dyn.sym(lib, "absent", "(string) => string"); }));
println("wrong signature", code_of(() => { dyn.sym(lib, "greet", "(number) => number"); }));
const greet = dyn.sym(lib, "greet", "(string) => string");
println("wrong arity", code_of(() => { greet(); }));

try {
  const refuse = dyn.sym(lib, "refuse", "(string) => string");
  refuse("no");
} catch (e) {
  const is_error = e instanceof Error;
  println("thrown by the plugin:", e.message, is_error);
}

println("loaded", dyn.libs().length);
TDM

out=$(cd "$work" && "$tandem" run errors.tdm 2>&1)
want="missing ENOPATH
not a tandem library ENOMANIFEST
lies about its version EVERSION
no such symbol ENOSYM
wrong signature ESIG
wrong arity EARITY
thrown by the plugin: greet refused: no true
loaded 1"
expect "every failure is a catchable DynError with a code" "$out" "$want"

# ---- the values that cross are the host's, so the collector keeps them ----

cat >"$work/collect.tdm" <<'TDM'
const mathx = dyn.open("mathx");
const scale = dyn.sym(mathx, "scale", "(number[], number) => number[]");
const describe = dyn.sym(mathx, "describe", "(number[]) => Record<string, number>");
let from_lib = scale([1, 2, 3], 3);
let stats = describe(from_lib);

// A few megabytes of garbage after the library returned its array: a value
// that lived in the library's own heap would not be found by this collector.
let churn: number[][] = [];
for (let i = 0; i < 2000; i++) {
  churn.push(Array.from({ length: 64 }, (_, j) => i * j));
  if (i % 500 === 0) {
    memory.collect();
  }
}
memory.collect();
println(from_lib, stats.total);
TDM

out=$(cd "$work" && "$tandem" run collect.tdm 2>&1)
expect "a library's array survives the host's collector" "$out" "3,6,9 18"

# ---- unload: handles are immortal, and loading twice initialises once ------

cat >"$work/once.tdm" <<'TDM'
const a = dyn.open("plugins/greet.so");
const b = dyn.open("plugins/greet.so");
const greet_a = dyn.sym(a, "greet", "(string) => string");
const greet_b = dyn.sym(b, "greet", "(string) => string");
// The library keeps a counter across calls. If the second open re-ran its
// top-level code the count would restart at 1.
println(greet_a("x"));
println(greet_b("y"));
println("handles", dyn.libs().length, "same file", a.path === b.path);
TDM

out=$(cd "$work" && "$tandem" run once.tdm 2>&1)
expect "loading the same library twice initialises it once" "$out" "hello, x (call 1)
hello, y (call 2)
handles 2 same file true"

# ---- an export without a full signature is refused at compile time -------

cat >"$work/unsigned.tdm" <<'TDM'
export fn loose(a) {
  return a;
}
TDM
if out=$("$tandem" build --shared "$work/unsigned.tdm" -o "$work/unsigned.so" 2>&1); then
    bad "an unannotated export is refused" "it built"
else
    case "$out" in
        *"needs a type annotation"*) ok "an unannotated export is refused" ;;
        *) bad "an unannotated export is refused" "$out" ;;
    esac
fi

cat >"$work/async.tdm" <<'TDM'
export async fn later(a: number) {
  return a;
}
TDM
if out=$("$tandem" build --shared "$work/async.tdm" -o "$work/async.so" 2>&1); then
    bad "an async export is refused" "it built"
else
    case "$out" in
        *"async function cannot be exported"*) ok "an async export is refused" ;;
        *) bad "an async export is refused" "$out" ;;
    esac
fi

printf '\n%d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
