# Tandem

## Supporters

<a href="https://sentry.io"><img src="docs/assets/sentry-wordmark-light.png" width="200" alt="Sentry"></a>

Sentry supports Tandem with error and performance monitoring.

![OSS Club · Winter ’27](./oss-club-dark.svg)

---

A small, TypeScript-flavoured language that compiles to **native code**.
The compiler and the runtime are both written in C: the compiler emits LLVM
IR, which `clang -O3` turns into an executable, and the runtime — values,
strings, arrays, closures, classes, coroutines, promises and the event loop —
is linked into every program.

**Docs status:** documents `main` — the tree after the Tandem 4.13.0 release,
not the 4.13.0 tag — checked against the compiler built at `f0b211a`. The
numeric width names (`i8`..`u64`, `f64`), `char`, `cstring` and `ptr` are
unreleased: the 4.13.0 binary accepts only `number`. `make test-docs` settles
the keyword list, the primitive type names, the flag table and every Tandem
block in this file against the compiler in the tree, and fails naming the file,
the line and what the compiler answers.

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

## Install

| Machine | Install |
| --- | --- |
| Linux x86-64 | `curl -fsSL https://github.com/Unanimous-Inc/tandem/releases/latest/download/install.sh \| sh` |
| macOS, Apple silicon | `brew install unanimous-inc/tandem/tandem` |
| macOS, Intel | `brew install unanimous-inc/tandem/tandem` |

`install.sh` fetches the release archive for the machine, checks it against the
release's `SHA256SUMS`, and puts the compiler in `/usr/local` (or `~/.local`
when that is not writable). The macOS line reads the tap
[`Unanimous-Inc/homebrew-tandem`](https://github.com/Unanimous-Inc/homebrew-tandem):
one formula with an arm64 branch and an x86-64 branch, so the same line installs
the slice that Mac is.

Downloading the tarball by hand is the same install — `install.sh` untars it,
writes `lib/tandem/tandem` beside `lib/tandem/runtime`, and leaves a launcher in
`bin/tandem`. `./install.sh --version 4.13.0` pins a release and `--prefix`
picks the directory; `--dry-run` prints what would happen and writes nothing.

An install from a release updates itself: `tandem update` fetches the latest
release, checks it against its `SHA256SUMS` and swaps it in, keeping the
previous compiler at `lib/tandem/tandem.old`; `tandem update --check` reports
both versions for a script. Homebrew installs update with `brew upgrade tandem`.

## Requirements

- A C compiler and `make` to build the compiler (`cc`, `gcc` or `clang`).
- `clang` (LLVM) to turn generated IR into a binary — on Arch:
  `sudo pacman -S --needed llvm clang`.
- `lld` (`ld.lld` on Linux, `ld64.lld` on macOS) if you want the faster link.
  Tandem asks clang for it whenever it is installed and falls back to the
  system linker otherwise; `TANDEM_LD` overrides the choice.

The runtime builds on Linux (x86-64) and on Apple-silicon macOS; the macOS
build uses the Xcode command-line tools (`make`, `clang`, `dsymutil`).

Nothing else: no Bun, no Node, no package manager. HTTPS requests use the
system OpenSSL when it is installed, loaded at runtime; plain HTTP and TCP
sockets need nothing. On macOS, `brew install openssl@3` provides the OpenSSL
that `https://` and `wss://` load.

## Build

```sh
make            # builds bin/tandem
make -j         # the same, with the seventeen translation units built in parallel
```

## Use it

```sh
bin/tandem run   examples/01-hello.tdm            # compile and run
bin/tandem build examples/01-hello.tdm -o hello   # native binary
./hello

bin/tandem ir    examples/01-hello.tdm            # print the LLVM IR
bin/tandem asm   examples/01-hello.tdm            # print the assembly

bin/tandem fmt   examples/                        # rewrite sources canonically
bin/tandem fmt --check examples/                  # exit 1 if any file would change
bin/tandem fmt --check --strict .                 # also 2 if any path does not parse
bin/tandem lint  examples/                        # warnings: unused, unreachable, ...
bin/tandem check examples/01-hello.tdm            # typecheck only, write nothing
bin/tandem repl                                   # a line at a time, :quit leaves
bin/tandem pkg   examples/packages/geometry       # a local package and its load order

make test        # the case suite, then the tooling checks
make examples    # all thirteen example programs
make bench       # native against hand-written C
bin/tandem run demos/spinning-car.tdm             # a spinning F1 car in colour
bin/tandem run demos/ui-window.tdm                # a native window drawn by tandem (needs an X display)
```

The five source tools — `fmt`, `lint`, `check`, `repl` and `pkg` — are
described in [`docs/tooling.md`](docs/tooling.md).

### Flags

`tandem --help` is the list; this table is the same list with what each one
does. `tests/docs.sh` compares the two, so a flag added to the compiler without
a row here fails the build.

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
| `--shared` | `build` writes a loadable library instead of an executable; see [docs/dynamic-libraries.md](docs/dynamic-libraries.md) |
| `-h`, `--help` | this message |

`fmt`, `lint`, `pkg` and `test` have flags of their own: `tandem fmt -h` and so
on print them.

The suite is one `.tdm` program per case, several hundred of them. Nothing stores
the total: `./tests/tooling.sh --case-count` prints it from the tree, and
`--check-case-count` holds the documents to the floor they claim; see
[tests/README.md](tests/README.md).

The runtime is compiled once and
cached under `$XDG_CACHE_HOME/tandem` (or `~/.cache/tandem`) by a hash of its
sources. `TANDEM_CC` names the compiler used for generated code,
`TANDEM_RUNTIME` the directory holding the runtime sources if they are not
next to the binary, and `TANDEM_JOBS` how many backend processes to use.
`TANDEM_LD` picks the linker: `lld` (the default when installed), `bfd`,
`gold`, a path to a linker executable, or `native` for whatever clang chooses
by itself.
`TANDEM_WORKERS` sizes the runtime's native worker pool (`auto` by default, or
a fixed `1`..`64`) and `TANDEM_WORKERS_MAX` caps the automatic size; see
`docs/worker-pool.md`. `make test-pool` runs the pool's unit tests and
`make test-pool-tsan` the same under ThreadSanitizer; `make test-guard` runs
the stack-overflow guard's unit tests (part of `make test`).

`benchmarks/bench-fast.sh` repeats each benchmark and reports the fastest run,
which is steadier than `make bench` when the machine is busy.

## Debugging

`tandem build -g` puts the runtime's debug information in the binary, so gdb
can name and show the runtime code around your program:

```sh
bin/tandem build -g examples/01-hello.tdm -o hello
gdb ./hello
(gdb) break main
(gdb) run
(gdb) next        # steps through the runtime's own lines
(gdb) list
(gdb) backtrace   # runtime frames carry file:line
```

The limit is your own source: the whole program is one `tandem_entry` function
with no debug metadata, so a backtrace shows it as `tandem_entry ()` with no
line, and stepping into it reports no line number information. The tandem file
and line come from the runtime's error messages — `prog.tdm:12:5: Type error:
…` — not from gdb. A plain build carries no debug sections at all.

A run that recurses without bound is reported the same way, as
`prog.tdm:12:5: Stack overflow`, and exits with status 1: the report is the end
of the run rather than a recovery — the stack it overflowed is not rewound — so
a program that must survive one has to bound the recursion itself.

On macOS the system linker keeps the DWARF in the object files and leaves a
debug map in the executable, so `-g` also runs `dsymutil` and the debugging
information lives in `hello.dSYM` next to the binary, where lldb reads it.

## Demos

`demos/spinning-car.tdm` renders a spinning 2026 F1 car in colour: a low-poly
model rasterised into a z-buffered character grid with per-part colours,
ambient + diffuse + specular lighting, ordered dithering, contour lines where
the surface breaks, a turntable with a grid and a shadow, and wheels that spin.
It sizes itself to the terminal, so make the window as big as you like.

The livery follows the real 2026 RB22: glossy racing blue and black with
crisp white accents (a throwback to Red Bull's 2005 debut look), the
sun-and-bulls logo on the engine cover, and Verstappen's number 3 on the nose.
The wordmarks are painted on the turntable around the car rather than on the
bodywork: at terminal resolution a sidepod is about three rows tall, which is
too small for legible text. They are text labels, not the sponsors' real logo
artwork — edit `SPONSORS`, `TEAM` and `NUMBER` at the top of the file.

```sh
bin/tandem run demos/spinning-car.tdm
```

`demos/ui-window.tdm` opens a native X11 window through `lib/ui` — the
first-party UI library in [`docs/ui.md`](docs/ui.md): a background, a header
bar, text in the bundled 8x16 bitmap font, and a box that moves once per frame
at 60 Hz. It closes on Escape or on the window's close button, space pauses the
animation, and `--seconds N --animate` or `--seconds N --idle` makes it report
its own frame pacing before it exits.

```sh
bin/tandem run demos/ui-window.tdm
```

## The language

### Keywords

Thirty-one words are reserved. Everything else is a name: the modifiers
(`abstract`, `interface`, `enum`, `type`, `defer`, `delete`, `mut`, `as`,
`from`, `default`, `static`, `get`, `set`, `private`, `protected`, `public`,
`extends`, `implements`) and the operator words (`kind`, `is`) are decided by
position, so a program may use them as names — see
[Operator words](#operator-words) for the rule.

```
async  await    break    case     catch    class    const    continue
do     else     export   false    finally  fn       for      if
import in       let      new      null     of       return   super
switch          throw    true     try      undefined while   yield
```

### Primitive types

An annotation is one of these names, an array or tuple or union of them, the
name of a class, an interface or an enum, or a `type` alias of any of them:

```
any        bool      boolean    char    cstring   f64     fn
i8         i16       i32        i64     null      ptr     string
u8         u16       u32        u64     undefined unknown void
```

The integers come in widths — `i8`, `i16`, `i32`, `i64` and `u8`, `u16`, `u32`,
`u64` — and there is one float width, `f64`. `char` holds one Unicode scalar.
`bool` is `boolean` under a second spelling, and both are accepted. `cstring`
and `ptr` are the two types that cross into C — a NUL-terminated buffer and an
opaque address — and they only meet the rest of the language through the
conversions in [`docs/ffi.md`](docs/ffi.md). `null` and
`undefined` are annotations as well as values: a variable annotated with either
holds that one nullish value. `fn` is any function.

The width names, `char`, `cstring` and `ptr` are unreleased: they are on `main`,
and the Tandem 4.13.0 release predates them. The 4.13.0 binary accepts only
`number` for a numeric annotation, so a program written against the types below
needs a compiler built from this tree.

An integer annotation is checked against the value that crosses it:

```tandem
let n: i64 = 9007199254740992;   // an integer is exact to 2^53 in this tree
let d: f64 = 7 / 2;              // division answers f64: 3.5
```

An annotation is enforced. The block below is fenced `tandem-refused`, which
`make test-docs` compiles and requires to be refused — a `tandem` block must
compile, and this fence says the opposite on purpose:

```tandem-refused
let n: u8 = 256;   // Type error: 'n' expects u8 but got i64: 256 is out of range
```

```tandem-refused
let x: i64 = 7 / 2;   // `/` answers f64, which does not narrow into an i64
```

Arithmetic on two widths answers their common width: the wider of two with the
same signedness, the signed width that holds both otherwise, and `f64` when
either side is already `f64` (or there is no wider integer, as for `u64` with a
signed integer). Division always answers `f64`, so `7 / 2` is `3.5` and an
integer assignment of it is refused. `Math` answers `f64`. An operator on a
value the checker cannot name keeps the `f64` it always answered. An integer
literal is `i64` unless it is written with a fraction or an exponent, and one
past 2^53 is refused at compile time because a double cannot hold it exactly.

Overflow is checked where a value crosses a typed boundary — a binding, an
argument, a return, a field, an element — with a sentence naming the type and
the value; the arithmetic instructions themselves do not change. `char` is one
Unicode scalar, written as a one-code-point string literal; text with two code
points is refused rather than truncated.

```tandem
let small: i8 = 127;
let wide: i64 = small + 1;
let half: f64 = 7 / 2;
let letter: char = "é";
```

```tandem-refused
let pair: char = "ab";   // char holds one Unicode scalar, not two
```

### Values and declarations

```tandem
let count: f64 = 0;        // annotations are optional
const label: string = "items";
let id: f64 | string = 7;  // unions
let xs: f64[] = [1, 2, 3]; // arrays
let pair: [string, f64] = ["a", 1]; // tuples: a fixed shape per position
let f: (a: f64) => f64 = n => n + 1;
let g: fn = n => n;           // any function
let nothing: any = null;      // opt out of checking
const { x, y: renamed, missing = 0 } = { x: 1, y: 2 }; // object destructuring
const [first, , third, ...rest] = xs;         // array destructuring
```

Types: the primitive names above — the integer widths and `f64`, `char`,
`string`, `boolean` (or `bool`), `void`, `null`, `undefined`, `any`, `unknown`,
`cstring`, `ptr` — `T[]`, tuples `[T, U]`, unions with `|`, function types
(`fn`, or `(a: f64) => string`), `Record<K, V>` (an index signature: any key
reads and writes `V`, and a missing key is `undefined`), the name of a class,
an interface or an enum, and `type` aliases of any of them:

```tandem
type Id = string | f64;
enum Color { Red, Green = 5, Blue }   // 0, 5, 6; String(c) is "Blue"
const c: Color = Color.Blue;          // a bare number is not a Color
const cfg = JSON.parse(text) as Config;  // an assertion the checker trusts
const budget = 1_000_000;             // `_` between digits, never in the value
```

`enum` members count from zero and an explicit value moves the counter; the
declaration also builds the reverse table, so `Color[5]` is `"Green"`. `as`
asserts a type the checker cannot prove: trusted for a class or interface (a
wrong one fails at its first use) and enforced for the numeric types, `string`
and `boolean`, whose representation has to change.

An array pattern reads any iterable, the way `for..of` does: an array, a string
(by code point), a generator, a `Set` or `Map`, or a class that declares
`iterate()`. It pulls only the elements it names, so `const [first] =
generator()` runs the generator to its first `yield` and no further.

A destructuring pattern may name more slots than its source holds, and a slot
with nothing behind it binds `undefined`: `const [a, b] = [1]` gives `1` and
`undefined`, `const [a, b = 10] = [1]` gives `1` and `10`, `const [a, , c] =
[1, 2]` gives `1` and `undefined`, and `const [h, ...t] = [1]` leaves `t` empty.
The same holds in a parameter's pattern and over any of the sources above. A
value with no way to walk it — a number, an object with a `length` but no
iterator, `null` — stops with `is not iterable`. This is the destructuring read
only: indexing a value is still bounds-checked, so `xs[5]` on a three-element
array stops with a range error. A pattern's slot is typed by the element type,
like any other index read.

Annotations are checked. The compiler proves what it can and reports those
errors at compile time; whatever it cannot prove is checked at run time, at the
point where a value is bound: `let`/`const`, parameters, returns, assignment to
a typed variable, assignment to a typed array element, assignment to a typed
field, and calls through a function-typed variable.

Conditions narrow what is known about a variable for the region they guard:
inside `if (kind x === "string")` x is a string, `x is C` narrows it
to `C`, `"key" in x` gives x that key, `x !== null` and `x != null` remove the
nullish members, `&&` narrows its right operand, and a branch that never falls
through (`if (!x) return;`) narrows the rest of the block.

`<<`, `>>` and `>>>` are 32-bit bitwise shifts with C/JS semantics, and `&`,
`|`, `^` and `~` are the bitwise operators. `key in obj` tests for a property
or array index, `a ?? b` falls back when `a` is `null` or `undefined`, and
`a?.b`, `a?.[k]`, `a?.()` short-circuit the rest of the chain. `delete obj.key`
and `delete obj[key]` remove a property (or clear an array slot). Array
indexing is bounds-checked: `xs[i]` outside `0..xs.length-1` is a range panic,
and `at(-1)` is the method that reads from the end. A write is checked against
the same range, so an array does not grow by assignment: `xs[xs.length] = v` is
a range panic, and `push`/`unshift` are how an array is appended to.

### Operator words

`kind` and `is` are operators, not keywords. `kind x` is the name of a value's
type as a string and `x is C` asks whether a value is a `C`; both are ordinary
identifiers too, and a program may use either as a name:

```tandem
class Flagged { kind: string = "flagged"; is: boolean = false; }

const kind: string = "local";                  // a variable
const is: boolean = false;                     // and a second one
const box = { kind: "prop", is: true };        // an object key ...
const take = (s: string, b: boolean): string => s + "/" + String(b);
const flagged = new Flagged();

println(kind);                                 // "local": the variable
println(box.kind);                             // "prop": the property it names
println(take(kind, is));                       // "local/false": an argument
println(kind kind);                            // "string": the operator, on the name
println(String(flagged is Flagged));           // "true"
println(String(box.is) + "/" + String(kind box === "object"));  // "true/true"
```

The parser decides by what follows the word. `kind` is the operator only when
the next token can only be its operand — a literal, a name, a keyword that
cannot end a value (`new`, `fn`, `async`, `true`, `false`, `null`,
`undefined`, `super`, `await`, `yield`, `class`, `import`), or `{`.
A `(`, a `[` or any operator after it is the program's own name: `kind(x)` is a
call, `kind[0]` an index, `kind - 1` a subtraction. `is` is the operator
wherever a binary operator can sit, between two operands, and a name everywhere
else — after a `.`, as a key, or where a declaration or a parameter binds it.
Two names in a row are not valid, so `kind x` and `x is C` have one reading
each, and the name readings cost the operator nothing. Both directions are
pinned in `tests/cases/1391-kind-and-is-are-names.tdm`, and the call reading
`kind(` in the case that declares a function of that name.

The rule behind this is that **a keyword in tandem is contextual whenever it can
be**: a word a program could plausibly use as a name is decided by position
rather than reserved, and `kind` and `is` are operator words for exactly that
reason. So adding or renaming one is a corpus migration — measured over every
`.tdm` file in every tree that holds one, never counted by eye — and never a
reservation that silently breaks a program bound to the old name.

### Regular expressions

`/pattern/flags` is a regular expression literal; flags are `g`, `i`, `m`,
`s`, `u` and `y`. It supports literals, `.`, character classes, capturing and
named groups, alternation, anchors, word boundaries, greedy and lazy
quantifiers, backreferences (numbered and `\k<name>`), lookahead and
lookbehind, and Unicode property escapes such as `\p{L}`, `\p{Lu}` and
`\p{White_Space}`, alone or inside a class such as `[\p{L}\p{N}]`. A class
that holds a property matches whole code points; `\p{gc=Lu}` and
`\p{General_Category=Lu}` name the same tables as `\p{Lu}`. Matching is
otherwise byte-oriented (exact for ASCII). Script properties
(`\p{Script=...}`) and the `d`/`v` flags are not supported.

```tandem
const date = /^(\d{4})-(\d{2})-(\d{2})$/;
if (date.test("2026-12-11")) {
  const m = date.exec("2026-12-11");
  println(m[0], m[1], m[2]);
}
"a1 b2".replace(/(\w)(\d)/g, "$2$1");   // "1a 2b"
"a-b-c".split(/-/);                     // ["a", "b", "c"]
```

A regexp has `source`, `flags`, `lastIndex`, `global`, `ignoreCase`,
`multiline`, `dotAll`, `sticky` and `unicode`, and the methods `test`, `exec`,
`match`, `matchAll`, `replace`, `split` and `toString`. Strings accept a
regexp in `replace`, `replaceAll`, `split`, `match` and `matchAll`.

### Functions

```tandem
fn add(a: f64, b: f64): f64 { return a + b; }
fn double(n: f64): f64 { return n * 2; }        // single line
const mul = (a: f64, b: f64): f64 => a * b;  // arrow, expression body
const describe = (n: f64): string => {             // arrow, block body
  if (n < 0) { return "negative"; }
  return "not negative";
};
const square = n => n * n;                            // one parameter, no parens

fn greet(name: string, greeting: string = "Hello"): string {   // default
  return greeting + ", " + name;
}
fn tag(label: string, suffix?: string): string {                // optional
  return suffix === undefined ? label : label + suffix;
}
fn total(...values: f64[]): f64 {                        // rest
  let sum = 0;
  for (const v of values) { sum += v; }
  return sum;
}
total(...[1, 2, 3]);                                              // spread
greet(greeting: "Hi", name: "Ada");                               // named arguments

class Point { x: f64 = 0; y: f64 = 0; }
fn dist({ x, y }: Point): f64 { return Math.abs(x) + Math.abs(y); }
fn head([first, ...rest]: f64[]): f64 { return first; }
rows.map(({ id }) => id);                          // and so can a callback
```

Function declarations are hoisted within their block, so mutual recursion
works. A named function expression (`fn self(n) { … }`) can call itself.
Named arguments may follow positional ones, and a callback may declare fewer
parameters than its function type (the extra arguments are ignored, as in
JavaScript). Every statement ends with `;`.

A parameter may be a destructuring pattern -- the same `{ … }` and `[ … ]` forms
a `const` takes, with renamed keys, defaults, nesting, an elided slot and a rest
element -- in every position that takes a parameter list: a `fn` declaration or
expression, an arrow, a method or a constructor. The pattern is typed by the
parameter's annotation, an interface or a tuple or an array's element type, or
with no annotation inferred from the call sites like any other parameter, and the
names it binds are `let` bindings: writable, and checked against the type they
were bound with. A pattern cannot be a rest parameter (`...{ x }` collects the
remaining arguments, which is a list rather than a value a pattern reads) and
cannot be optional (`{ x }?`: a missing argument would leave the pattern nothing
to bind, so a default is the spelling for that).

### Control flow

```tandem
if (x > 0) { sign = "pos"; } else if (x < 0) { sign = "neg"; } else { sign = "zero"; }
const sign2 = x > 0 ? "pos" : "neg";

while (cond) { cond = more(); }
do { println("once"); } while (false);
for (let i = 0; i < 10; i++) { println(i); }
for (const item of items) { println(item); }   // anything walkable, see below
for (const key in object) { println(key); }    // own keys; on an instance, fields too
switch (n) {                        // no implicit fallthrough rules: cases
  case 0: println("none"); break;   // fall into the next one until `break`
  case 1:
  case 2: println("one or two"); break;
  default: println("many");
}
outer: for (const row of grid) {     // a loop may be labelled
  for (const cell of row) { if (cell < 0) break outer; }
}
```

`break` and `continue` leave or resume the innermost loop or `switch`.
`break label` and `continue label` name the loop they leave or resume; a label
that names no enclosing loop is a parse error.

Something is walkable when it is an array, a string, a coroutine, a `Map`, a
`Set`, an iterator, or an instance of a class that defines `iterate()`:

```tandem
class Countdown {
  from: f64;
  constructor(self: Countdown, n: f64) { self.from = n; }
  iterate(self: Countdown): any { return [self.from, self.from - 1]; }
}

const countdown = new Countdown(2);
for (const n of countdown) { println(n); }   // 2, then 1
```

`iterate()` answers anything already walkable, and `for..of`, spread and
`Array.from` all reach it through one answer, so they cannot disagree about what
it means to be walkable. There is no `Symbol` in this language, so the member
name is the whole protocol: a class written against the reference's
`[Symbol.iterator]` renames its member to `iterate`, and nothing else changes.
A class with no `iterate()` that is handed to a loop is refused with a message
naming that member: at check time when the receiver is a class the checker can
name, and when the loop runs when it cannot -- a union, or a value typed `any`,
where refusing would be the compiler guessing. An `iterate()` that answers
something unwalkable is refused saying so rather than looping zero times.

### Exceptions

`throw` raises a value; `try` / `catch` catches it, `finally` always runs.
An exception unwinds the call stack until a handler catches it; an async
function that lets one escape rejects its promise, and awaiting that promise
re-raises it.

```tandem
fn parse(text: string): f64 {
  if (text.length === 0) { throw "empty input"; }
  return Number(text);
}

try {
  println(parse("12"));
  parse("");
} catch (e) {
  println("failed: " + e);        // failed: empty input
} finally {
  println("always runs");
}

try { throw { code: 42 }; } catch (err) { println(err.code); }
try { risky(); } catch { println("no parameter needed"); }
```

`finally` runs on every exit from the block, including `return`, `break`
and `continue`; a `return` or `throw` inside `finally` overrides whatever
was leaving. Runtime type errors (wrong operand types, out-of-range indexes)
are not catchable exceptions: they stop the program, as before. An array index
outside `0..xs.length-1` is one of those range checks: it panics with the
index, the length and the location of the indexing expression, and an array
grows only through `push`/`unshift`, so `xs[xs.length] = v` is an error rather
than an append.

#### `Error`

`Error` is a built-in class. `new Error(message)` is an ordinary value
with three fields, and it can be subclassed like any other class:

```tandem
class NotFound extends Error {
  path: string;
  constructor(self: NotFound, path: string) { super("no such file: " + path); self.path = path; }
}

const e = new Error("disk full");
println(e.name);                  // Error
println(String(e));               // Error: disk full

try {
  throw new NotFound("/etc/motd");
} catch (err) {
  println(err is Error);  // true
  println(err is NotFound); // true, narrowed: err.path is readable
  println(String(err));           // NotFound: no such file: /etc/motd
}
```

- `.message` is what the constructor was given, coerced the way `String` coerces
  it; no message at all is `""`.
- `.name` defaults to the class actually constructed, so a subclass is named
  after itself, and it is an ordinary writable field.
- `.stack` is `"Name: message"`, then the line that constructed the error in
  the compiler's `file:line:col` form, then the frames the runtime can name.
  Frames come from the shadow stack that programs calling `assert` keep, so
  without one `.stack` carries the construction site only.
- `String(e)`, `e + ""`, `println(e)` and an uncaught report all give
  `Name: message`, and `e.toString()` is the same text.

`throw` still accepts any value, from `throw "text"` to an object literal, and
a caught bare value behaves exactly as before: `catch (e)` binds whatever was
thrown, so `e is Error` is what separates the two. Every runtime
operation that raises today -- a filesystem failure, a rejected `await`, a
regexp error -- raises a plain string, which a handler reads as text.

An uncaught exception and an uncatchable runtime error both name the source
location of the statement that raised them, in the compiler's own
`file:line:col: ` form, before exiting with status 1:

```
examples/boom.tdm:3:3: Uncaught exception: { code: 7, msg: 'bad' }
```

An uncaught `Error` prints its stack instead, which already starts with the
location:

```
Uncaught exception: Error: disk full
  at examples/boom.tdm:3:3
```

### Defer

`defer` registers a statement to run when its block exits, on every exit path:
falling off the end, `return`, `break`, `continue`, and exception unwinding. It
is `defer { ... }` or `defer expr;`, and deferred statements run in reverse
order of registration.

```tandem
fn read(path: string): string {
  const buf = memory.alloc(4096);
  defer memory.free(buf);          // runs on return, throw, or normal exit
  return memory.readString(buf, 0, 16);
}
```

The scope is the block that directly contains the `defer`, so one inside a loop
body runs at the end of each iteration. A `defer` runs only if its statement was
reached. A `return`, `throw`, `break` or `continue` inside a deferred statement
overrides the exit in flight, exactly like `finally`.

The ownership checker understands deferred frees: a buffer freed by a `defer`
is still usable for the rest of the block, is considered freed after it, and a
free that happens twice (explicitly and by a defer, or by two defers) is a
compile-time error where the paths prove it.

### Template literals

```tandem
const name = "world";
println(`hello ${name}`);        // interpolation of any value
println(`1 + 1 = ${1 + 1}`);
println(`multi
line`);
```

Backtick strings interpolate `${ … }` (any expression, nested templates
included), keep newlines, and understand the same escapes as ordinary
strings, plus `` \` `` and `\$`: `\n`, `\t`, `\r`, `\0`, `\e`, `\xNN`,
`\uNNNN`, `\u{NNNNNN}` and `\\`. An interpolated value converts to text the
same way `String(v)` and `"x" + v` do, including an object's own `toString`;
`docs/string-semantics.md` states the rule.

### Coroutines

`fn*` declares a generator. It suspends at `yield`, and the caller resumes it:

```tandem
fn* counter(limit: f64) {
  let i = 0;
  while (i < limit) { yield i; i++; }
}

const c = counter(3);
c.next();            // { value: 0, done: false }
c.send("anything");  // resumes; the value becomes the result of `yield`
c.done;              // false until it returns
for (const v of counter(3)) { println(v); }   // drives it to completion
[...counter(3)];                    // collects the values
fn* twice(): any { yield* counter(2); }  // delegates to another coroutine
```

### Async

`async` functions return a promise; `await` waits for one. Top-level `await`
is allowed, in the entry file and in imported modules.

```tandem
async fn fetchValue(id: f64): string {
  await delay(10);
  return "value-" + id;
}

const both = await Promise.all([fetchValue(1), fetchValue(2)]);
const tick = async (ms: f64) => { await delay(ms); return "done"; };
```

Three more combinators take an array of promises and join concurrent work:
`Promise.withResolvers()` answers `{ promise, resolve, reject }` for a promise
a callback has to settle later. `Promise.allSettled` waits for every input and resolves with one
`{ status: "fulfilled", value }` or `{ status: "rejected", reason }` per
input; `Promise.race` settles with the first input to settle; `Promise.any`
resolves with the first fulfilment and, when everything rejects, rejects with
an `AggregateError`-shaped object whose `errors` array holds the reasons.
Plain values count as already fulfilled, so a list of REST calls can be
started together and joined with whichever policy fits:

```tandem
const calls = [get("/users"), get("/orders"), get("/health")];
const outcomes = await Promise.allSettled(calls); // every result, failures included
const fastest = await Promise.race(calls);         // first to answer
const firstOk = await Promise.any(calls);          // first success
const data = await get("/users").finally(() => spinner.hide());
```

`async fn*` declares an async generator: its body may both `await` and
`yield`, `next()` returns a promise, and `for await` drives it (an array or
string works there too, each step awaited):

```tandem
async fn* ticker(n: f64) {
  for (let i = 0; i < n; i++) { await delay(1); yield i; }
}
for await (const v of ticker(3)) { println(v); }
```

### Classes

```tandem
interface Sized { area(): f64; }   // the Interfaces section below

abstract class Shape {
  name: string = "shape";
  constructor(self: Shape, name: string) { self.name = name; }

  abstract area(self: Shape): f64;             // no body
  describe(self: Shape): string { return self.name + ": " + self.area(); }

  get label(self: Shape): string { return "[" + self.name + "]"; }  // getter
  set label(self: Shape, v: string) { self.name = v; }              // setter

  static count: f64 = 0;                       // static field
  static make(): Shape { return new Rect(1, 1); }  // static method
}

class Rect extends Shape implements Sized {
  w: f64;
  h: f64;
  constructor(self: Rect, w: f64, h: f64) {
    super("rect");          // must be the first statement
    self.w = w;
    self.h = h;
  }
  area(self: Rect): f64 { return self.w * self.h; }
  describe(self: Rect): string { return super.describe() + "!"; }
}

const r = new Rect(2, 3);
r is Shape;         // true
```

- Fields have an optional type and an optional initialiser. Initialisers run
  in declaration order, before the constructor body (for a derived class,
  after `super(...)` returns).
- A class without a constructor gets an empty one; a derived class without one
  forwards all of its arguments to its parent.
- A method call is a direct call when no class in the program overrides the
  method; otherwise it is dispatched on the instance's real class. The
  compiler sees the whole program, so it knows the difference.
- `abstract` classes cannot be instantiated, and a concrete class must
  implement every abstract method it inherits.
- `private`, `protected` and `public` (the default) control visibility of
  fields, methods, accessors and constructors. `private` is reachable only
  from the class itself (nested closures included), `protected` also from
  subclasses. A member that implements an interface must be public.
  Visibility is checked at compile time and has no runtime cost.
- A subclass may shadow an inherited field. Both slots exist: base-class
  code keeps addressing the base slot, derived code the derived one, and a
  dynamic lookup by name (through `any`) finds the most derived.
- Classes may be declared inside functions and blocks. They are block-scoped,
  created when the block runs, and their methods capture the enclosing
  scope like any closure. A class value always lives in a global cell, so
  methods of a nested class can reach their own class; two live invocations
  of the same declaration share that cell (the latest class wins for
  `is`-style checks).
- `String(instance)` calls a user-defined `toString()` when there is one, and
  `JSON.stringify` writes the fields as an object.
- Methods may be `async`, generators (`*name()`), or take a method as a value
  (`const f = r.area;`).
- A method's receiver is an **ordinary first parameter whose type is the
  declaring class**, written like any other parameter. The instance arrives as
  the call's receiver — `shape.area()` binds `shape` to that parameter — so a
  call site passes only the arguments after it, and the body reaches fields and
  other members through the name the author gave it, `self` here by
  convention. There is no keyword for the receiver. A member whose first
  parameter is not the declaring class binds no instance, and calling it on one
  is a compile error; a nested function inside a method does not see the
  receiver unless it takes it as a parameter of its own.

### Interfaces

```tandem
interface Sized {
  size(): f64;
  name: string;
  label?: string;   // optional: an implementing class may omit it
}

class Team implements Sized {
  name: string = "team";
  size(): f64 { return 1; }
}

const s: Sized = new Team();   // any class that implements it
s.size();
```

An interface is a compile-time contract: `implements` checks that the class
provides every member with a compatible type, and an interface-typed value is
checked at run time against the same members. A value that is an instance of a
class implementing the interface passes, and so does an object carrying what the
interface declares — each member with the annotation it was given, an optional
member allowed to be absent, and a `method` member a field holding a function.
That is the check the compiler already made when it proved the call, so a
parameter annotated with an interface accepts the same literal `x: Sized`
accepts, wherever the parameter is written: a `fn`, a method, an arrow or a
constructor. A method's, an arrow's and a constructor's parameter has no call
site the checker can prove the argument with, so this check runs at the
function's entry on every call, and its refusal names the parameter and the
value that missed.

### Generics

Functions, methods, classes and interfaces take type parameters. They are
erased at run time: a generic instantiation is a static view of the same
dynamic value.

```tandem
fn id<T>(x: T): T { return x; }
fn first<T>(xs: T[]): T { return xs[0]; }
fn biggest<T extends f64>(a: T, b: T): T { return a > b ? a : b; }

class Box<T> {
  value: T;
  constructor(self: Box<T>, v: T) { self.value = v; }
  get(self: Box<T>): T { return self.value; }
  map<U>(self: Box<T>, f: (v: T) => U): Box<U> { return new Box<U>(f(self.value)); }
}

interface Pair<A, B> { first: A; second: B; }

const b: Box<f64> = new Box<f64>(1);  // explicit type argument
const c = new Box("hi");                    // inferred from the constructor
const n: f64 = b.get();                  // members are instantiated
```

Type arguments are inferred from the arguments at call sites (and joined when
a parameter appears more than once), or given explicitly (`id<f64>(3)`,
`new Box<f64>(1)`); they are checked against `extends` constraints, and
members of a generic class are typed through the receiver's arguments.
Generic arrow functions work too: `<T>(x: T): T => x`. Base clauses carry
type arguments as well: `class Sub extends Base<f64>` and
`implements Has<string>` are instantiated along the hierarchy.

### Object literals

```tandem
const point = { x: 1, y: 2 };
point.x = 5;                 // existing properties stay typed
const info = { name, nested: { ok: true } };  // shorthand and nesting
const withDefaults = { ...point, z: 3 };      // spread; later keys win
point["x"];                  // string indexing
```

An object literal has an exact structural type (`{x: f64, y: f64}`), so
property reads are typed and assigning a wrong type to a property is a
compile error. Adding a property to a typed object is rejected; use `any` for
a dynamic bag. An object literal also satisfies an interface structurally
when it has every member with a compatible type. Objects are ordinary maps at
run time: `JSON.stringify` writes them, `JSON.parse` produces them, and
`println` shows them as `{ x: 1 }`.

### Memory

Memory is managed automatically by default. The runtime has a conservative
mark-and-sweep garbage collector: allocations come from an arena, and a
collection reclaims what is no longer reachable from the program's globals,
the C stacks of the program and of every coroutine, and the runtime's own
state. It never frees a live object (it may keep a dead one), and freed blocks
are reused, so a program that allocates in a long loop stays flat instead of
growing. `memory.collect()` forces a collection and `memory.liveBytes()`
reports the live set after the last one; `TANDEM_GC_OFF=1` disables collection
and `TANDEM_GC_STRESS=1` collects on every allocation (useful for shaking out
root bugs).

`memory.stats()` reports the counters behind that: `allocs`, `bytes`,
`gcRuns`, `gcFreed`, `live` and `peak`, cumulative for the process. Its last
two fields, `blockLookups` and `blockLookupScan`, count the interior-pointer
lookup in the collector -- how often an address inside a block had to be
resolved, and how many words the block index was read to do it. Those two are
populated only under `TANDEM_GC_STRESS=1`; outside it they read zero, which
means *not measured*, never *no interior pointers*.

For explicit control there is a manual memory API:

```tandem
const buf = memory.alloc(1024);   // from the system allocator
memory.write(buf, 0, 65);
memory.read(buf, 0);              // 65
memory.writeString(buf, 4, "hello");
memory.readString(buf, 4, 5);     // "hello"
memory.size(buf);                // 1024
memory.free(buf);                // returned to the allocator
```

Manual buffer accesses are checked: reading or writing a freed buffer is a
`Use after free` error, freeing twice a `Double free`, and an offset outside
the block an out-of-bounds error. The compiler also proves what it can: a
variable that has certainly been freed cannot be used or freed again on any
path (flow-sensitive, branches join, loops are conservative, and
re-assignment re-owns). The header of a freed block is kept so those
diagnostics are possible (24 bytes per freed block). Managed values and manual
buffers are ordinary Tandem values and mix freely; manual buffers are never
collected by the GC.

A manual buffer has a single owner. Storing it into another variable, passing
it to a Tandem function, or returning it moves it, and the source cannot be
used (or freed) afterwards: `Use after move`. Builtins and host methods such as
`memory.read` and `println` only borrow. The same flow-sensitive pass tracks
this, so a conditional move is only certain when every path moved it, and
re-assignment re-owns. Move checking is compile-time and conservative; the
run-time checks still guard actual frees.

`&expr` is an explicit shared borrow: `inspect(&buf)` passes the buffer
without moving it, so the caller keeps ownership. `&mut expr` is an exclusive
borrow. Shared borrows may coexist; an exclusive one requires no other borrow,
and moving or freeing an owner while it is borrowed is an error. The `memory`
builtins borrow implicitly (`read`/`size` shared, `write` exclusive). Temporary
borrows end with their statement, stored ones with their block. Borrowing a
moved or freed buffer is an error. Lifetimes are lexical and not yet part of
function signatures; the remaining work is sketched in
[`docs/borrow-checking.md`](docs/borrow-checking.md).

### Networking

TCP sockets and HTTP are built in. A socket is an ordinary number (a file
descriptor): `net.listen(port, host?)` binds and listens, `net.connect(host,
port)` opens a connection, `net.accept(fd)` takes one, and `net.send(fd, data)`
/ `net.recv(fd, maxBytes?)` move bytes. `net.close(fd)` releases it,
`net.localPort(fd)` reports the bound port (useful with port `0`), and
`net.setTimeout(fd, ms)` bounds how long an operation waits (`0` waits
forever). `net.resolve(host)` lists a name's addresses, `net.shutdown(fd,
"read" | "write")` half-closes a connection, `net.localAddress(fd)` and
`net.peerAddress(fd)` return `{ host, port }`, and `net.setBroadcast(fd, on?)`
allows datagrams to a broadcast address. `net.resolveMx(host)`,
`net.resolveTxt(host)` and `net.resolveSrv(name)` return the MX, TXT and SRV
records as `{ priority, host }`, strings and `{ priority, weight, port,
target }` respectively (an empty array when there is no answer).

UDP uses the same descriptors: `net.udpBind(port, host?)` binds a datagram
socket, `net.udpConnect(host, port)` connects one, `net.udpSend(fd, host,
port, data)` sends to an address, and `net.udpRecv(fd, maxBytes?)` returns
`{ data, host, port }` so a server can reply to whoever sent the datagram. A
connected UDP socket uses plain `net.send` / `net.recv`.

Not every payload is text, so the byte forms sit beside the string ones:
`net.recvBytes(fd, maxBytes?)` answers an array of 0..255 values (empty at end
of stream), and `net.sendBytes(fd, data)` takes one, or a string sent as its
UTF-8 bytes, and answers the count written. `net.udpRecvBytes` and
`net.udpSendBytes` are the datagram pair with the same shapes, so a protocol
that is not text needs no encoding on the way through.

A unix domain socket is reached by path instead of by port:
`net.listenUnix(path, backlog?)` binds one and `net.connectUnix(path)` opens a
connection to one. They share the descriptor surface — `net.accept`,
`net.recv`, `net.setTimeout` all work — and nothing unlinks the path, which is
the program's to remove.

A descriptor can be asked about itself: `net.socketType(fd)` names it
(`"stream"`, `"dgram"`, ...), `net.isConnected(fd)` says whether it has a peer,
`net.available(fd)` is how many bytes are waiting to be read, and
`net.isIP(host)` / `net.isIPv4(host)` / `net.isIPv6(host)` answer 4, 6 or 0 for
a text form without touching the network. Socket options come in pairs, a
setter and the reader that shows what the kernel holds: `net.setNoDelay` /
`net.noDelay`, `net.setKeepAlive` / `net.keepAlive`, `net.setTtl` /
`net.ttl`, `net.setRecvBuffer` / `net.recvBuffer` and `net.setSendBuffer` /
`net.sendBuffer`.

Sockets are non-blocking and integrated with the coroutine scheduler: an
operation that cannot proceed yet parks its coroutine and the event loop
polls, so a server and a client can run in the same program while `delay` and
other timers keep working. Connections have a 30-second default timeout for
each read or write that makes no progress; `net.setTimeout(fd, ms)` overrides
it and `0` waits forever (an explicit timeout still raises when it expires). A
peer that resets the connection, times out, sends a malformed request or fails
the TLS handshake closes only that connection; the serving coroutine keeps
going. `http` builds on them:

```tandem
// Serve two requests, in a coroutine, while the client runs below.
const srv = http.listen(0);
const port = net.localPort(srv);

async fn serve(): void {
  http.serveOnce(srv, (req) => ({ status: 200, body: "hello " + req.path }));
  http.serveOnce(srv, (req) => "you sent: " + req.body);
}

const task = serve();
const res = http.get("http://127.0.0.1:" + port + "/world", { "x-client": "tandem" });
println(res.status, res.headers["content-type"], res.body);
const echo = http.post("http://127.0.0.1:" + port + "/echo", "payload");
println(echo.body);
await task;
```

`http.get(url, headers?)`, `http.post(url, body, headers?)`,
`http.put` / `http.patch` (same shape as post), `http.delete(url, headers?)`,
`http.head(url, headers?)` and
`http.request(method, url, headers?, body?)` return an object with `status`,
`statusText`, `headers` (lower-cased names), `body`, `url` and, for TLS,
`alpn`. `http.listen(port, host?)` is `net.listen` with an HTTP default, and
`http.serve(fd, handler, cert?, key?)` / `http.serveOnce(fd, handler, cert?,
key?)` read a request, call the handler and write the response. The handler
receives `{ method, path, query, headers, body, version, alpn }` and returns
a string (a `200` text body) or an object with `status`, `headers` and
`body`. `http.urlEncode` and `http.urlDecode` handle query strings. Servers
bind to `127.0.0.1` by default; pass `"0.0.0.0"` to accept connections from
the network.

The header and cookie surface is small and complete enough to build a request
without string handling: `http.header(headers, name)` reads a field by name
whatever case it was written in, `http.validateHeaderName(name)` and
`http.validateHeaderValue(name, value)` raise the reference's own message for a
name or value a message may not carry -- and `http.isValidHeaderName(name)` and
`http.isValidHeaderValue(value)` ask the same two questions and answer a boolean
instead of raising, so a program can check a header before it builds one. Both
spellings are one character test, so they cannot disagree. `http.statusText(code)` names the
reason phrase a status carries (`"Not Found"` for 404, `undefined` for a code
the table does not have). `http.dateHeader(ms?)` writes a date in the format a
message uses and `http.parseDateHeader(text)` reads one back to milliseconds
(NaN when the text is not that form). `http.parseCookie(header)` turns a Cookie
header into an object of names and values, and `http.parseSetCookie(header)` /
`http.formatSetCookie(name, value, options?)` are the read and write halves of a
Set-Cookie line: `{ name, value, path, domain, expires, maxAge, secure,
httpOnly, sameSite }`, with an attribute the header did not carry left absent. A response body of 1 KiB or more is sent gzipped when the request
carries `Accept-Encoding: gzip` and the handler did not set `content-encoding`;
a body that would not shrink is sent as it is.

The last argument of every request is an options object, and every field is
optional:

```tandem
const jar = {};
const page = http.get("https://example.com/", undefined, {
  redirect: 10,             // follow up to N redirects (default 5, 0 disables)
  jar,                      // cookies: Set-Cookie fills it, requests send from it
  gzip: true,               // send Accept-Encoding and inflate gzip bodies
  http2: true,              // use HTTP/2 when ALPN negotiates "h2"
  alpn: ["h2", "http/1.1"],
  cert: "client.pem", key: "client-key.pem",  // client certificate
  ciphers: "ECDHE-ECDSA-AES128-GCM-SHA256",    // TLS 1.2 and below
  ciphersuites: "TLS_AES_256_GCM_SHA384",      // TLS 1.3
});
```

The cookie jar is an ordinary object (entries are `name@domain/path` keys with
`{ name, value, domain, path, expires, secure, httpOnly }` values), so it can
be inspected or serialised with JSON. Redirects rewrite the method the way
browsers do: `303` (and `301`/`302` for a non-GET) becomes a `GET` without a
body, while `307`/`308` keep both, and credentials are dropped when the
redirect leaves the origin. gzip is inflated by the runtime's own DEFLATE
decoder.

HTTP/2 is negotiated with ALPN `"h2"` and falls back to HTTP/1.1 when the
server picks another protocol; the server speaks h2 when its ALPN list
selects it and serves many streams over one connection. Plain-HTTP requests
reuse a pooled keep-alive connection when the server allows it; HTTPS keeps a
cached TLS context but still opens one connection per request, and for
explicit multiplexed sessions there is the `h2` host object:

```tandem
const session = h2.connect("https://example.com");
const a = h2.request(session, "GET", "/");
const b = h2.request(session, "GET", "/other");
const first = h2.read(session, b);   // responses come back by stream id,
const second = h2.read(session, a);  // in any order
h2.close(session);
```

`h2.connect(url, options?)` performs the TLS handshake and requires ALPN
`h2`; `h2.request(session, method, path, headers?, body?)` opens a stream and
returns its id; `h2.read(session, streamId?)` returns the next finished
response (as `{ stream, status, statusText, headers, body }`), waiting for a
specific stream when an id is given; `h2.close(session)` sends GOAWAY.
Sessions are used by one coroutine at a time. Server push is not
implemented: it is deprecated in Node and was removed from browsers.

Untrusted HTTP input is bounded. HTTP/1 caps a line at 64 KiB, the header block
at 256 KiB and a body at 64 MiB; HTTP/2 caps a frame at the advertised 16 KiB, a
header block and decoded header list at 64 KiB, the HPACK dynamic table at the
advertised 4 KiB, 100 concurrent streams and a stream body at 64 MiB. An
over-long line or header block drops the connection; an oversized body stops
the program with `http: body too large` or `http2: body too large`.

`https://` URLs are supported by the client: the peer certificate is
verified against the system trust store and checked against the host name.
The server side is there too, given a certificate and its private key as PEM
paths: passing them to `http.serve`, `http.serveOnce` or `ws.accept` serves
HTTPS or WSS. TLS comes from the system OpenSSL, loaded on first use with
`dlopen`, so a machine without it still builds and runs plain HTTP.

WebSockets (RFC 6455) sit on the same descriptors, over `ws://` or `wss://`:

```tandem
const c = ws.connect("wss://example.com/socket", { "x-client": "tandem" });
ws.send(c, "hello");
const message = ws.recv(c);   // fragmented messages are reassembled,
ws.close(c);                 // pings are answered while reading
```

`ws.connect(url, headers?)` performs the client handshake; on the server
side, `ws.accept(fd, cert?, key?)` upgrades a connection taken with
`net.accept`.
`ws.send(fd, text)` and `ws.sendBinary(fd, data)` write a message,
`ws.recv(fd, maxBytes?)` waits for the next complete message (returning `""`
once the peer closes), and `ws.ping`, `ws.close(code?, reason?)` and
`ws.isOpen(fd)` do what their names say. `wss://` uses the same OpenSSL path
as HTTPS, with certificate verification against the system trust store.

### Filesystem

`fs` is the filesystem host object. The Node-shaped calls are synchronous
(their `*Sync` aliases are the same functions), and a descriptor layer mirrors
C. The `*Async` forms (`fs.readFileAsync`, also `fs.promises.readFile`) return
promises and run on the worker pool, so the event loop keeps serving while a
file is read or written:

```tandem
const dir = fs.mkdtemp("/tmp/app-");
fs.mkdir(dir + "/logs", { recursive: true, mode: 0o750 });
fs.writeFile(dir + "/logs/a.log", "hello\n", 0o600);
fs.appendFile(dir + "/logs/a.log", "world\n");
println(fs.readFile(dir + "/logs/a.log"));

const temp = fs.mkstemp("/tmp/app-");  // { path, fd }: the file is already open
fs.fchmodSync(temp.fd, 0o600);        // also futimesSync(fd, at, mt)
fs.lutimesSync(dir + "/link", at, mt); // does not follow the link

const fd = fs.open(dir + "/raw.bin", fs.O_RDWR + fs.O_CREAT, 0o600);
fs.write(fd, [0, 1, 2, 255]);
fs.lseek(fd, 0, "set");
println(fs.readBytes(fd, 4));
fs.close(fd);

fs.rm(dir, { recursive: true, force: true });
```

`readFile` / `writeFile` / `appendFile`, `exists` / `access`, `stat` / `lstat`,
`readdir` (`{ withFileTypes: true }` returns `{ name, type, isFile, ... }`),
`mkdir`, `mkdtemp`, `rmdir` / `rm` / `unlink`, `rename`, `copyFile` / `cp`,
`realpath` / `readlink`, `symlink` / `link`, `chmod` / `chown` / `lchown`,
`utimes` / `lutimes` and `truncate` work on whole paths; `open`, `close`,
`read`, `readBytes`, `write`, `fstat`, `fsync`, `fdatasync`, `ftruncate`,
`fchmod`, `fchown`, `futimes` and `lseek` work on descriptors. `statfs`,
scatter/gather `readv` / `writev`, `glob` and `constants()` round out the
surface, and `watch` / `watchRead` / `watchClose` expose a low-level inotify
watcher. Constants such as `fs.O_RDONLY`, `fs.O_NOFOLLOW`, `fs.S_IRWXU`,
`fs.R_OK` and `fs.COPYFILE_EXCL` are properties of `fs`.

Errors are ordinary Tandem exceptions with a Node-style message
(`ENOENT: No such file or directory, open '/x'`), so they work with
`try`/`catch` and rejected promises. Paths containing a NUL byte are rejected
before reaching the OS, descriptors are close-on-exec, recursive removal never
follows symlinks, and default modes are `0666` for files and `0777` for
directories so the umask still applies. `watch` / `watchFile` are not
implemented. [`docs/filesystem.md`](docs/filesystem.md) has the full API.

### Modules

Every file is a module. Anything declared at the top level can be exported,
and imports name what they want:

```tandem
// lib/geometry.tdm
export const PI: f64 = 3.14159;
export fn area(r: f64): f64 { return PI * r * r; }
export class Vec { x: f64 = 0; }
export let made = 0;
export type Id = f64;
export default fn version(): string { return "1.0"; }
```

```tandem
// main.tdm
import version from "./lib/geometry.tdm";          // default export
import { area, Vec } from "./lib/geometry.tdm";    // named exports
import { area as circleArea } from "./lib/geometry.tdm";
import * as geo from "./lib/geometry.tdm";         // namespace: geo.area(1)
import "./lib/geometry.tdm";                       // run it for its effects

export { Vec };                                    // re-export an import
export { area } from "./lib/geometry.tdm";         // re-export from elsewhere
export * from "./lib/geometry.tdm";                // re-export every name
export * as geo from "./lib/geometry.tdm";         // re-export as a namespace
export default class App { name: string = "app"; }
```

```tandem
const geo = await import("./lib/geometry.tdm");   // dynamic import
const name = "./lib/geometry.tdm";
const same = await import(name);                   // specifier from a value
```

- `import(expr)` evaluates to a promise of the module's namespace object,
  an ordinary object whose properties are the module's exports. A string
  literal is resolved and compiled in like a static import. Any other
  expression is resolved at run time, with the same path rules, against the
  modules that are already part of the program; an unknown module rejects
  the promise with `Cannot find module '…'`.
- A namespace object is created once per module and its exported `let`
  bindings stay live: writing an exported variable updates it.
- An exported type alias is a name, not a value: `import { Id }` and `geo.Id`
  both work in an annotation, and asking for it as a value is refused, because
  a type is erased and there is nothing behind the name to read. It is the one
  export a namespace object does not carry.
- `export * from` forwards every named export except `default`; an explicit
  export of the same name wins. `export * as name from` exports one
  namespace object under `name`.
- Paths are resolved against the importing file's directory; `.tdm` is added
  when the path has no extension.
- Each module is compiled once and initialised once, in dependency order,
  before the importing module's code runs. Imports may form cycles.
- An imported binding is the exporting module's variable, not a copy: if a
  module increments an exported `let`, every importer sees the new value.
- A name a module imports and a name it declares are one name in one scope, so
  `import { area }` beside a `const area` is a compile error, and so is asking
  two modules for the same name; `as` is how a module keeps both. Names a
  module declares for itself are not in any other module's scope: two modules
  may hold the same private name, and an import never resolves to one, so a
  program that compiles cannot call a name it neither imported nor declared.
- A module's top-level code may use `await`.

The first-party library that ships in the tree is imported the same way:
`lib/ui/` is the native window and canvas library
([`docs/ui.md`](docs/ui.md), demo `demos/ui-window.tdm`), written in tandem and
talking the X11 wire protocol over the display socket.

### Built-ins

`print`, `println`, `delay(ms)` (a promise), `assert(cond, message?)`,
`setTimeout(fn, ms, ...args)` and `setInterval(fn, ms, ...args)` with
`clearTimeout`/`clearInterval`, `Number`, `String`, `Boolean`,
`parseInt(text, radix?)`, `structuredClone`, `encodeURI`, `encodeURIComponent`, `decodeURI`
and `decodeURIComponent` ([`docs/uri-encoding.md`](docs/uri-encoding.md)), and the host objects
`Math`, `JSON`, `Promise`, `Object`, `Array`, `terminal`, `base64`, `url`,
`log`, `unicode`, `gzip`, `zlib`, `tar`, `zip`, `lz4`, `snappy`, `zstd`, `xz`,
`csv`, `toml`, `cbor`, `msgpack`, `yaml`, `proto`, `md`, `stream`, `crypto`,
`memory`, `tui`, `net`, `http`, `fs`, `os`, `path` and `process` -- with `ws`
and `h2` joining them in the networking surface -- plus `dns` for names and
addresses ([`docs/dns.md`](docs/dns.md)), the `env` object and the `argv` array. `process` is the program seen from the inside: its arguments, its
streams and the children it starts ([`docs/process.md`](docs/process.md)). `Map`, `Set`, `Error`, `Date` and `Builder` are built-in classes (the key rule
both collections share is in [`docs/collections.md`](docs/collections.md);
`Builder` is the growable text buffer, documented in
[`docs/string-semantics.md`](docs/string-semantics.md#builder-the-growable-text-buffer)).

```tandem
const b = new Builder();
b.append("ab");
b.append("cd");
b.len();          // 4
b.toString();     // "abcd"; the builder stays usable
b.take();         // "abcd"; hands the text over and resets the builder
```

```tandem
Object.keys({ b: 2, a: 1 });   // ["b", "a"]; also values, entries, hasOwn,
                              // assign, fromEntries, is, getOwnPropertyNames
Object.getOwnPropertyDescriptor({ a: 1 }, "a");  // {value, writable,
                              // enumerable, configurable}; undefined for a key
                              // it does not own, and the plural form
                              // getOwnPropertyDescriptors answers them all
Object.isFrozen(o);            // false, and isSealed(o) is false too: nothing
Object.isExtensible(o);        // here can freeze or seal an object. true: nothing
                              // prevents adding a field either. The three are
                              // constants -- see docs/reference-divergences.md
url.pathToFileURL("/tmp/a b"); // {href: "file:///tmp/a%20b", ...}: a path as a
url.fileURLToPath("file:///tmp/a%20b");  // file URL and back, "/tmp/a b"; the
                              // answer is url.parse's object, not a URL class
Array.isArray([1]);            // true; Array.from copies an array, walks a
                             // string, Set, Map or generator, or reads
                             // {length, ...}; Array.fromAsync is the promise
                             // form of the same walk
parseInt("42px");              // 42; stops at the first non-digit, NaN if none
encodeURIComponent("👍 &");    // "%F0%9F%91%8D%20%26"; also encodeURI,
                             // decodeURI and decodeURIComponent, which throw
                             // URIError on malformed input
Math.PI;                       // also Math.E, Math.LN2, Math.SQRT2
log.setLevel("debug");         // also setFormat(fn), setOutput(fn); level is a name
unicode.normalize(text, "NFC");   // also equalFold(a, b): a case-insensitive compare
env.get("HOME");               // also env.HOME, env.has(name), env.all()
argv;                          // command-line arguments after the program name
const m = new Map();          // get, set, has, delete, clear, keys, values,
m.set("k", 1);                // entries, forEach, size; any value can be a key
const s = new Set([1, 2, 2]);  // add, has, delete, clear, values, forEach, size
terminal.size;            // [columns, rows]; also .columns, .rows, .isTTY
tui.start();              // raw mode and the alternate screen; false without a tty
tui.text(1, 1, "hi", 2);  // a cell grid: fg, bg, "bdiur" attributes
tui.present();            // writes the cells that changed, returns those bytes
tui.key();                // {name, ctrl, shift, meta, ...}: "up", "escape", "q"
base64.encode("foobar");  // "Zm9vYmFy"; also decode, encodeUrl, decodeUrl
gzip.compress(text, 6);        // gzip bytes at level 6; gzip.decompress reverses it
zlib.deflate(text, 9);         // RFC 1950 bytes; zlib.inflate reverses it
zlib.deflateRaw(text, 9);      // RFC 1951 bytes, no header; zlib.inflateRaw reverses it
zlib.deflateSync(text);        // and inflateSync, deflateRawSync, inflateRawSync: same bytes
zlib.gzipSync(text);      // the same container gzip.compress writes; gunzipSync reverses it
zlib.crc32(data);         // the standard CRC-32; crc32c is Castagnoli; a second argument carries a running sum
const t = tar.read(bytes);     // a handle on an archive: ustar, pax or GNU
tar.count(t);                  // how many entries it holds
tar.entry(t, 0);               // {name, type, size, mode, mtime, uid, gid, link}
tar.data(t, 0);                // the entry's bytes; "" for anything but a file
tar.find(t, "dir/a.txt");      // its index, or -1; a directory answers with or without "/"
tar.write([{ name: "a.txt", data: "hi" }]);  // an archive: pax when a name overflows
tar.close(t);                  // release the handle
const z = zip.read(bytes);     // a handle on an archive: stored and deflated members
zip.count(z);                  // how many entries it holds
zip.entry(z, 0);               // {name, method, size, packed, crc, dir}
zip.data(z, 0);                // the member's bytes, inflated and checked
zip.find(z, "dir/a.txt");      // its index, or -1
zip.write([{ name: "a.txt", data: "hi" }]);  // an archive; deflate unless "store"
zip.close(z);                  // release the handle
lz4.compress(text);            // an LZ4 frame; lz4.decompress reverses it
snappy.compress(text);         // a snappy block; snappy.decompress reverses it
zstd.compress(text, 6);        // a zstd frame at level 6; zstd.decompress reverses it
xz.compress(text, 6);          // an .xz stream at level 6; xz.decompress reverses it
csv.parse(text, true);         // records as arrays, or objects keyed by the first row
csv.stringify(rows, true);     // text; objects write their keys as the header row
toml.parse(text);              // tables, arrays and scalars into objects
cbor.encode(value);           // one CBOR item; cbor.decode(bytes) reverses it
msgpack.encode(value);        // one MessagePack item; msgpack.decode reverses it
yaml.parse(text);              // block mappings, sequences and scalars into objects
proto.encode(value, schema);   // protocol buffers bytes; proto.decode reverses it
md.toHtml(text);              // Markdown rendered to HTML
crypto.sha256("abc");     // hex digest; also md5, sha1, sha512, hash(algo, data)
crypto.hmac("sha256", key, data);                   // hex
crypto.pbkdf2("sha256", password, salt, iterations, keyLength);   // hex
crypto.randomBytes(16);   // f64[]; also randomHex(n), randomInt(min, max), uuid()
crypto.aesEncrypt(key, iv, plaintext);              // base64 of ciphertext + tag; a fourth argument is the AAD
crypto.aesDecrypt(key, iv, data);                    // plaintext; fails if tampered
crypto.equal(a, b);      // constant-time comparison
crypto.pbkdf2Sync(password, salt, iterations, keyLength, digest);  // hex, digest last
crypto.hkdfSync(digest, ikm, salt, info, keyLength);               // hex (RFC 5869)
crypto.timingSafeEqual(a, b);  // `equal` under the reference's name; refuses lengths that differ
crypto.randomUUID();      // v4 UUID; `uuid()` is the same bytes
crypto.getHashes();       // the digest names the calls above take
crypto.getFips();         // 0: this build has no validated module
crypto.setFips(on);       // records the request; the crypto does not change
```

The hashes, HMAC, PBKDF2 and AES-256-GCM are implemented in the runtime
(`runtime/crypto.c`), with no external library; `runtime/crypto.c` also
builds on its own as a self-test against the published vectors.

`zlib.deflate` writes a zlib stream (RFC 1950: two header bytes, DEFLATE, an
Adler-32 trailer) and `zlib.deflateRaw` writes the DEFLATE stream alone, with
no header at all; `gzip.compress` keeps writing exactly the gzip bytes it
always has at its default level. `level` is 0 (stored blocks) through 9 (the
longest search), and 6 by default; gzip's header records it as RFC 1952's XFL
byte, and the header carries no modification time, so the same input always
gives the same bytes. Both `inflate` forms verify the trailer they have and
throw on a corrupt or truncated stream rather than handing back a prefix of the
plaintext.

`gzip.decompress` reads a gzip file, not a gzip member: `cat a.gz b.gz` is one
valid file whose answer is both plaintexts in order, and every member's CRC and
length must agree. `gzip -9` files, names in the header (FNAME), extra fields
(FEXTRA), the header checksum (FHCRC) and FTEXT all decode, and trailing zero
padding after the last member is accepted the way `gzip -d` accepts it.

#### `tar`

A tar archive is read whole and answered from a handle: `tar.read(bytes)` parses
every member and `entry`/`data`/`find` address them. All three ways the format
carries something the 512-byte header cannot hold are read — the ustar prefix
field, the pax `x` record (`path`, `linkpath`, `size`, `mtime`), and the older
GNU `L`/`K` records — because real archives use all three and a reader that skips
one loses the members behind it. Names, link targets, modes, owners, sizes and
timestamps come back as they were written.

`tar.write(entries)` builds one. An entry is `{name, type?, data?, link?, mode?,
mtime?, uid?, gid?}` with `type` one of `file` (the default), `dir`, `symlink`,
`hardlink`, `fifo`, `char` or `block`; a directory's trailing slash is added. A
name, link target or timestamp the ustar header cannot hold is written into a
pax record, which is the form GNU tar, bsdtar and every other reader accepts, so
the archive `tar xf` unpacks is the archive this wrote.

#### `zip`

A zip archive is read through its central directory, which is the file's own
index: `zip.read(bytes)` answers a handle, and `entry`/`data`/`find` address
the members it lists. Both methods every tool writes are read — stored (0) and
deflated (8) — and a member's bytes are checked against the CRC-32 its record
carries, so a corrupt member throws rather than answering bytes.

`zip.write(entries)` builds one. An entry is `{name, data?, method?, level?,
mtime?}`, where `method` is `"deflate"` (the default) or `"store"`, and a
member deflate cannot shrink is stored instead. The deflate stream is the same
raw RFC 1951 `zlib.deflateRaw` writes.

#### `lz4`

`lz4.compress` writes an LZ4 frame (magic 0x184D2204): independent blocks of
up to 4 MiB, the header's XXH32 checksum, a block stored raw when compressing
it would not shrink it, and the frame's content checksum. `lz4.decompress`
reads a frame back and verifies both checksums, so a corrupted frame throws
rather than answering the wrong bytes. Frames written by the `lz4` command are
read, and the `lz4 -d` command reads the frames this writes.

#### `snappy`

`snappy.compress` writes the raw snappy block format: the uncompressed length
as a varint, then literals and copies tagged as the format says. There is no
framing or checksum in this format, so the two methods are the whole surface.
A block written here is one libsnappy's `snappy_uncompress` reads, and the
blocks libsnappy writes are read here.

#### `zstd`

`zstd.compress(text, level?)` and `zstd.decompress(bytes)` are the system
libzstd: the frame format `zstd -d` reads and the command writes. `level` is
3 by default and may be 1 to 22 (0 and negatives, which zstd reads as its own
fast levels, are accepted down to -131072). A frame that states its content
size is decoded into one allocation; one that does not is decoded by streaming.
The build links libzstd when the machine has it, and without it the calls
throw at the call instead of failing to link.

#### `xz`

`xz.compress(text, level?)` and `xz.decompress(bytes)` are the system
liblzma: the .xz stream `xz -d` reads and the `xz` command writes. `level` is
0 to 9, 6 by default, and the check is CRC64. Reading grows the output buffer
until the stream decoder reports the footer, so a stream of any size decodes.
The build links liblzma when the machine has it, with the same stub when it
does not.

#### `csv`

`csv.parse(text, header?)` reads RFC 4180: records separated by a newline
(CRLF or LF), fields by commas, a quoted field may hold a comma, a newline and
a doubled quote, and a trailing newline is not a record. With `header` true
(or an array of names) each record is an object keyed by the first record.
`csv.stringify(rows, header?)` writes arrays of fields, or objects (whose keys
make the header row unless the second argument is false), quoting only the
fields that need it.

#### `toml`

`toml.parse(text)` reads a TOML document into the objects, arrays and scalars
a program already walks: `[table]` headers, nested headers, `[[array of
tables]]`, dotted keys, inline tables, arrays, basic and literal strings,
integers, floats and booleans. A date or time is returned as the text it was
written with, because there is no date value to hand back.

#### `cbor`

`cbor.encode(value)` writes the value model as one CBOR item (RFC 8949): a
whole number in range is an integer, any other number a float64, strings are
text strings, arrays are major 4 and objects are major 5 with text keys.
`cbor.decode(bytes)` reads integers, both string kinds, maps, arrays, the
simple values and half, single and double floats, and refuses a truncated item
or trailing bytes.

#### `msgpack`

`msgpack.encode(value)` writes the value model in MessagePack: the smallest
integer form that holds a whole number, a float64 for the rest, strings as
str, arrays and objects as array and map. `msgpack.decode(bytes)` reads every
form the format defines for those kinds and refuses a truncated item or
trailing bytes.

#### `yaml`

`yaml.parse(text)` reads the block subset a configuration file uses: `key:
value` mappings nested by indentation, `- ` sequences (of scalars, of inline
`key: value` mappings, or of nested blocks), plain, single-quoted and
double-quoted scalars, `|` and `>` block scalars, the one-line `[...]` and
`{...}` forms, and the plain words null, true and false and numbers. A date is
returned as text. Tabs in indentation, anchors and aliases are refused with a
line number rather than guessed at.

#### `proto`

`proto.encode(value, schema)` and `proto.decode(bytes, schema)` are the
protocol buffers wire format. The schema is an object whose keys are the
field names in field order: a type string (`int32`, `int64`, `uint32`,
`uint64`, `sint32`, `sint64`, `bool`, `string`, `bytes`, `float`, `double`,
`fixed32`, `fixed64`) is a scalar field, `repeated ` before it makes it
repeatable, and a nested object is a nested message. A field the value does
not carry is not written; a field number the schema does not name is skipped
on reading.

#### `md`

`md.toHtml(text)` renders Markdown to HTML: ATX headings, fenced code blocks
(``` or ~~~), bullet lists, block quotes, horizontal rules and paragraphs,
with `**strong**`, `*em*`, code spans and `[text](url)` inline. Everything
that is not markup is escaped, so `<`, `&` and `"` in the text arrive as the
text they are.

#### `stream`

Every other read in the runtime is whole-buffer: `fs.readFile` allocates the
whole file and an HTTP body arrives as one string. `stream` is the chunked
alternative over a file descriptor. A handle is an opaque number, and the
descriptor stays the caller's to close.

```tandem
const fd = fs.open("large.bin", fs.O_RDONLY);
const reader = stream.reader(fd, 65536);   // chunk size; 64 KiB by default
let chunk = stream.read(reader);           // one chunk per read(2), null at EOF
while (chunk !== null) {
  consume(chunk);
  chunk = stream.read(reader);
}
stream.close(reader);
fs.close(fd);

const out = fs.open("copy.bin", fs.O_WRONLY + fs.O_CREAT + fs.O_TRUNC, 0o644);
const writer = stream.writer(out, 8192);   // bytes held before a flush
stream.write(writer, "hello ");
stream.write(writer, "world");             // still buffered
assert(stream.flush(writer) === 11);       // written out; returns the count
stream.close(writer);                      // flushes whatever is left
fs.close(out);
```

- `read` returns whatever one `read(2)` produced, so a pipe or socket chunk can
  be shorter than the buffer. `null` is the only end-of-file signal; a failure
  is thrown, never reported as a short or empty chunk.
- `write` buffers a string and returns how many bytes it accepted; it flushes
  once the buffer is full. `flush` returns the number of bytes it wrote, and
  `close` flushes before it releases the handle.
- There is no piping, no backpressure protocol and no Node `Stream` class:
  a reader is a buffer size, a descriptor and a position.

#### `Date`

A `Date` is one number -- milliseconds since the epoch -- with the constructor
and getters to read it as a calendar. It is a built-in class, so it can be
tested with `is` and subclassed like any other class.

```tandem
const now = new Date();                   // the current instant
const fromMs = new Date(1577934245678);   // 2020-01-02T03:04:05.678Z
const fromText = new Date("2020-01-02T03:04:05Z");
const local = new Date(2026, 11, 14, 12, 0, 0);  // year, month, day, ...
println(String(fromMs));                  // 2020-01-02T03:04:05.678Z
println(local.getFullYear() + "-" + local.getMonth());  // 2026-11
println(local.getUTCHours());             // the same instant in UTC
```

- No argument is now; one number is milliseconds; one string is the same ISO
  8601 subset `Date.parse` reads (a text that names no date is the invalid
  date, whose getters all answer `NaN`). One number is never a year.
- Two to six arguments are a calendar reading in **local** time: year, month
  (zero-based), day, hour, minute and second, with the rest defaulting to the
  start of the period. Years 0-99 mean 1900-1999, the platform's own rule.
  A value out of range rolls into the next one -- month 12 is January of the
  next year, day 32 the first of the next month -- because the platform's own
  calendar arithmetic normalises it.
- There is no seventh argument: a native function is called with six positional
  values, so `new Date(y, m, d, h, mi, s, ms)` raises a catchable `Error`
  instead of dropping the milliseconds -- `try { new Date(2026, 0, 1, 0, 0, 0,
  500); } catch (e) { … }` catches `"Error: new Date() takes at most six
  components: year, month, day, hour, minute, second"`. Pass an instant when you
  need millisecond precision.
- The getters are `getTime`, `getTimezoneOffset` (minutes *behind* UTC, so a
  zone east of Greenwich answers a negative number), `getFullYear`, `getMonth`,
  `getDate`, `getDay`, `getHours`, `getMinutes`, `getSeconds`,
  `getMilliseconds`, the same eight with a `getUTC` prefix, and `toISOString`.
- `String(d)`, `println(d)` and `d.toString()` give the ISO 8601 text, which is
  the format `Date.toISOString` has always printed.
- The class itself prints as `[class Date]`, the way every class does: before
  `Date` became one it printed `Date`, so `String(Date)` is the one place where
  logging text changed.
- The statics are unchanged: `Date.now()`, `Date.parse(text)`,
  `Date.UTC(year, month?, day?, hour?, minute?, second?)` and
  `Date.toISOString(ms?)` (alias `Date.iso`).

Strings, arrays, numbers and booleans have the usual methods and accept
Tandem functions as callbacks: `toLowerCase`, `padStart`, `slice`, `split`,
`replaceAll`, `map`, `flatMap`, `filter`, `reduce`, `reduceRight`, `find`,
`findIndex`, `findLast`, `findLastIndex`, `sort`, `join`, `splice`,
`copyWithin`, `toFixed`, `toString(radix)` and the rest. `findLast` and
`findLastIndex` search from the end, the index methods answer `-1` when nothing
matches, and `reduceRight` folds backwards with the same callback shape
`reduce` takes. Neither fold passes an index to its callback; see
[`docs/arrays.md`](docs/arrays.md).

A call reaches the same methods when the checker cannot name the receiver's
type. A value held as `any` binds the member by name at run time, so
`const xs: any = [3, 1, 2]; xs.toSorted()` answers what the typed call answers,
`valueOf` answers the number or the boolean itself, and `Array.from` and
`Array.of` are reachable through a value typed as `Array`. A name the receiver
does not carry is an error naming the call's line and column
(`Type error: array has no method 'padStart'`), never a fault and never an
invented answer. `tests/receivers.mjs` holds the compiler's member tables and
the runtime's name tables to the same surface
([`docs/tooling.md`](docs/tooling.md)).

`parseFloat` takes the longest numeric prefix (`parseFloat("12px")` is 12) and
reads the word `Infinity` when it is written exactly; `Number(text)` takes the
numeric literal grammar and no more, so `Number("Infinity")` is the value while
`Number("inf")` and `Number("nan")` are NaN;
`String.fromCharCode` and `String.fromCodePoint` build strings from code units
or code points; `Number.isInteger` and `Number.isFinite` answer for numbers
only. `Promise.prototype.finally` runs a callback on either outcome and passes
the original outcome through.

```tandem
const id = setTimeout((): void => { println("once"); }, 50);
clearTimeout(id);                 // a pending timer can be taken back

let ticks = 0;
const beat = setInterval((): void => {
  ticks++;
  if (ticks === 3) clearInterval(beat);
}, 100);
await delay(1000);                // nothing else needs to wait for the beat
```

Timers share one heap with `delay`, so `setTimeout` and `delay` order against
each other by deadline. `setInterval` re-arms before its callback runs, so an
interval cleared from inside its own callback stops at that tick; a callback
the loop had already dispatched still runs, but no further repeat is
scheduled. Extra
arguments are passed to the callback, an async callback may `await`, and a
callback that throws ends the program as an uncaught exception. A pending timer
keeps the loop alive: a program whose last act is `setTimeout` still runs its
callback before exiting.

Strings are UTF-8. `length`, indexing, iteration and the position-taking
methods (`slice`, `substr`, `charAt`, `at`, `indexOf`, `padStart`, …) count
**code points**, so `"héllo".length` is 5. `byteLength()` gives the byte
count, `codePoints()` and `codePointAt(i)` expose the code points, and
`graphemes()` splits into extended grapheme clusters following UAX #29
(combining marks, emoji ZWJ sequences, flag pairs, Hangul jamo, CR LF), with
the property tables generated from the Unicode database by
`tools/gen_unicode.py`. Case conversion covers ASCII, Latin-1, Latin
Extended-A, Greek and Cyrillic, one code point at a time. Byte-level matching
inside `includes`, `startsWith`, `replace` and friends is UTF-8-safe because
it compares whole byte sequences.

## How it works

```
source → tokens → AST → analysis → LLVM IR → clang -O3 → executable
         lexer.c  parser.c  analyze.c   irgen.c    build.c
```

- `compiler/lexer.c`, `compiler/parser.c` — front end.
- `compiler/types.c` — the static type lattice, subtyping, and the annotation
  tables the runtime uses.
- `compiler/analyze.c` — modules, scopes and symbols, name resolution, class
  hierarchies, static types, constant folding, dead-code removal, and check
  elimination. It runs to a fixpoint, because a variable's type depends on
  every write to it.
- `compiler/irgen.c` — LLVM IR.
- `compiler/build.c`, `compiler/main.c` — the driver: runtime caching, clang,
  and the command line.
- `runtime/*.c` — the runtime, compiled once and cached by a hash of its
  sources.

**Values** are 64-bit NaN-boxed words: a double, an integer immediate
(two's-complement -2^47..2^47-1), an immediate (`false`, `true`, `null`,
`undefined`, the host objects), or a heap pointer.

**Calling convention.** Every Tandem function is
`Value f(Value self, int argc, Value a0 … a5)`; functions with more than six
parameters or a rest parameter take an `argv` pointer instead. `self` is the
closure for Tandem functions and the receiver for method calls.

**Modules.** Each module's top-level code becomes one function; `tandem_entry`
calls the imported modules' initialisers in dependency order and then runs the
entry file. A module-level variable that is used from another function or
another module lives in a global cell, so every module sees the same variable.

**What the compiler optimises**

- *Unboxed numbers.* A value whose static type is `f64` stays a raw `double`
  in registers and is only boxed when it meets something dynamic. The analysis
  starts each variable from its declaration initialiser and re-analyses every
  function body on each pass, so a variable written by an expression that reads
  itself (`total = total + i`) still gets a useful type.
- *Check elimination.* A type check is dropped when the value's type provably
  satisfies the annotation, and turned into a compile error when it provably
  cannot. Operands of arithmetic and comparisons are checked the same way, with
  an inline fast path for the dynamic case.
- *Direct calls.* A call to a function the compiler can see is a direct call
  with arguments in registers; only genuinely dynamic calls go through the
  runtime trampoline.
- *Devirtualisation.* A method call is direct unless some class in the program
  overrides the method.
- *Inline caches.* A method call that cannot be devirtualised caches the class
  it last saw and the method that resolved to, per call site, and calls the
  method's code pointer directly on a match.
- *Constant folding and propagation* through `const` bindings, and *dead-code
  removal* for unreachable statements, constant conditions and unused
  declarations.
- *Closures* capture only what they use; a captured variable lives in a heap
  cell, everything else in a stack slot that LLVM promotes to a register.
- *Amortised string building.* `s = s + e` and `s += e` on a local variable
  that provably always holds a string append in place when nothing else refers
  to the buffer, so building a string in a loop is linear rather than
  quadratic. Every other read of that variable marks the buffer shared first.
- *In-place array append.* `arr.push(v)` on an array the compiler can see
  stores into spare capacity inline and only calls out to grow.
- *Coroutines and async* run on their own stacks, so `yield` and `await` are
  single calls into the runtime rather than a state machine. A `for … of` over
  a generator the compiler can see resumes it directly, without an iterator
  object or a result allocation per step.
- *Parallel backend.* A program with enough functions is split into modules
  that `clang` compiles concurrently and the results are linked. Code
  generation is most of the cost of compiling a large program; the front end is
  a few percent of it.

**Threads.** A running Tandem program has one event-loop thread and never runs
Tandem code on another: the allocator and collector are not thread-safe, and
coroutines are cooperative. Blocking native calls that would otherwise freeze
every timer and socket -- `getaddrinfo` and `res_query` behind name
resolution -- run on
a small adaptive pthread pool instead. The pool starts lazily with one worker,
grows while the queue is non-empty and every worker is busy (up to `2*ncpu`
for blocking work, `max(1, ncpu-1)` for CPU work), and idle workers retire
after 30 seconds down to one. Its queue is bounded, so submission applies
backpressure instead of growing without limit. Workers exchange only plain C
data (byte buffers, fds, `addrinfo` results); their completion callbacks run
back on the event-loop thread where `Value`s are safe. `TANDEM_WORKERS` and
`TANDEM_WORKERS_MAX` override the sizing; the details are in
`docs/worker-pool.md`.

**What is still dynamic**: calls through values the compiler cannot see,
arithmetic on values of unknown type, indexing, member access on `any` or
interface-typed values, and method calls that a subclass overrides.

## Limits

- Undefined variables, redeclarations, use before declaration, assignment to
  `const`, `yield`/`await`/`break`/`continue`/`return` out of context, wrong
  argument counts and provably wrong types are **compile errors**.
- Array element types are tracked: reads, iteration and the element-preserving
  methods keep the element type, and `push`/`unshift`/`fill`/index assignment
  are checked against it. A value that reaches an array as `any` can still
  change what it holds, so annotated arrays keep their run-time checks.
- Setting a property on a value that is not an instance or an object literal
  (`obj.x = 1` on a number) is an error.
- Memory: automatic values are reclaimed by the conservative garbage
  collector; manual buffers (`memory.alloc` / `memory.free`) are released
  explicitly, with run-time double-free and use-after-free detection and
  compile-time ownership checks where provable. The collector may retain a
  dead object that a stale word still points to; it never frees a live one.
- Expressions and blocks may nest 32768 levels deep (`-DTANDEM_MAX_DEPTH` at
  build time changes it); the front end is recursive, and the limit keeps a
  pathological input from overflowing the C stack.

Not included: nothing on the generics surface that is documented above; the
remaining limits are the ones listed in the Memory section. (Parameter types
are inferred from call sites when every call is direct, local types through
their writes, and return types from the returned expressions; annotations
remain the contract.)

## Where it came from

Tandem started as the λanguage from Mihai Bazon's tutorial
[How to implement a programming language in JavaScript](http://lisperator.net/pltut/).
The first Tandem implementation was a tree-walk interpreter in JavaScript; it
was replaced by a compiler written in TypeScript that ran on Bun, and that in
turn by the C compiler described here. The earlier implementations have been
removed.

## Project status

Tandem is a personal project, published as it is. It comes with no warranty and
no commitment to fix bugs, review pull requests or publish releases on any
schedule. Forks are welcome and are expected to stand on their own. This
paragraph is a statement of intent, not part of the licence terms.

## Roadmap

The work planned for 2027 is below. Dates are targets, not commitments, and
each milestone names the measure that says it landed. The performance measures
are the 22 rows in [docs/benchmark-results.md](docs/benchmark-results.md),
compared with `clang -O2` C at 1.00x.

| Milestone | Target date | Work and measure |
| --- | --- | --- |
| M0 — Baseline and gates | 31 January 2027 | A fuzz corpus for the front end and binary readers, and a benchmark gate in CI that fails on a regression. Landed when CI fails on an injected regression. |
| M1 — Numeric calling convention | 28 February 2027 | Specialised numeric entry points beside the boxed calling convention when every parameter and the return are statically `f64`. Measure: `nbody` (1.39x) and a call-heavy probe, no row regressing. |
| M2 — Unboxed locals and elements | 31 March 2027 | An unboxed `f64[]` layout, unboxing for captured numeric locals and module-level numeric cells, and callback specialisation in the array builtins. Measure: `collection` (2.86x) to 1.50x or under. |
| M3 — Strings | 31 May 2027 | A growable text buffer and a byte-index read path that does not pay the code-point guard. Measure: `string-parts` (12.94x) to 2.00x or under. |
| M4 — Aggregate layout | 30 June 2027 | Escape analysis and unboxed layout for classes whose fields are all numbers. Measure: `nbody` (1.39x) to 1.10x or under; `map-set` re-priced. |
| M5 — Collector stack maps | 31 August 2027 | Opt-in precise stack maps beside the conservative scan, stress-tested with `TANDEM_GC_STRESS=1`. Measure: live bytes and pause time; no row regressing. |
| M6 — Release hardening | 30 September 2027 | Reproducible-release check, signed releases, and macOS release checks on a Mac the project can run. Landed when checksums verify on all three platforms. |
| M7 — Specification | 30 November 2027 | A language specification, a grown conformance corpus, and a draft compatibility contract. Landed when the specification and the tree agree. |
| M8 — Project shape | 31 December 2027 | Contributing guide, code of conduct, security policy, a package format with one worked external package, and two or more external contributors. |

## Licence

MIT. See [`LICENSE`](LICENSE).
