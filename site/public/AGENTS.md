# Tandem: guide for an agent

One file: install Tandem, know its CLI, and write correct Tandem. Source of record: <https://github.com/Unanimous-Inc/tandem> (public, MIT). This file is plain Markdown and stands alone.

Tandem is a small TypeScript-flavoured language compiled ahead of time to native code: source → the compiler → one native binary, with a C runtime (GC, strings, arrays, classes, coroutines, promises, event loop, sockets, HTTP, crypto) linked in. No VM. One file is one module. Annotations are enforced statically where provable and at run time where not.

**Docs status:** describes `main` — the tree after the Tandem 4.13.0 release, not the 4.13.0 tag. The numeric width names (`i8`..`u64`, `f64`), `char`, `cstring` and `ptr` are **unreleased**: the installed 4.13.0 release accepts only `number`. Every `tandem` block in this file uses the widths, so it needs a compiler built from `main`. Verified against the compiler built at `main` `d2f9356`: all 39 fenced blocks (`tandem` and `tandem-refused`) were run through `tandem check` — 35 compiled, 4 refused with the diagnostic shown — and the worked examples were built and run with their printed output as the comment beside them. A `tandem-refused` block is one the compiler must reject with the diagnostic shown.

## 1. Install via agent

No step here needs a human. Detect the machine, install with one command, verify.

### 1.1 Detect the platform

```sh
uname -s; uname -m
```

| `uname -s` / `uname -m` | Target | Release archive |
| --- | --- | --- |
| `Linux` / `x86_64` (also `amd64`) | Linux x86-64 | `tandem-<version>-linux-x86_64.tar.gz` |
| `Darwin` / `arm64` | macOS Apple silicon | `tandem-<version>-macos-arm64.tar.gz` |
| `Darwin` / `x86_64` | macOS Intel | `tandem-<version>-macos-x86_64.tar.gz` |

There is no Windows build and none is planned: on Windows run Tandem inside WSL (where `uname` reports Linux x86_64). On any other pair `install.sh` exits with `there is no Tandem build for <os> <arch>`.

### 1.2 What the latest release carries

Check the live release and its asset names; they follow the tag:

```sh
gh release view -R Unanimous-Inc/tandem --json tagName,assets
```

Assets: `install.sh`, `SHA256SUMS`, `tandem-<version>-linux-x86_64.tar.gz`, `tandem-<version>-macos-arm64.tar.gz`, `tandem-<version>-macos-x86_64.tar.gz`, `tandem-<version>-x86_64.AppImage`, `tandem_<version>_amd64.deb`, `install-macos.command`. `<version>` is the tag without its `v` (latest tag `v4.13.0` → `4.13.0`). Every download lives under:

```
https://github.com/Unanimous-Inc/tandem/releases/download/v<version>/<asset>
```

and `.../releases/latest/download/<asset>` always means the latest tag.

### 1.3 The one-command install

```sh
curl -fsSL https://github.com/Unanimous-Inc/tandem/releases/latest/download/install.sh | sh
```

`install.sh` detects the machine, downloads the matching archive and `SHA256SUMS`, refuses the archive unless its SHA-256 matches the checksum, unpacks it, installs under `/usr/local` when that is writable else `~/.local`, writes the launcher, and finishes by running `tandem --version`. It says so if `bin/` is not on your `PATH` or `clang` is not installed.

| Flag | Does |
| --- | --- |
| `--version <v>` | install a release other than the latest, like `--version 4.13.0` |
| `--prefix <dir>` | install under an absolute directory instead of `/usr/local` or `~/.local` |
| `--dry-run` | print the version, the archive and the destination; write nothing |
| `-h`, `--help` | show the usage |

Pass flags through the pipe with `sh -s --`, or download the script and run it directly:

```sh
curl -fsSL https://github.com/Unanimous-Inc/tandem/releases/latest/download/install.sh \
  | sh -s -- --version 4.13.0 --prefix "$HOME/opt"

curl -fsSLO https://github.com/Unanimous-Inc/tandem/releases/latest/download/install.sh
sh install.sh --dry-run
sh install.sh
```

An installed tree:

| Path | Holds |
| --- | --- |
| `<prefix>/lib/tandem/tandem` | the compiler |
| `<prefix>/lib/tandem/runtime/` | the runtime sources, compiled on first use and cached under `$XDG_CACHE_HOME/tandem` (or `~/.cache/tandem`) |
| `<prefix>/bin/tandem` | a launcher that exports `TANDEM_RUNTIME` and execs the compiler |

The launcher is a script, not a symlink: the compiler finds its runtime sources beside its own binary or through `TANDEM_RUNTIME`.

### 1.4 Manual unpack (same install, by hand)

Downloads land in the current directory:

```sh
VERSION=4.13.0
BASE=https://github.com/Unanimous-Inc/tandem/releases/download/v$VERSION
curl -fsSLO "$BASE/tandem-$VERSION-linux-x86_64.tar.gz"
curl -fsSLO "$BASE/SHA256SUMS"
grep "tandem-$VERSION-linux-x86_64.tar.gz" SHA256SUMS | sha256sum -c -
tar -xzf "tandem-$VERSION-linux-x86_64.tar.gz"
./bin/tandem run hello.tdm
```

On macOS the archive has the same shape except the binary is `tandem` at the top level: `./tandem run hello.tdm`.

| Archive | Top level |
| --- | --- |
| `tandem-<version>-linux-x86_64.tar.gz` | `bin/tandem`, `runtime/`, `hello.tdm` |
| `tandem-<version>-macos-arm64.tar.gz` | `tandem`, `runtime/`, `hello.tdm` |
| `tandem-<version>-macos-x86_64.tar.gz` | `tandem`, `runtime/`, `hello.tdm` |

To install that unpacked tree under a prefix `PREFIX` (for example `$HOME/.local`), put the compiler at `lib/tandem/tandem` beside `lib/tandem/runtime`, and the launcher at `bin/tandem`:

```sh
PREFIX="$HOME/.local"
mkdir -p "$PREFIX/lib/tandem" "$PREFIX/bin"
cp -R runtime "$PREFIX/lib/tandem/runtime"
cp bin/tandem "$PREFIX/lib/tandem/tandem"
printf '#!/bin/sh\nTANDEM_RUNTIME="%s/lib/tandem/runtime"\nexport TANDEM_RUNTIME\nexec "%s/lib/tandem/tandem" "$@"\n' \
  "$PREFIX" "$PREFIX" > "$PREFIX/bin/tandem"
chmod 755 "$PREFIX/lib/tandem/tandem" "$PREFIX/bin/tandem"
"$PREFIX/bin/tandem" --version
```

### 1.5 Homebrew (macOS)

```sh
brew install unanimous-inc/tandem/tandem
```

One formula with an arm64 branch and an x86-64 branch, from the tap [`Unanimous-Inc/homebrew-tandem`](https://github.com/Unanimous-Inc/homebrew-tandem), so the same line installs the slice the Mac is. Update with `brew upgrade tandem`. `tandem update` refuses a package-manager-owned compiler and names the command that owns it.

### 1.6 Verify

```sh
tandem --version
```

prints `tandem <version>` (for the latest release, `tandem 4.13.0`). Then compile and run a hello world:

```sh
printf 'println("hello, Tandem");\n' > hello.tdm
tandem run hello.tdm
```

prints `hello, Tandem`. `tandem build hello.tdm -o hello && ./hello` writes and runs the binary instead.

### 1.7 Version policy

Tandem is rolling release like Arch: there is no LTS, and the latest release is the supported version. An older release may be installed (for example with `--version`), but it is unsupported — `tandem update` or `brew upgrade tandem` moves the install to current. The number scheme is in `docs/versioning.md`.

### 1.8 Requirements

To turn generated code into a binary on Linux from a release archive, nothing needs installing: the archive carries its own `clang`, `ld.lld` and the LLVM libraries they load in `toolchain/`, every link goes through that `ld.lld`, and the only system requirement is the C library's development files (`libc6-dev` and `libgcc-13-dev` on Debian and Ubuntu). From a source checkout, or on macOS:

- `clang` (LLVM) to turn generated IR into a binary today. The v5 own backend is in flight and removes that requirement (`docs/without-llvm.md`); until it replaces the default, a source checkout needs clang. On Arch: `sudo pacman -S --needed llvm clang`.
- `lld` (`ld.lld` on Linux, `ld64.lld` on macOS) if you want the faster link; Tandem asks clang for it when installed and falls back to the system linker otherwise. `TANDEM_LD` overrides the choice.
- Nothing else to run programs: no Bun, no Node, no package manager. HTTPS requests use the system OpenSSL when it is installed, loaded at runtime; plain HTTP and TCP sockets need nothing. On macOS, `brew install openssl@3` provides the OpenSSL that `https://` and `wss://` load.

The macOS build uses the Xcode command-line tools (`make`, `clang`, `dsymutil`). Building the compiler itself from a checkout also needs `cc` (or `gcc`/`clang`) and `make`: `make -j` in the repo root builds `bin/tandem`. `tandem --version` works without clang; compiling a program does not.

## 2. The CLI

```
tandem <command> [options] <file.tdm>
```

| Command | One line |
| --- | --- |
| `tandem run file.tdm [-- args]` | compile to a native binary and run it; everything after the file goes to the program as `argv` |
| `tandem build file.tdm [-o out]` | compile to a native binary (default name: the input without `.tdm`); `--shared` writes a loadable library instead, `--c-shared` writes a C ABI module |
| `tandem ir file.tdm` | print the own IR for a core-tier program (LLVM IR otherwise) |
| `tandem wasm file.tdm [-o out.wasm]` | compile to a `wasm32-wasip1` module (default: the input without `.tdm` plus `.wasm`) |
| `tandem asm file.tdm` | print the assembly; `--assemble file.s` or `--disassemble file.bin` handle raw x86-64 |
| `tandem fmt [--check] [--strict] [paths]` | rewrite sources into the canonical layout; `--check` writes nothing and exits 1 if any file would change; `--strict` makes an unparseable file an error, not a skip |
| `tandem lint [paths]` | warnings for unused bindings, unreachable code, self-assignment, empty `catch`, shadowed parameter/module names; exit 0 unless `--deny` is given |
| `tandem check file.tdm` | typecheck only: report the diagnostic a build would print, write nothing, link nothing |
| `tandem repl` | a line at a time: each line is compiled with the session in front of it and the value printed; `:quit` leaves |
| `tandem pkg <dir>` | resolve a local package directory (`package.tdm`) into its load order |
| `tandem test [--watch]` | run the case files |
| `tandem exports [--json] lib.so` | print the surface a compiled library offers, read from the file without loading it |
| `tandem web dev` | build and live-reload a web app on 127.0.0.1 |
| `tandem web build` | emit a deployable out dir with fingerprinted assets |
| `tandem new webapp <dir>` | create a project from a template |
| `tandem objdump file.o` | print an object file's header, sections, symbols and relocations |
| `tandem update [--check]` | install the latest release over this release install; `--check` reports installed vs latest and exits 1 when they differ |
| `tandem version` | print the version (`--version` does the same) |

`tandem fmt -h`, `tandem lint -h`, `tandem pkg -h` and `tandem update -h` print that command's own flags. `tandem run`/`build`/`check` also accept a package directory and use its entry module.

### Flags

| Flag | Does |
| --- | --- |
| `-o <path>` | output path for `build` (default: the input name without `.tdm`) |
| `-O0` | no optimisation |
| `-O1` | the cheap passes |
| `-O2` | the standard set |
| `-O3` | the default |
| `-g` | the runtime's debug information in the binary, for gdb |
| `--keep` | leave the generated `.ll` next to the binary |
| `--lib <x>` | link a library: a bare name is `-l<name>`, a path is the file |
| `--lib-path <d>` | add a library search directory, recorded in the rpath |
| `--shared` | `build` writes a loadable library instead of an executable |
| `--c-shared` | `build` writes a C ABI module: plain C exports, a `TDMCAB1` manifest and a self-contained runtime |
| `--c-header <p>` | with `--c-shared`, write the C header to `p` |
| `--no-std` | build without the standard library (the core tier) |
| `--verify` | run the IR verifier on the emitted module and report the first failure |
| `--tier <t>` | runtime tier: `core`, `alloc` or `std` (default: `std`) |
| `--backend <b>` | code generator: `llvm` (default) or `own` (x86-64, in flight); `TANDEM_BACKEND` sets the same switch |
| `-h`, `--help` | the help message |

Run flags are the driver's own: options after the source path belong to the program (`tandem run app.tdm --verbose in.txt` gives `argv = ["--verbose", "in.txt"]`; `--` separates explicitly).

### wasm32 target

`tandem wasm` retargets the same IR to **WASI preview 1 (`wasm32-wasip1`)** and links the ported runtime subset with clang and a WASI sysroot. What runs there: numbers, strings, arrays, maps, sets, objects, classes, functions, closures, errors, `TOON.parse/stringify`, generators, `async`/`await`/promises, timers and `print`/`println`. Not in v1: sockets and streaming HTTP (a host fetch bridge covers `http.get`/`http.post`/`http.request`), files, processes, threads, signals, `dlopen`/FFI, sqlite, image, tui, crypto and compression — the call raises a Tandem error naming the missing subsystem. The browser playground (`playground/`) hosts compilation and runs the module with its WASI shim; `node playground/run-wasm.mjs out.wasm` runs one locally (see `docs/wasm-playground.md`). The build needs a WASI sysroot 35 and `libclang_rt.builtins.a` for wasm32: set `TANDEM_WASI_SYSROOT` (default `~/.local/opt/wasi/wasi-sysroot-35.0+m`, else `/usr/share/wasi-sysroot`) and `TANDEM_WASI_RESOURCE_DIR` (a clang resource dir carrying the wasm32 builtins), or the link fails.

Environment overrides: `TANDEM_CC` (compiler for generated code), `TANDEM_RUNTIME` (runtime sources directory), `TANDEM_JOBS` (backend processes), `TANDEM_LD` (`lld`, `bfd`, `gold`, a path, or `native`), `TANDEM_WORKERS` / `TANDEM_WORKERS_MAX` (runtime worker pool), `TANDEM_GC_OFF` / `TANDEM_GC_STRESS` (collection), `TANDEM_WASI_SYSROOT` / `TANDEM_WASI_RESOURCE_DIR` (`tandem wasm`), `TANDEM_UPDATE_SITE` (mirror for `tandem update`).

## 3. The language in one file

Mirrors SPEC.md §0–§12.

### 3.1 If you know TypeScript, here is what differs

| Area | Tandem |
| --- | --- |
| Numeric types | Ten widths: `i8 u8 i16 u16 i32 u32 i64 u64 f64` plus `char` (one Unicode scalar, written as a one-code-point string literal). No `number`, no `f32`. |
| Literals | An integer literal is `i64` (exact up to 2^53; larger is a compile error). A fraction or exponent makes it `f64`. `_` may separate digits. |
| Division | `/` always answers `f64`: `7 / 2` is `3.5` and cannot be bound to an integer. |
| Promotion | Binary arithmetic on two widths answers their common width (see §3.3). Widening is implicit; narrowing is a compile error. `Math.*` answers `f64`. |
| Overflow | Checked where a value crosses a typed boundary — binding, argument, return, field, element — with an `out of range` error. Arithmetic itself neither checks nor wraps. |
| Receiver | No `this`. The receiver is an explicit first parameter typed as the class: `area(self: Rect): f64`. Calls omit it. `super.m()` calls the parent method. |
| `instanceof` | None. `x is C` tests a class and narrows. |
| `typeof` | None. `kind x` answers `"number"` (every numeric width), `"string"`, `"boolean"`, `"object"` (null), `"undefined"`. |
| Iteration | No `Symbol`. The protocol is a method `iterate(): any` returning any walkable value. |
| Generics | `new Box<f64>(1)`, `<T>(x: T) => x`; erased at run time. |
| Names | 31 reserved keywords only. Modifiers (`abstract interface enum type defer delete mut as from default static get set private protected public extends implements`) and operator words (`kind`, `is`) are contextual and usable as names. |
| Arrays | Index reads and writes are bounds-checked; a write beyond `length` is a range error, not an append (`push`/`unshift` grow). `at(-1)` reads from the end. |
| Strings | UTF-8, but `length`, indexing, iteration and position methods count code points. |
| Exceptions | `throw` accepts any value; runtime faults (range, bad operand, ownership) are not catchable. |
| JS habits that still hold | `===`, `??`, `?.`, `...`, destructuring, arrows, template literals, `try/catch/finally`, getters/setters, `async`/`await`, regex literals, `Map`/`Set` (SameValueZero keys), `JSON`, `Math`, `Object.keys`, `Array.from`, `setTimeout`/`setInterval`. |

### 3.2 Lexical structure and types

- Source is UTF-8; statements end with `;`; comments are `// …` and `/* … */`.
- A file is a module; its top level may use `await` and `export`.
- Contextual modifiers and operator words may name variables and properties.

**Keywords** (the 31 reserved words):

```
async  await    break    case     catch    class    const    continue
do     else     export   false    finally  fn       for      if
import in       let      new      null     of       return   super
switch          throw    true     try      undefined while    yield
```

`fn` declares functions (`function` is not a keyword in a program). `of`/`in` iterate; `yield`/`await` suspend; `super` calls a parent constructor or method.

**Primitive types** (the width names, `char`, `cstring` and `ptr` are unreleased — `main` only):

| Type | Meaning |
| --- | --- |
| `i8 u8 i16 u16 i32 u32 i64 u64 f64` | fixed-width numbers; `f64` is the only float. |
| `char` | one Unicode scalar; a subtype of `string`. |
| `string` | UTF-8 text counted in code points. |
| `bool`, `boolean` | the same type, two spellings. |
| `void`, `null`, `undefined` | no value; `null` and `undefined` are values and annotations. |
| `any`, `unknown` | opt out of checking; narrow `unknown` before use. |
| `T[]`, `[A, B]` | array of `T`; fixed tuple (a tuple is an array). |
| `A \| B` | union. |
| `fn`, `(a: T) => R` | any function, or that signature. |
| `Record<K, V>` | index signature: any key reads/writes `V`; a missing key reads `undefined`. |
| class, interface, enum, `type` alias | nominal class, structural contract, enum, alias. |
| `cstring`, `ptr` | C interop: NUL-terminated buffer, opaque address. |

Annotations are checked at every boundary: `let`/`const`, parameters, returns, assignments, typed array elements, fields, and calls through a function-typed variable. `as T` asserts a type: trusted for a class or interface, enforced for the numeric types, `string` and `boolean`.

Narrowing: `if (kind x === "string")` gives `x: string`, `x is C` gives `C`, `"k" in x` gives key `k`, `x !== null`/`x != null` removes nullish members, `&&` narrows its right operand, and a branch that never falls through (`if (!x) return;`) narrows the rest of the block.

```tandem
interface Sized { size(): f64; }

class Team implements Sized {
  name: string = "team";
  size(): f64 { return 1; }
}

const sample: any = new Team();
const s: Sized = sample;
println(s.size(), s is Team);
```

```tandem
type Id = string | f64;
enum Color { Red, Green = 5, Blue }   // 0, 5, 6
const c: Color = Color.Blue;           // a bare number is not a Color
const cfg = JSON.parse('{"n":1}') as Record<string, any>;
println(c, Color[5], String(c), cfg["n"]);   // 6 Green Blue 1
```

### 3.3 Numbers

An arithmetic operator on two widths answers:

1. `f64` if either side is `f64` (or not a named numeric type).
2. The wider width when both have the same signedness.
3. Otherwise the signed width that holds both: `u8`+`i8` → `i16`, `u16`+`i16` → `i32`, `u32`+`i32` → `i64`.
4. `u64` with a signed integer has no wider integer, so it answers `f64`.

`/` answers `f64` for every operand. `Math` takes and answers `f64`. Comparisons answer `boolean`. There is no `f32` and `number` is not a type name on `main` (the 4.13.0 release has only `number`).

```tandem
let a: i8 = 127;
let b: i64 = a + 1;            // i8 + i64 -> i64, 128
let half: f64 = 7 / 2;         // 3.5
let letter: char = "é";
let small: u8 = 255;
let wide: i64 = small + 100;   // u8 + i64 -> i64, 355 (arithmetic does not wrap)
let ratio: f64 = wide + 0.5;   // i64 + f64 -> f64
println(b, half, letter, wide, ratio);
```

Legal, but the values that cross a typed boundary are checked:

```tandem
let n: u8 = 255;
let x: i64 = 9007199254740992;
let pair: u8 = 3;
let sum: i64 = pair + 4;
```

```tandem-refused
let n: u8 = 256;   // Type error: 'n' expects u8 but the value 256 is out of range
```

```tandem-refused
let x: i64 = 7 / 2;   // Type error: 'x' expects i64 but the value 3.5 is out of range
```

```tandem-refused
let c: char = "ab";   // Type error: 'c' expects char but the text is 2 code points
```

### 3.4 Declarations and expressions

```tandem
let count: f64 = 0;                   // annotation optional; widened from the initialiser
const label: string = "items";
let id: f64 | string = 7;             // union
let xs: f64[] = [1, 2, 3];            // array
let pair: [string, f64] = ["a", 1];   // tuple
let f: (a: f64) => f64 = n => n + 1;  // function type
let g: fn = n => n;                   // any function
let nothing: any = null;
const { x, y: renamed, z = 0 } = { x: 1, y: 2 };  // object destructuring
const [first, , third, ...rest] = xs;              // array destructuring
const budget = 1_000_000;
println(count, label, id, pair, f(1), g(2), nothing, x, renamed, z, first, third, rest.length, budget);
```

- `let` and `const`; `const` cannot be reassigned. An unannotated `let` takes its type from writes and may stay dynamic.
- Destructuring reads any iterable (array, string by code point, Map, Set, generator, `iterate()`), pulls only the slots it names, binds `undefined` for missing slots, and applies defaults. `const [a, b = 10] = [1]` gives `1` and `10`. Rest binds an array (or object) of the rest.
- An object literal has an exact structural type: reads are typed and adding an undeclared property is an error. `o["k"]` indexes by string; `{ ...a, b: 1 }` spreads; `{ x }` is shorthand. Use `any` for a dynamic bag.

```tandem
const point = { x: 1, y: 2 };
point.x = 5;
const tagged = { ...point, z: 3 };
const maybe: any = { a: 1 };
const v = maybe.a ?? 0;        // nullish fallback
const w = maybe?.a;            // undefined when absent
const has = "a" in maybe;      // property/key test
delete tagged.x;               // remove a property
println(point["x"], tagged.z, v, w, has);
```

Operators, with standard JavaScript precedence: `+ - * / %`, `< <= > >= == != === !==`, `&& || !`, `??`, `? :`, `?.` `?.[]` `?.()`, `= += -= *= /= %=`, `++ --`, `in`, `delete`, `...`. Bitwise `& | ^ ~ << >> >>>` are 32-bit. `+` with a string concatenates using the `String(v)` rules (a class's own `toString()` wins).

Regular expression literals `/pattern/flags` accept flags `g i m s u y`, support character classes, groups (capturing and named), alternation, anchors, word boundaries, greedy/lazy quantifiers, numbered and `\k<name>` backreferences, lookahead/lookbehind and Unicode property escapes (`\p{L}`, `\p{gc=Lu}`). A regexp has `source flags lastIndex global ignoreCase multiline dotAll sticky unicode` and methods `test exec match matchAll replace split toString`; string methods accept one in `replace`, `replaceAll`, `split`, `match`, `matchAll`.

```tandem
const date = /^(\d{4})-(\d{2})-(\d{2})$/;
if (date.test("2026-12-11")) {
  const m = date.exec("2026-12-11");
  println(m[0], m[1], m[2], m[3]);
}
println("a1 b2".replace(/(\w)(\d)/g, "$2$1"));   // 1a 2b
println("a-b-c".split(/-/).join(","));
```

Template literals are backtick strings: `${expr}` interpolates any value by `String`, newlines are kept, and escapes are `\n \t \r \0 \e \xNN \uNNNN \u{NNNNNN} \\ \` \$`.

```tandem
const name = "world";
const n = 2;
println(`hello ${name}, ${n + 1} lines
in one template`);
```

### 3.5 Functions

```tandem
fn add(a: f64, b: f64): f64 { return a + b; }
const mul = (a: f64, b: f64): f64 => a * b;
const square = n => n * n;                       // one parameter, no parens
fn greet(name: string, greeting: string = "Hello"): string {
  return greeting + ", " + name;
}
fn tag(label: string, suffix?: string): string { // optional parameter
  return suffix === undefined ? label : label + suffix;
}
fn total(...values: f64[]): f64 {                // rest parameter
  let sum = 0;
  for (const v of values) { sum += v; }
  return sum;
}
class Point { x: f64 = 0; y: f64 = 0; }
fn dist({ x, y }: Point): f64 { return Math.abs(x) + Math.abs(y); }
fn head([first, ...rest]: f64[]): f64 { return first; }
println(add(1, 2), mul(2, 4), square(5), tag("x"));
println(greet(greeting: "Hi", name: "Ada"));     // named arguments after positional
println(total(...[1, 2, 3]), dist(new Point()), head([9, 8]));
```

- Function declarations are hoisted within their block (mutual recursion works). A named function expression (`fn self(n) { … }`) can call itself. A return type may be omitted and inferred from the returned expressions.
- Named arguments may follow positional ones. A callback may declare fewer parameters than its function type passes; the extra arguments are ignored.
- A parameter may be a destructuring pattern in any parameter list (fn, arrow, method, constructor); it is typed by its annotation, or inferred from call sites, and binds `let` names. A rest parameter and an optional parameter cannot be patterns.
- Generics: `fn id<T>(x: T): T`, `T extends f64`, inference from call arguments or explicit (`id<f64>(3)`); generic arrows `<T>(x: T): T => x`; generic classes and interfaces (§3.7).
- Every statement ends with `;`; blocks use braces.

### 3.6 Control flow, exceptions, defer

```tandem
let x = 3;
if (x > 0) { println("pos"); } else if (x < 0) { println("neg"); } else { println("zero"); }
const sign = x > 0 ? "pos" : "neg";
while (x > 0) { x--; }
do { x++; } while (x < 2);
for (let i = 0; i < 3; i++) { println(i); }
const items = [1, 2, 3];
for (const item of items) { println(item); }
const obj = { a: 1, b: 2 };
for (const key in obj) { println(key); }          // own keys; instance fields included
switch (x) {
  case 0: println("none"); break;
  case 1:
  case 2: println("one or two"); break;
  default: println("many");
}
outer: for (const row of [[1, 2], [3, 4]]) {
  for (const cell of row) { if (cell === 2) { break outer; } println(cell); }
}
```

- `break`/`continue` leave or resume the innermost loop or `switch`; with a label they name the enclosing loop, and a label must name one.
- Walkable for `for..of`, spread and array patterns: array, string (by code point), Map (entries), Set, coroutine, iterator, or an instance of a class declaring `iterate(): any` (returning anything walkable). A value that cannot be walked stops with `is not iterable`.
- `switch` cases fall through until `break`.
- `try { } catch (e) { } finally { }`: `throw` accepts any value, `catch` may omit its parameter, `finally` runs on every exit (including `return`/`break`/`continue`) and a `return`/`throw` inside it overrides the exit. Runtime faults are not catchable.
- `defer stmt;` or `defer { … }` runs at the exit of its block, on every path, in reverse order of registration. A `defer` runs only when its statement was reached.

```tandem
class Countdown {
  from: f64;
  constructor(self: Countdown, n: f64) { self.from = n; }
  iterate(self: Countdown): any { return [self.from, self.from - 1]; }
}
for (const n of new Countdown(2)) { println(n); }   // 2, then 1
```

```tandem
class NotFound extends Error {
  path: string;
  constructor(self: NotFound, path: string) {
    super("no such file: " + path);
    self.path = path;
  }
}
try {
  throw new NotFound("/etc/motd");
} catch (err) {
  if (err is Error) { println(err.name); }       // NotFound
  if (err is NotFound) { println(err.path); }    // narrowed
  println(String(err));                          // NotFound: no such file: /etc/motd
} finally {
  println("always runs");
}
```

`Error` is the one built-in error class: `new Error(message?)` has fields `message`, `name`, `stack`, `cause`; `.name` defaults to the class constructed; `String(e)`, `e + ""`, `println(e)` and an uncaught report all give `Name: message`; `Error.isError(v)` tests one. Subclasses: `TypeError RangeError SyntaxError ReferenceError EvalError URIError AggregateError`. A caught bare value is exactly what was thrown.

```tandem
fn withBuffer(): f64 {
  const buf = memory.alloc(8);
  defer memory.free(buf);          // runs on return, throw or normal exit
  memory.write(buf, 0, 65);
  return memory.read(buf, 0);
}
println(withBuffer());
```

### 3.7 Classes, interfaces, generics

```tandem
interface Named { name(): string; id?: f64; }   // method contract + optional field

abstract class Shape implements Named {
  static count: f64 = 0;                        // static field
  nameText: string = "shape";
  constructor(self: Shape, n: string) { self.nameText = n; Shape.count++; }
  abstract area(self: Shape): f64;              // no body; subclasses must implement
  name(self: Shape): string { return self.nameText; }
  get label(self: Shape): string { return "[" + self.nameText + "]"; }
  set label(self: Shape, v: string) { self.nameText = v; }
  describe(self: Shape): string { return self.name() + ": " + self.area(); }
  static make(): Shape { return new Rect(1, 1); }
}

class Rect extends Shape {
  w: f64;
  h: f64;
  constructor(self: Rect, w: f64, h: f64) {
    super("rect");                              // must be the first statement
    self.w = w;
    self.h = h;
  }
  area(self: Rect): f64 { return self.w * self.h; }
  describe(self: Rect): string { return super.describe() + "!"; }
}

const r = new Rect(2, 3);
const named: Named = r;
println(r.label, r.describe(), named.name(), r is Shape, Shape.count);
```

- The receiver is an **ordinary first parameter typed as the declaring class**; the call site omits it and the body reaches members through its name (`self` by convention). There is no `this`/`super.field` keyword form. A member whose first parameter is not the declaring class binds no instance. A nested function inside a method does not see the receiver unless it takes it as a parameter.
- Fields have an optional type and initialiser; initialisers run in declaration order before the constructor body (after `super(...)`). A class with no constructor gets an empty one; a derived class without one forwards all arguments to its parent.
- A method call is direct unless some class in the program overrides it, then it dispatches on the instance's class. `abstract` classes cannot be instantiated; concrete classes must implement every inherited abstract method.
- `private`, `protected`, `public` (default) control fields, methods, accessors and constructors; a member implementing an interface must be public. A subclass may shadow a field (both slots exist).
- Classes may be declared inside functions/blocks and capture that scope. Methods may be `async`, generators (`*name()`), or taken as values (`const f = r.area;`). `String(instance)` calls a user `toString()`; `JSON.stringify` writes the fields.
- An interface is a compile-time contract (`implements` checks every member and its type) and a run-time check for interface-typed values: a matching class instance or object literal carrying the declared members passes, an optional member may be absent, and a `method` member may be a field holding a function.
- Generics: functions, methods, classes and interfaces take type parameters, erased at run time; they are inferred from arguments or written explicitly; members of a generic class are typed through the receiver's arguments; base clauses carry them (`extends Base<f64>`, `implements Has<string>`).

```tandem
fn id<T>(x: T): T { return x; }
class Box<T> {
  value: T;
  constructor(self: Box<T>, v: T) { self.value = v; }
  get(self: Box<T>): T { return self.value; }
  map<U>(self: Box<T>, f: (v: T) => U): Box<U> { return new Box<U>(f(self.value)); }
}
interface Pair<A, B> { first: A; second: B; }
const b: Box<f64> = new Box<f64>(1);
const c = new Box("hi");
println(id<f64>(3), b.map((n: f64): string => String(n)).get(), c.get());
```

### 3.8 Coroutines and async

```tandem
fn* counter(limit: f64) {                // generator
  let i = 0;
  while (i < limit) { yield i; i++; }
}
fn* twice(): any { yield* counter(2); }  // delegate
const c = counter(3);
println(c.next(), c.send("ignored"), c.done);
for (const v of twice()) { println(v); }
println([...counter(2)].length);
```

- `fn*` declares a generator; `yield v` suspends and yields; `yield* other` delegates. Handles have `next()`, `send(v)`, `return(v)`, and `done`; `next()` answers `{ value, done }`. Generators are walkable.

```tandem
async fn value(id: f64): string { await delay(1); return "v" + id; }
const both = await Promise.all([value(1), value(2)]);
const settled = await Promise.allSettled([value(3)]);
const first = await Promise.race([value(4)]);
const ok = await Promise.any([value(5)]);
const { promise, resolve, reject } = Promise.withResolvers();
resolve(1);
println(await promise, both.length, settled.length, first, ok);
async fn* ticker(n: f64) { for (let i = 0; i < n; i++) { yield i; } }
for await (const v of ticker(2)) { println(v); }
```

- `async fn` returns a promise; `await` waits; top-level `await` is allowed in any module. A `Promise` has `then`, `catch`, `finally`; statics are `all`, `allSettled`, `race`, `any`, `try`, `withResolvers`, `resolve`, `reject`.
- `async fn*` declares an async generator; `for await (… of …)` drives it (arrays and strings work there too).
- `delay(ms)` is a built-in promise. `setTimeout(fn, ms, ...args)` / `setInterval(fn, ms, ...args)` return numeric ids for `clearTimeout`/`clearInterval`; timers keep the loop alive and share `delay`'s heap ordered by deadline.
- A running program has one event-loop thread and never runs Tandem code on another; coroutines run on their own stacks, so `yield` and `await` are single runtime calls rather than a state machine. An exception escaping an async function rejects its promise, and awaiting it re-raises.

### 3.9 Strings, arrays, collections, Builder

Strings are UTF-8; `length`, indexing, iteration and position-taking methods count **code points**. Methods: `toUpperCase toLowerCase trim trimStart trimEnd slice substring substr includes startsWith endsWith indexOf lastIndexOf split charAt charCodeAt replace replaceAll repeat concat at padStart padEnd match matchAll search normalize isWellFormed toWellFormed toString valueOf`. Extra string calls: `byteLength()` (bytes), `codePoints()`, `codePointAt(i)`, `graphemes()` (UAX #29 clusters). Case conversion covers ASCII, Latin-1, Latin Extended-A, Greek and Cyrillic.

```tandem
const s = "héllo";
println(s.length, s.byteLength(), s.toUpperCase());   // 5 6 HÉLLO
println(s.codePointAt(1), s.at(-1), s.slice(0, 2));
println(`hi ${s}`.length, "abc".padStart(5, "."));
```

Arrays have: `push pop shift unshift map filter reduce reduceRight forEach join includes indexOf lastIndexOf slice concat sort reverse find findIndex findLast findLastIndex some every at flat flatMap fill splice copyWithin toString toLocaleString toSorted toReversed toSpliced with`. `sort` sorts in place (`a, b => number` comparator optional); `toSorted`, `toReversed`, `toSpliced`, `with` return new arrays. Callbacks are Tandem functions. `Array.isArray`, `Array.from`, `Array.fromAsync`, `Array.of` are statics.

```tandem
const xs = [3, 1, 2];
xs.push(4);
xs.unshift(0);
println(xs.length, xs.at(-1), xs.slice(1, 3).join(","));
println(xs.map((n: f64): f64 => n * 2).filter((n: f64): boolean => n > 2).join(","));
println(xs.toSorted().join(","), xs.toSorted().includes(2));
```

`Map<K, V>` / `Set`: any value can be a key under SameValueZero (NaN equals NaN, -0 equals 0, objects by identity); insertion order; `Map` has `get set has delete clear keys values entries forEach size` and the static `Map.groupBy`; `Set` has `add has delete clear values keys entries forEach size union intersection difference symmetricDifference isSubsetOf isSupersetOf isDisjointFrom`; both are walkable.

```tandem
const m = new Map<string, f64>();
m.set("a", 1);
m.set("b", 2);
for (const [k, v] of m) { println(k, v); }
const set = new Set([1, 2, 2]);
set.add(3);
println(m.get("a"), m.size, set.size, set.has(2), [...set.union(new Set([4]))].join(","));
```

`Builder` is the growable text buffer — use it to build text in a loop; `append(s)` answers the builder, `clear()`, `len()` (code points), `toString()` (non-destructive), `take()` (hands the text over and resets).

```tandem
const b = new Builder();
b.append("ab").append("cd");
println(b.len(), b.toString());
const text = b.take();
println(text, b.len());
```

`TOON` is the preferred default document format: `TOON.stringify(value, options?)` and `TOON.parse(text, options?)` round-trip the JSON data model in line-oriented TOON text (indent, tabular arrays) for prompts, configs, fixtures and anything an LLM reads; malformed text throws a `toon:` error. Use `JSON` at a JavaScript boundary; inside Tandem, reach for TOON first (docs/formats.md).

```tandem
const text = TOON.stringify({
  users: [
    { id: 1, name: "Ada", role: "admin" },
    { id: 2, name: "Bob", role: "user" },
  ],
});
println(text);
const doc = TOON.parse(text);
println(doc.users[1].name);   // Bob
```

Numbers have `toFixed digits`/`toString(radix?)`/`toPrecision`/`toExponential`/`valueOf`; booleans have `toString`/`valueOf`.

```tandem
println((255).toString(16), (3.14159).toFixed(2));
```

### 3.10 Modules

Every file is a module. Top-level declarations can be exported; paths are relative to the importing file and `.tdm` is added when an extension is absent.

```tandem
// library file (write as lib/geometry.tdm)
export const PI: f64 = 3.14159;
export fn area(r: f64): f64 { return PI * r * r; }
export class Vec { x: f64 = 0; }
export let made = 0;
export type Id = f64;
export default fn version(): string { return "1.0"; }
```

```tandem
import version from "./lib/geometry.tdm";       // default export
import { area, Vec } from "./lib/geometry.tdm"; // named exports
import { area as circleArea } from "./lib/geometry.tdm";
import * as geo from "./lib/geometry.tdm";      // namespace object
import "./lib/geometry.tdm";                    // side effects only
export { Vec };                                 // re-export an import
export { area } from "./lib/geometry.tdm";
export * from "./lib/geometry.tdm";             // every named export except default
export * as geo2 from "./lib/geometry.tdm";
const mod = await import("./lib/geometry.tdm"); // dynamic: a promise of the namespace
```

- Each module is compiled once and initialised once, in dependency order, before the importer runs; cycles are allowed. A namespace object is a plain object; exported `let` bindings are live (a module and its importers see the same variable).
- An exported type alias is a name, not a value: usable in annotations (`import { Id }`, `geo.Id`), refused as a value.
- An imported name and a declared name share one scope, so importing a duplicate is an error; `as` keeps both. Private names never cross modules.
- Dynamic `import(expr)` resolves a literal at compile time and any expression against modules in the program; an unknown path rejects with `Cannot find module '…'`.
- Packages: a directory with `package.tdm` (`name = "…"`, `entry = "…"`, `deps = […]`); `tandem pkg <dir>` prints the load order, and `tandem run/build/check <dir>` use the entry. There is no registry, no network and no version solving.
- A **bare** specifier (no `/`, not starting with `.`) names an installed package: its `entry` from `package.tdm` under `$LOKI_PREFIX/lib/<name>` (`$HOME/.loki` when unset), else `vendor/<name>/` or `<name>/` beside the importer walking upward. A bare `deps` entry resolves by the same rule, so `import { connect } from "redis"` and `deps = ["redis"]` name the same package; a path specifier or `deps` entry stays relative to the importer or package. A missing package error lists the places searched and the install command (`docs/modules.md`).

```
project/
  vendor/redis/package.tdm    name = "redis"
                              entry = "src/lib.tdm"
  app/package.tdm             deps = ["redis"]
  app/src/main.tdm            import { connect } from "redis";
```

### 3.11 Memory and ownership

Values are collected automatically (conservative mark-and-sweep); `memory.collect()` forces a collection, `memory.liveBytes()` and `memory.stats()` report. Manual buffers are separate: `memory.alloc(size)`, `memory.free(buf)`, `memory.read`, `memory.write`, `memory.readString`, `memory.writeString`, `memory.size`, plus `memory.collect`, `memory.liveBytes`, `memory.stats` (fields `allocs bytes gcRuns gcFreed live peak blockLookups blockLookupScan`). Manual buffer accesses are checked: `Use after free`, `Double free`, out-of-bounds offsets.

A manual buffer has one owner: storing it in another variable, passing it to a Tandem function or returning it **moves** it and the source cannot be used again (`Use after move`). Builtins and host methods borrow. `&buf` is a shared borrow (caller keeps ownership), `&mut buf` an exclusive borrow; moving or freeing while borrowed is an error. Lifetimes are lexical. The collector's design, accounting and alternatives are in `docs/memory-management.md`; buffer ownership in `docs/borrow-checking.md`.

```tandem
const buf = memory.alloc(64);
memory.writeString(buf, 0, "hello");
println(memory.readString(buf, 0, 5), memory.size(buf));   // hello 64
memory.free(buf);
```

### 3.12 Exact compiler diagnostics

| Code | Compiler says |
| --- | --- |
| `let n: u8 = 256;` | `Type error: 'n' expects u8 but the value 256 is out of range` |
| `let x: i64 = 7 / 2;` | `Type error: 'x' expects i64 but the value 3.5 is out of range` |
| `let c: char = "ab";` | `Type error: 'c' expects char but the text is 2 code points` |
| `this.x` in a method | `'this' is not a keyword in tandem: a class member names its receiver as its first parameter, 'fn area(self: Shape)', and the body writes 'self'` |
| `let x = 1; x = 2;` | `Cannot assign to const 'x'` |
| unknown name | `Undefined variable 'nope'` |
| `let n: number = 1;` | `Unknown type 'number'` (same for `f32`) |
| `f(1, 2)` on a 1-param fn | `'f' expects at most 1 argument but got 2` |
| `new Shape()` on an abstract class | `Cannot instantiate abstract class 'Shape'` |
| `p.x = "s"` on a `f64` field | `Type error: field 'x' of class 'P' expects f64 but got string` |
| `let xs = [1]; const bad: any = xs; xs.padStart(2)` at run time | `Type error: array has no method 'padStart'` |
| `for (const x of 5)` | `Type error: number is not iterable` |
| `xs[5]` on a 3-element array | `Range error: array index 5 is out of bounds for an array of length 3` |
| moving a manual buffer twice | `Use after move: 'buf' has already been moved` |
| freeing a manual buffer twice | `Double free: 'buf' has already been freed` |
| uncaught `throw` | `file.tdm:3:3: Uncaught exception: <value>`, exit status 1 |
| unbounded recursion | `file.tdm:12:5: Stack overflow`, exit status 1 |

`tandem check` reports compile-time diagnostics without writing or linking; runtime faults carry `file:line:col:`.

### 3.13 Standard library index

Built-in functions and globals: `print`, `println`, `delay(ms)`, `assert(cond, msg?)`, `Number(x)`, `String(x)`, `Boolean(x)`, `parseInt(text, radix?)`, `parseFloat(text)`, `RegExp(pattern?, flags?)`, `RegExp.escape(s)`, `structuredClone(v)`, `encodeURI`, `encodeURIComponent`, `decodeURI`, `decodeURIComponent`, `setTimeout(fn, ms, ...args)`, `setInterval(fn, ms, ...args)`, `clearTimeout(id)`, `clearInterval(id)`, `String.fromCharCode(...)`, `String.fromCodePoint(...)`, `String.raw(strings, ...)`, `Number.isInteger/isFinite/isNaN/isSafeInteger(x)`, `cstr(s)`, `cstrText(c)`, `cstrFree(c)`, `argv: string[]`, `env` (`get(name)`, `has(name)`, `all()`, and `env.HOME`).

| Object | Surface |
| --- | --- |
| `Math` | `floor ceil round trunc abs sqrt pow max min random sign log log2 log10 log1p exp expm1 sin cos tan asin acos atan atan2 sinh cosh tanh asinh acosh atanh cbrt hypot fround imul clz32 f16round`; `PI E LN2 SQRT2` |
| `JSON` | `stringify(value, replacer?, space?)`, `parse(text)` |
| `Object` | `keys values entries hasOwn assign fromEntries groupBy getOwnPropertyDescriptor getOwnPropertyDescriptors getOwnPropertyNames is isFrozen isSealed isExtensible` |
| `Array` | `isArray from fromAsync of` |
| `Promise` | `all allSettled race any try withResolvers resolve reject`; instance `then catch finally` |
| `Date` | `new Date()`, `new Date(ms)`, `new Date(isoText)`, `new Date(y, m, d?, h?, mi?, s?)` (local time; max six components); statics `now parse UTC toISOString iso monotonicMs duration since`; getters `getTime valueOf getTimezoneOffset getFullYear getMonth getDate getDay getHours getMinutes getSeconds getMilliseconds` and `getUTC*` twins; setters `setTime setFullYear setMonth setDate setHours setMinutes setSeconds setMilliseconds` and `setUTC*` twins; `toISOString toString toUTCString toGMTString toJSON toDateString toTimeString format formatUtc` |
| `Builder` | `append(s) clear() len() toString() take()` |
| `Error` | `new Error(message?, options?)`, fields `message name stack cause`, `toString()`, `Error.isError(v)`; subclasses `TypeError RangeError SyntaxError ReferenceError EvalError URIError AggregateError` |
| `Map` / `Set` | see §3.9 |
| `RegExp` | `test exec match matchAll replace split toString`; fields `source flags lastIndex global ignoreCase multiline dotAll sticky unicode` |
| `memory` | `alloc free read write readString writeString size collect liveBytes stats` |
| `crypto` | `md5 sha1 sha256 sha512 hash hmac pbkdf2 pbkdf2Sync hkdfSync randomBytes randomHex randomInt uuid randomUUID aesEncrypt aesDecrypt equal timingSafeEqual getHashes getFips setFips` |
| `base64` | `encode decode encodeUrl decodeUrl` |
| `gzip`, `zlib` | `gzip.compress/decompress`; `zlib.deflate inflate deflateRaw inflateRaw deflateSync inflateSync deflateRawSync inflateRawSync gzipSync gunzipSync crc32 crc32c` |
| `stream` | `reader writer read write flush close` |
| `tar`, `zip` | `read write count entry data find close` |
| `lz4`, `snappy`, `zstd`, `xz`, `crush` | `compress decompress` |
| `TOON`, `csv`, `toml`, `cbor`, `msgpack`, `yaml`, `proto`, `md` | `TOON.parse/stringify` (preferred default document format, `indent` 1–16, `delimiter` `,` `\t` `\|`), `csv.parse/stringify`, `toml.parse`, `cbor.encode/decode`, `msgpack.encode/decode`, `yaml.parse`, `proto.encode/decode`, `md.toHtml` |
| `fs` | sync calls with `*Sync` aliases and promise forms (`fs.promises.*` / `*Async`): `readFile readFileBytes writeFile appendFile exists stat lstat access mkdir mkdtemp mkstemp readdir rmdir rm unlink rename copyFile cp realpath readlink symlink link chmod chown lchown utimes lutimes truncate`; descriptors: `open close read readBytes write fstat fsync fdatasync ftruncate fchmod fchown futimes lseek`; plus `fchmodSync futimesSync lutimesSync statfs readv writev glob constants watch watchRead watchClose`; constants `fs.O_RDONLY O_WRONLY O_RDWR O_CREAT O_TRUNC O_NOFOLLOW S_IRWXU R_OK COPYFILE_EXCL` etc. Node-style errors (`ENOENT: …`) |
| `path` | `join resolve basename dirname extname normalize relative isAbsolute sep delimiter` |
| `url` | `parse format encode decode encodeComponent decodeComponent searchParams pathToFileURL fileURLToPath` |
| `URLSearchParams` | `new URLSearchParams(text?)`, `append get getAll set delete has keys values entries forEach toString size` |
| `net` | `listen accept connect send recv sendBytes recvBytes close localPort setTimeout udpBind udpConnect udpSend udpRecv udpSendBytes udpRecvBytes resolve resolveMx resolveTxt resolveSrv shutdown peerAddress localAddress setBroadcast isIP isIPv4 isIPv6 available isConnected socketType listenUnix connectUnix noDelay setNoDelay keepAlive setKeepAlive ttl setTtl recvBuffer sendBuffer setRecvBuffer setSendBuffer` (sockets are f64 descriptors, non-blocking, 30 s default timeout) |
| `http` | `request get post put patch delete head listen serve serveOnce urlEncode urlDecode statusText validateHeaderName validateHeaderValue isValidHeaderName isValidHeaderValue dateHeader parseDateHeader parseCookie header parseSetCookie formatSetCookie`; requests take `(url, headers?, body?, options?)` and return `{ status statusText headers body url alpn }`; `https`/`wss` use system OpenSSL |
| `ws` | `connect accept send sendBinary recv ping close isOpen` |
| `h2` | `connect request read close` |
| `dns` | `lookup lookupAsync reverse reverseAsync getServers getDefaultResultOrder setDefaultResultOrder lookupService` |
| `os` | POSIX/host surface: `getpid getppid getuid geteuid getgid getegid getgroups getlogin uname hostname cwd chdir getenv setenv unsetenv clearenv environ loadEnvFile homedir tmpdir uptime loadavg totalmem freemem cpus availableParallelism cpuUsage memoryUsage hrtime endianness type machine kernelRelease kernelVersion exit abort kill raise signal onSignal offSignal getrlimit setrlimit getrusage spawn exec execFile execSync spawnSync wait waitpid pipe dup dup2 close setTitle emitWarning nextTick onExit isatty ttyname getpwnam getpwuid getgrnam getgrgid` (full list in `docs/os.md`) |
| `process` | `exit cwd chdir kill spawn wait poll exec signalName signalNumber` |
| `log` | `debug info warn error setLevel level setFormat setOutput` |
| `unicode` | `normalize lower upper fold equalFold width truncate` |
| `terminal` | `size columns rows isTTY` |
| `tui` | `start stop attached size resize clear text box cursor present feed key mouse restore` |
| `image` | `decode decodeFile format info size width height create fromRGBA toRGBA getPixel setPixel fill resize crop encode save` |
| `canvas` | `new width height toImage encode getPixel setPixel save restore translate scale rotate transform setTransform setFill setStroke linearGradient radialGradient setLineWidth setLineJoin setLineCap setMiterLimit setGlobalAlpha beginPath moveTo lineTo quadTo cubicTo arc ellipse closePath rect roundRect fill stroke clip fillRect strokeRect clearRect drawImage loadFont fontInfo fonts setFont setTextAlign setTextBaseline measureText fillText strokeText` |
| `sqlite` | `open openWith close exec prepare bind bindCount step reset column columnCount columnName columnType columnDeclType columnBlob finalize lastInsertRowid changes errmsg errorCode errorName available version` |
| `dyn` | `open sym value libs` |
| `env`, `argv` | built-in host values: `env` is an object of environment strings; `argv` is the program's arguments |

One call form per host object: `cbor.encode(v)`, `crush.compress(s, name?)`, `csv.parse(s)`, `gzip.compress(s)`, `log.info(m)`, `md.toHtml(s)`, `msgpack.encode(v)`, `proto.encode(v, schema)`, `crush.compress(s, name?)`, `snappy.compress(s)`, `stream.reader(fd)`, `tar.read(b)`, `toml.parse(s)`, `unicode.normalize(s, "NFC")`, `ws.connect(url)`, `xz.compress(s)`, `yaml.parse(s)`, `zip.read(b)`, `zlib.deflate(s)`, `zstd.compress(s)`.

Start-up `.env`: a program loads `<cwd>/.env`, then the project root's `.env` (nearest ancestor holding `package.tdm`, else `.git`), before its first statement; `env.get(name)`, `env.has(name)`, `env.all()` and `env.NAME` read those values. A real environment variable wins over the file, the values are never `setenv`'d into children, `.env.example` and other `.env.*` files are not loaded, and a malformed line is skipped silently. `os.loadEnvFile(path?)` loads a file on demand (`docs/os.md`).

Notes on SQL, Postgres, Mongo, KV and the SQLite driver live in `docs/` (`sql.md`, `sqlite.md`, `pg.md`, `mongo.md`, `kv.md`); `sqlite` is the built-in object listed above. SQL keywords are upper case in every statement Tandem sends through `lib/sql` or `sqlite.*`: `select name from users` is refused before the engine parses it (`SqlError: KEYWORD_CASE SQL keywords are upper case: write 'select' as 'SELECT'`); string literals, quoted identifiers and comments are free text (`docs/sql.md`).

Tandem-source libraries live in the repo and are imported by relative path:

| Module | Surface |
| --- | --- |
| `lib/db/db.tdm` | `db.table(conn, name)` → `create createMany find findOne update remove` over a closed filter (`eq ne lt lte gt gte atLeast atMost in like not`, `or`, `not`); compiled to quoted upper-case SQL with bound placeholders, no joins/aggregates/migrations/raw fragments; pure `compileFind` etc. answer `{ sql, params }` (`docs/db-api.md`) |
| `std/web/router.tdm` | `new Router()` with `get post put patch delete head options add(method, pattern, handler)`; patterns are literal segments, `:name` (one segment) and trailing `*rest`; handler `(req, ctx) => answer` with `ctx.params` Map, `ctx.route method path`; `use((req, next) => answer)` middleware wraps every route and the 404/405/OPTIONS answers; 405 carries `Allow`, `OPTIONS` answers 204, `notFound(handler)`; sits on `std/net/http.tdm` (`docs/web-router.md`) |

## 4. Worked examples

Each block compiles and was run on `main`; the comment is the printed output.

### Hello world

```sh
tandem run hello.tdm
```

```tandem
println("hello, Tandem");   // hello, Tandem
```

### A class from the README

```sh
tandem run order.tdm
```

```tandem
class Order {
  items: string[] = [];
  total: f64 = 0;

  add(self: Order, name: string, price: f64): void {
    self.items.push(name);
    self.total += price;
  }

  get count(self: Order): f64 { return self.items.length; }
}

const order = new Order();
order.add("book", 30);
order.add("lamp", 62);
println(order.count + " items, total " + order.total);   // 2 items, total 92
```

### A typed function with an integer width, and the overflow error

```sh
tandem run widths.tdm
tandem check overflow.tdm   # exit 1
```

```tandem
fn double(n: i16): i32 { return n * 2; }
let big: u8 = 255;
println(double(10), big + 1);   // 20 256
```

```tandem-refused
let n: u8 = 256;
```

`tandem check` on that second file prints `Type error: 'n' expects u8 but the value 256 is out of range` and exits 1. The value is checked where it crosses into `u8`; the same arithmetic into an `i64` (`let sum: i64 = big + 1;`) is accepted.

### A coroutine

```sh
tandem run countdown.tdm
```

```tandem
fn* countdown(n: f64) {
  let i = n;
  while (i > 0) { yield i; i--; }
}
for (const v of countdown(3)) { println(v); }   // 3, 2, 1 (one per line)
```

### Async and promises

```sh
tandem run fetch.tdm
```

```tandem
async fn label(id: f64): string {
  await delay(1);
  return "item " + id;
}
const both = await Promise.all([label(1), label(2)]);
println(both.join(", "));   // item 1, item 2
```

### Standard library: Builder and Map

```sh
tandem run builder.tdm
tandem run counts.tdm
```

```tandem
const b = new Builder();
for (const word of ["alpha", "beta", "gamma"]) {
  if (b.len() > 0) { b.append(", "); }
  b.append(word);
}
println(b.toString(), b.len());   // alpha, beta, gamma 18
```

```tandem
const counts = new Map<string, f64>();
for (const word of "the cat and the hat".split(" ")) {
  counts.set(word, (counts.get(word) ?? 0) + 1);
}
println(counts.get("the"), counts.get("cat"), counts.size);   // 2 1 4
```

### Database query builder

```sh
tandem run query.tdm
```

```tandem
import * as db from "./lib/db/db.tdm";
const q = db.compileFind("bsqlite", "users", {
  where: { age: { atLeast: 18 }, name: { like: "A%" } },
  columns: ["id", "name"],
  limit: 10,
});
println(q.sql);      // SELECT "id", "name" FROM "users" WHERE "age" >= ? AND "name" LIKE ? LIMIT ?
println(q.params);   // [ 18, 'A%', 10 ]
```

### A router

```sh
tandem run router.tdm
```

```tandem
import * as web from "./std/net/http.tdm";
import * as routing from "./std/web/router.tdm";
const app = new routing.Router();
app.get("/users/:id", (req, ctx) => "user " + ctx.params.get("id"));
app.get("/files/*rest", (req, ctx) => "file " + ctx.params.get("rest"));
const req = new web.Request();
req.method = "GET";
req.path = "/users/42";
println(app.handle(req));                        // user 42
req.method = "POST";
const refused = app.handle(req) as web.Response;
println(refused.status, refused.get("allow"));   // 405 GET, HEAD
```

## 5. Repository docs (for humans)

- [`SPEC.md`](https://github.com/Unanimous-Inc/tandem/blob/main/SPEC.md) — the language specification every table in §3 mirrors; `make test-docs` compiles each block.
- [`README.md`](https://github.com/Unanimous-Inc/tandem/blob/main/README.md) — install and build.
- [`docs/`](https://github.com/Unanimous-Inc/tandem/tree/main/docs) — reference and design notes: `string-semantics.md`, `collections.md`, `filesystem.md`, `net-http.md`, `process.md`, `os.md`, `tooling.md`, `ffi.md`, `borrow-checking.md`, `memory-management.md`, `formats.md`, `sql.md`, `db-api.md`, `web-router.md`, `wasm-playground.md`, `modules.md`, `reference-divergences.md` and more.
- This guide: <https://tandem.artificialx.dev/AGENTS.md>.
