# The Tandem Manifesto

*A declaration for a small language that goes all the way down.*

---

## Preface

This is not the manual. [`SPEC.md`](SPEC.md) is the language specification and
[`README.md`](README.md) is the short front door; [`AGENTS.md`](site/public/AGENTS.md)
is the one-file agent guide. Together they document the language, the commands
and the semantics, line by line. This document is the position behind the
manual: what Tandem is, what it believes, how it is built, and what it refuses
to become. It is written for whoever comes next -- contributor, user, skeptic,
or agent.

The rule of this document is the rule of the project: if a claim here cannot be
traced to code, a test, or a benchmark in this repository, treat it as a bug in
this document. A manifesto that asserts more than the machine can prove is just
advertising.

---

## I. The thesis

Here is the whole idea, running:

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

It reads like TypeScript. It runs like C.

Tandem is a small, TypeScript-flavoured language that compiles to **native
code**: one binary, no VM. The compiler and the runtime are both written in C,
and the runtime -- values, strings, arrays, closures, classes, coroutines,
promises, the event loop, the garbage collector, sockets, HTTP, crypto -- is
linked into every program.

That sentence contains a bet: that a language can be **pleasant at the
surface** and **honest at the bottom** at the same time. Tandem does not
interpret itself into a slower world and call it convenience. It does not
throw away types to gain dynamism. It does not import a package ecosystem to
gain a standard library. It keeps the surface small and familiar, keeps the
machine visible, and refuses to choose between safety and speed where the
compiler can prove the difference.

The rest of this document says what that bet commits us to.

---

## II. The project is five things

1. **A language.** A TypeScript-flavoured surface with classes, interfaces,
   generics, coroutines, async/await, exceptions, modules, closures and a
   handful of carefully chosen host objects.
2. **A compiler.** The C sources under `compiler/` -- lexer, parser, type
   system, analyser, IR generator, own x86-64 backend, module loader, builtin
   tables, build driver, source tools and CLI -- that turn source into a
   native binary.
3. **A runtime.** The C sources under `runtime/` that implement the dynamic
   half of the language: values and the heap, strings, arrays, classes,
   coroutines and the scheduler, crypto, gzip, the network stack, the file
   system, the process and its signals, regular expressions, and the worker
   pool.
4. **A tool.** One binary, `bin/tandem`, with the commands in
   [`SPEC.md`](SPEC.md) §13 -- run, build, check, fmt, lint, test, repl, pkg,
   wasm, asm, web, exports, update and the rest -- and a Makefile that builds
   it.
5. **A body of evidence.** More than <!--case-count-floor-->400<!--/case-count-floor--> test cases, 14 example programs, 15 benchmarks
   paired against hand-written C, the demos under `demos/`, and the table
   generators under `tools/`. Every `.tdm` program under `tests/cases` is a
   case; `./tests/tooling.sh --case-count` prints the exact number from the
   tree.
   Without these, the first four are only intentions.

---

## III. Ten convictions

### 1. Read like TypeScript; run like C.

Familiarity is a feature. A developer should be able to sit down with Tandem
knowing TypeScript and be productive before reading a manual: `let` and
`const`, `fn` and arrows, `if`/`while`/`for`, classes with constructors and
getters, interfaces, generics, `async`/`await`, template literals, exceptions.

But familiarity is only the entrance. The exit is a real executable: one
binary, no VM, with the runtime ordinary C linked into the result. Nothing
about the friendly surface is allowed to become an interpreter in the final
artifact. The language's comfort is a property of the front end, not a tax on
the back end.

### 2. Annotations are a contract, and contracts are enforced at the earliest point that can.

Types in Tandem are optional to write and impossible to ignore when written.
The compiler proves what it can and reports those errors at compile time.
Whatever it cannot prove is checked at run time, at the boundary where a value
is bound: `let`/`const`, parameters, returns, assignment to a typed variable,
to a typed array element, to a typed field, and calls through a
function-typed variable.

This is the central discipline: **no annotation is decoration.** A type is a
promise made to the compiler, and the compiler is obliged to keep it either by
proof or by check. `any` exists as an explicit opt-out -- a deliberate
surrender of checking -- never as the default. `unknown` exists as the honest
"we don't know yet".

The same discipline scales down to elements and up to interfaces. Array
element types are tracked through reads, iteration and element-preserving
methods; `push`, `unshift`, `fill` and index assignment are checked against
them. An interface is a compile-time contract that a class must satisfy, and
an interface-typed value is checked at run time to be an instance of a class
that implements it. Object literals get exact structural types, so
`{ x: 1, y: 2 }` knows its own shape, and property reads are typed.

The rule is simple to state and hard to keep: **the checker's word and the
runtime's check must never disagree about what a program means.**

### 3. Compile the whole program, so the optimiser can know.

Tandem compiles a program as a program. The analyser sees every module, every
class, every override, every call site. That knowledge is not wasted:

- A call to a function the compiler can see is a direct call with arguments in
  registers.
- A method call is devirtualised to a direct call unless some class in the
  program overrides the method.
- When override makes devirtualisation impossible, the call site gets an
  inline cache: it remembers the class and resolved method it last saw and
  calls the code pointer directly on a match.
- A value whose static type is `f64` stays a raw `double` in registers and
  is boxed only when it meets something dynamic.
- Type checks are deleted when the static type proves the annotation, and
  turned into compile errors when it proves the opposite.
- Closures capture only what they use; everything else stays a stack slot that
  the backend promotes to a register.
- `s += e` on a local string appends in place when nothing else refers to the
  buffer, so building a string in a loop is linear, not quadratic.
- `arr.push(v)` on a known array stores into spare capacity inline and only
  calls out to grow.
- `for ... of` over a generator the compiler can see resumes it directly,
  without an iterator object or a result allocation per step.
- A large program is split into modules that compile concurrently.

Optimisation here is not a plugin added later. It is what you get when the
compiler is allowed to know everything at once, and when the runtime is
designed so the fast path never has to leave the generated code. The whole
program is the unit of compilation; the whole program is also the unit of
truth.

### 4. The runtime is part of the language.

Most languages draw a line: the compiler is the language, and whatever library
happens to ship with it is an implementation detail. Tandem refuses that line.
Coroutines, promises, the event loop, the garbage collector, strings, arrays,
classes, crypto, gzip, sockets, HTTP, WebSockets, HTTP/2 and Unicode are part
of what the language *is*, because a program in the language has to be able to
use them.

That is why the runtime is written in C, next to the compiler, under the same
roof, with the same discipline. It is compiled once and cached by a hash of
its sources. Its ABI is documented in `runtime/tandem.h` as a contract, not an
accident: the compiler writes into runtime object layouts directly, and
`tandem_layout_check` verifies at start-up the offsets it relies on.

It is also why the project implements what it can itself. SHA-256, SHA-1,
SHA-512, MD5, HMAC, PBKDF2 and AES-256-GCM live in `runtime/crypto.c` with no
external library. gzip/DEFLATE compression and decompression live in
`runtime/gzip.c` with no zlib. Unicode property and grapheme tables are generated from the Unicode
database by `tools/gen_unicode.py`; HPACK tables by `tools/gen_hpack.py`.
TLS is the one place where the machine's OpenSSL is used -- loaded with
`dlopen` at first `https://` request, so a machine without it still builds and
runs plain HTTP.

The runtime is not where we put things we didn't feel like designing. It is
where the language keeps its promises.

### 5. Concurrency is the default; threads are a quarantine.

Tandem programs run on stackful coroutines. Every coroutine owns a stack;
switching saves the six callee-saved registers and the stack pointer, which is
all a cooperative switch needs on x86-64. Generators, async functions and the
main program all run on coroutine stacks. That is why `yield` and `await` are
single calls into the runtime instead of a compiler-generated state machine --
and why `for ... of` over a generator can be a direct resume.

Sockets are non-blocking and integrated with the same scheduler: an operation
that cannot proceed parks its coroutine, and the event loop polls. A server
and a client can run in the same program, with timers still firing, without a
thread in sight.

Threads exist in exactly one place: the native worker pool, and there they are
quarantined. A pool thread never runs Tandem code and never touches the Tandem
heap, the GC, `Value`s or coroutines. Jobs receive plain C data and return
plain C data; `done` callbacks run back on the event-loop thread. Blocking
`getaddrinfo()` and `res_query()` (MX/TXT/SRV) are the reason the pool exists
-- a resolver can spend seconds while every timer waits behind it -- and the
pool is bounded, backpressured and capped so that "offload it" never becomes
"spawn without limit".

The belief: concurrency should be cheap and ordinary; parallelism should be a
deliberate, bounded, C-shaped exception.

### 6. Memory is automatic; control is explicit when you ask for it.

By default, memory is managed. The runtime has a conservative mark-and-sweep
garbage collector. Allocations come from an arena. Roots are the program's
globals, the C stacks of the program and of every coroutine, and the runtime's
own state. It never frees a live object; it may retain a dead one that a stale
word still points to; freed blocks are reused, so a program that allocates in
a long loop stays flat instead of growing. `memory.collect()` forces a
collection, `memory.liveBytes()` reports the live set, `TANDEM_GC_OFF=1`
disables collection, and `TANDEM_GC_STRESS=1` collects on every allocation to
shake out root bugs.

For the cases where the program knows better, there is a manual API:
`memory.alloc`, `memory.write`, `memory.read`, `memory.writeString`,
`memory.readString`, `memory.size`, `memory.free`. Manual accesses are
checked. Reading or writing a freed buffer is a `Use after free` error; freeing
twice is a `Double free`; an offset outside the block is an out-of-bounds
error. The compiler proves what it can ahead of time: a variable that has
certainly been freed cannot be used or freed again on any path. The analysis
is flow-sensitive; branches join, loops are conservative, and re-assignment
re-owns.

Ownership is affine. A manual buffer has one owner: storing it into another
variable, passing it to a Tandem function, or returning it moves it, and using
the source afterwards is a `Use after move` error. Builtins and host methods
(`memory.read`, `memory.size`, `println`, ...) borrow. `&expr` makes a shared
borrow explicit and `&mut expr` an exclusive one: `inspect(&buf)` passes the
buffer without moving it, and borrowing a moved or freed buffer is an error.
Shared borrows may coexist, an exclusive one is alone, and moving or freeing a
borrowed owner is an error. The `memory` builtins borrow implicitly. Temporary
borrows end with their statement and stored ones with their block. A
conditional move is only certain when every path moved it. Move and borrow
checking are compile-time and conservative, with the run-time checks as the
backstop for actual frees. Remaining borrow work is sketched in
[`docs/borrow-checking.md`](docs/borrow-checking.md).

Memory safety and manual control are a dial, not a fork. The default is safe.
The escape hatch is still checked.

### 7. Depend on the machine, not on a movement.

Tandem needs a C compiler and `make` to build the compiler. Compiling a
program uses `clang` (LLVM) as the default code generator today, and a release
archive carries its own `clang`, `ld.lld` and the LLVM libraries they load; the
v5 arc in [`docs/without-llvm.md`](docs/without-llvm.md) replaces that with
Tandem's own IR, x86-64 code generator, ELF/Mach-O writer and a runtime ported
to Tandem, with LLD kept as the bundled linker. No Bun. No Node. Packages are
`package.tdm` and TOON manifests managed by `loki`, not a `node_modules` tree.

The runtime caches itself under `$XDG_CACHE_HOME/tandem` (or `~/.cache/tandem`)
by a hash of its sources. HTTPS uses the system OpenSSL when it is installed,
loaded at runtime; plain HTTP and TCP sockets need nothing. The Unicode and
HPACK tables are generated and checked in, so a build does not need Python
either -- the generators are for maintainers, not users.

This is not minimalism as an aesthetic. It is a claim about longevity: a
language that can be built from a C compiler and a Makefile in ten years is a
language that can still be built in ten years. A language should not require a
package manager to say hello.

### 8. The toolchain must fit in one hand.

One binary. The core commands:

```sh
bin/tandem run   examples/01-hello.tdm
bin/tandem build examples/01-hello.tdm -o hello
bin/tandem check examples/01-hello.tdm
bin/tandem ir    examples/01-hello.tdm
bin/tandem asm   examples/01-hello.tdm
```

`-O0` through `-O3` selects the optimisation level (default `-O3`); `--keep`
leaves the generated IR next to the binary. `TANDEM_CC` names the compiler for
generated code, `TANDEM_RUNTIME` the runtime source directory, `TANDEM_JOBS`
the number of backend processes, and `TANDEM_BACKEND` / `--backend` picks the
code generator (`llvm` is the default; `own`, the in-flight x86-64 backend, is
described in `docs/own-parity.md`).

The `ir` and `asm` commands are not debugging leftovers. They are part of the
contract: a language that optimises aggressively owes its users a way to see
what it did. You can read the IR your program became. You can read the
assembly. There is no hidden build system between you and the machine.

### 9. A language should be fun enough to draw with.

`demos/spinning-car.tdm` renders a spinning 2026 F1 car in colour in the
terminal: a low-poly model rasterised into a z-buffered character grid with
per-part colours, ambient + diffuse + specular lighting, ordered dithering,
contour lines where the surface breaks, a turntable with a grid and a shadow,
and wheels that spin. It sizes itself to the terminal.

That demo is not a toy detour from the serious business of language design. It
is a test: the language must be expressive enough to write a small renderer, a
web server, a coroutine pipeline and a text adventure without dropping into C.
`examples/11-web.tdm` runs an HTTP server and client in one program, on one
thread, with the event loop interleaving them. If the language cannot carry
ordinary, joyful programs, its type system is a museum piece.

### 10. No claim without evidence.

Every feature is expected to arrive with a test that proves it works and,
where it can fail, a test that proves it fails for the right reason. The suite
is several hundred cases. Each case is a `.tdm` program compiled with `-O1` and run from
the repository root, judged by directives at the top of the file:

```tandem
//! expect: <regex>    the program must fail and stderr must match
//! stdout: <regex>    stdout must match
//! env: NAME=value    extra environment; $ROOT expands to the repo root
```

With no directive, the program must compile and exit zero. A case passes
whether the compiler or the runtime reports the expected error -- what matters
is the observable behaviour, not which C file noticed.

Benchmarks are paired: the same program in Tandem and in hand-written C. Each
program prints its own elapsed time, so process start-up is excluded; the
table reports the ratio. `benchmarks/bench-fast.sh` repeats each run and keeps
the fastest, which is steadier on a busy machine.

Examples run under `examples/run-all.sh`. The demo is run by hand. The
documentation is part of the repository. Even verification is packaged: under
`.cursor/skills`, `verify-tandem` drives the real CLI end to end and records
evidence, and `verify-unicode` exhaustively checks UTF-8 round-tripping and
grapheme partition invariants against the real `runtime/core.c`.

A claim that is not tested is a wish. We try not to ship wishes.

---

## IV. The language we promise

This section is the surface, in full. It restates the contract the compiler and
runtime must keep.

### 4.1 Values and declarations

```tandem
let count: f64 = 0;        // annotations are optional
const label: string = "items";
let id: f64 | string = 7;  // unions
let xs: f64[] = [1, 2, 3]; // arrays
let f: (a: f64) => f64 = n => n + 1;
let g: fn = n => n;           // any function
let nothing: any = null;      // opt out of checking
```

The type vocabulary: `i8 u8 i16 u16 i32 u32 i64 u64 f64`, `char`, `string`,
`boolean` (or `bool`), `void`,
`null`, `undefined`, `any`, `unknown`, `T[]`, unions with `|`, function types
(`fn`, or `(a: f64) => string`), and the name of a class, an interface or an
enum.

A `_` may separate the digits of a numeric literal — `1_000_000`,
`0xFF_FF_00_00`, `0b1010_1010` — and is never part of the value. A separator
has to sit between two digits.

`type` names an annotation:
```tandem
type Id = string | f64;
type Handler = (req: string) => string;
type Pair<T> = [T, T];
```
An alias is erased: using it is using what it names, so it works anywhere an
annotation does, including for a generic and for a class. It cannot refer to
itself, and a diagnostic quotes the alias rather than what it expands to.

`enum` declares a nominal numeric type:
```tandem
enum Color { Red, Green = 5, Blue }   // Red = 0, Green = 5, Blue = 6
const c: Color = Color.Blue;
println(String(c));                   // "Blue"
println(Color[5]);                    // "Green"
```
Members count from zero, an explicit value moves the counter and a member
without a value continues from the one before it. An enum value is numeric, so
it is accepted where a numeric width is wanted; a bare integer is not accepted
where the enum is wanted, so a `Color` can only come from the enum. The
declaration also builds the reverse table: `Color[5]` is the name of the member
whose value is 5, and `String(c)` on an enum value is the name of its member.

`expr as Type` asserts a type the checker cannot prove:
```tandem
const cfg = JSON.parse(text) as Config;
```
The assertion is trusted for a class or an interface — it only changes what the
checker believes, and a wrong one fails at the first use (a member that the
value does not have, or a method it cannot call). A primitive has to change the
value's representation, so an assertion to a numeric width, `string` or `boolean` is
enforced where it is written and panics with the type it found instead.

`<<`, `>>` and `>>>` are 32-bit bitwise shifts with C/JS semantics, and `&`,
`|`, `^` and `~` are the bitwise operators. `a ?? b` falls back when `a` is
`null` or `undefined`.

Optional chaining `a?.b`, `a?.[k]` and `a?.()` short-circuits the rest of the
chain: a nullish link yields `undefined` for the whole chain instead of a
runtime failure, and no later get, method call or index expression is
evaluated. The result is typed `T | undefined`, so the checker makes you handle
the nullish case, and nothing can be assigned through a chain.

Regular expression literals (`/pattern/flags`) are values with `test`, `exec`,
`match`, `matchAll`, `replace`, `split` and `toString`; the matcher supports
classes, groups, alternation, anchors, word boundaries, quantifiers,
backreferences, lookahead and lookbehind, and Unicode property escapes.
Flags are `g`, `i`, `m`, `s`, `u` and `y`.

### 4.2 Functions

```tandem
fn add(a: f64, b: f64): f64 { return a + b; }
fn double(n: f64): f64 { return n * 2; }
const mul = (a: f64, b: f64): f64 => a * b;
const describe = (n: f64): string => {
  if (n < 0) { return "negative"; }
  return "not negative";
};
const square = n => n * n;                            // one parameter, no parens

fn greet(name: string, greeting: string = "Hello"): string { … }
fn tag(label: string, suffix?: string): string { … }
fn total(...values: f64[]): f64 { … }
total(...[1, 2, 3]);
```

Function declarations are hoisted within their block, so mutual recursion
works. A named function expression (`fn self(n) { … }`) can call itself. Every
statement ends with `;`.

### 4.3 Control flow

```tandem
if (x > 0) { … } else if (x < 0) { … } else { … }
const sign = x > 0 ? "pos" : "neg";

while (cond) { … }
do { … } while (cond);
for (let i = 0; i < 10; i++) { … }
for (const item of items) { … }      // arrays, strings and coroutines
for (const key in object) { … }      // own keys; on an instance, fields too (inherited)
break; continue;
outer: for (const row of grid) {     // a loop may be labelled
  for (const cell of row) { if (cell < 0) break outer; }
}
switch (c) { case Color.Red: …; case Color.Green: …; case Color.Blue: …; }
// A switch over an enum must name every member, or have a `default`.

defer { close(); }                  // runs when the block exits
defer memory.free(buf);
```

`defer` runs its statement when the block that directly contains it exits, on
every path: normal exit, `return`, `break`, `continue` and exception unwinding,
in reverse registration order. It runs only if the statement was reached; the
scope of a `defer` in a loop body is one iteration. The ownership checker for
manual buffers applies deferred frees at the block's exit, so a buffer is still
usable before then and counts as freed after.

### 4.4 Exceptions

`throw` raises a value; `try`/`catch` catches it; `finally` always runs. An
exception unwinds the call stack until a handler catches it. An async function
that lets one escape rejects its promise, and awaiting that promise re-raises
it.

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

`finally` runs on every exit from the block, including `return`, `break` and
`continue`; a `return` or `throw` inside `finally` overrides whatever was
leaving.

Runtime type errors -- wrong operand types, out-of-range indexes -- are not
catchable exceptions. They stop the program. Exceptions are a language
feature; type errors are a violation of the language's contract.

An array index is one of those checks, and it is a range check: `xs[i]` with an
`i` outside `0..xs.length-1` -- past the end, negative, or not a whole number --
is a range panic that names the index, the length and the location of the
indexing expression, the same contract a manual buffer follows. An array keeps
the length it was built with; `push` and `unshift` are how it grows, so
`xs[xs.length] = v` is an error rather than an append.

### 4.5 Template literals

```tandem
const name = "world";
println(`hello ${name}`);
println(`1 + 1 = ${1 + 1}`);
println(`multi
line`);
```

Backtick strings interpolate `${ … }` (any expression, nested templates
included), keep newlines, and understand the same escapes as ordinary
strings, plus `` \` `` and `\$`: `\n`, `\t`, `\r`, `\0`, `\e`, `\xNN`,
`\uNNNN`, `\u{NNNNNN}` and `\\`.

### 4.6 Coroutines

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
for (const v of counter(3)) { … }   // drives it to completion
[...counter(3)];                    // collects the values
yield* other();                     // delegates to another coroutine or array
```

### 4.7 Async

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

`async fn*` declares an async generator: its body may both `await` and
`yield`, `next()` returns a promise, and `for await` drives it (an array or
string works there too, each step awaited):

```tandem
async fn* ticker(n: f64) {
  for (let i = 0; i < n; i++) { await delay(1); yield i; }
}
for await (const v of ticker(3)) { println(v); }
```

### 4.8 Classes

```tandem
abstract class Shape {
  name: string = "shape";
  constructor(self: Shape, name: string) { self.name = name; }

  abstract area(self: Shape): f64;
  describe(self: Shape): string { return self.name + ": " + self.area(); }

  get label(self: Shape): string { return "[" + self.name + "]"; }
  set label(self: Shape, v: string) { self.name = v; }

  static count: f64 = 0;
  static of(name: string): Shape { … }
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

The class rules are part of the language, not implementation trivia:

- Fields have an optional type and an optional initialiser. Initialisers run
  in declaration order, before the constructor body (for a derived class,
  after `super(...)` returns).
- A class without a constructor gets an empty one; a derived class without one
  forwards all of its arguments to its parent.
- A method call is a direct call when no class in the program overrides the
  method; otherwise it dispatches on the instance's real class. The compiler
  sees the whole program, so it knows the difference.
- `abstract` classes cannot be instantiated, and a concrete class must
  implement every abstract method it inherits.
- `private`, `protected` and `public` (the default) control visibility of
  fields, methods, accessors and constructors. `private` is reachable only
  from the class itself (nested closures included); `protected` also from
  subclasses. A member that implements an interface must be public. Visibility
  is checked at compile time and costs nothing at run time.
- A subclass may shadow an inherited field. Both slots exist: base-class code
  keeps addressing the base slot, derived code the derived one, and a dynamic
  lookup by name (through `any`) finds the most derived.
- Classes may be declared inside functions and blocks. They are block-scoped,
  created when the block runs, and their methods capture the enclosing scope
  like any closure. A class value always lives in a global cell, so methods of
  a nested class can reach their own class; two live invocations of the same
  declaration share that cell (the latest class wins for `is`-style
  checks).
- `String(instance)` calls a user-defined `toString()` when there is one, and
  `JSON.stringify` writes the fields as an object.
- Methods may be `async`, generators (`*name()`), or take a method as a value
  (`const f = r.area;`). A method names its receiver as its first parameter,
  whose type is the declaring class, and the body writes that name.

### 4.9 Interfaces

```tandem
interface Sized {
  size(): f64;
  name: string;
}

class Team implements Sized { … }

const s: Sized = new Team();
s.size();
```

An interface is a compile-time contract: `implements` checks that the class
provides every member with a compatible type, and an interface-typed value is
checked at run time to be an instance of a class that implements it. Object
literals also satisfy interfaces structurally when they have every member with
a compatible type.

### 4.10 Generics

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

Type arguments are inferred from arguments at call sites (and joined when a
parameter appears more than once), or given explicitly (`id<f64>(3)`,
`new Box<f64>(1)`); they are checked against `extends` constraints, and
members of a generic class are typed through the receiver's arguments.
Generic arrow functions work too: `<T>(x: T): T => x`. Base clauses carry
type arguments as well: `class Sub extends Base<f64>` and
`implements Has<string>` are instantiated along the hierarchy.

### 4.11 Object literals

```tandem
const point = { x: 1, y: 2 };
point.x = 5;                 // existing properties stay typed
const info = { name, nested: { ok: true } };
point["x"];                  // string indexing
```

An object literal has an exact structural type (`{x: f64, y: f64}`), so
property reads are typed and assigning a wrong type to a property is a
compile error. Adding a property to a typed object is rejected; use `any` for
a dynamic bag. At run time objects are ordinary maps: `JSON.stringify` writes
them, `JSON.parse` produces them, and `println` shows them as `{ x: 1 }`.

### 4.12 Modules

Every file is a module. Anything declared at the top level can be exported,
and imports name what they want:

```tandem
// lib/geometry.tdm
export const PI: f64 = 3.14159;
export fn area(r: f64): f64 { return PI * r * r; }
export class Vec { … }
export let made = 0;
export default fn version(): string { return "1.0"; }
```

```tandem
// main.tdm
import version from "./lib/geometry.tdm";          // default export
import { area, Vec } from "./lib/geometry.tdm";    // named exports
import { area as circleArea } from "./lib/geometry.tdm";
import * as geo from "./lib/geometry.tdm";         // namespace: geo.area(…)
import "./lib/geometry.tdm";                       // run it for its effects

export { Vec };                                    // re-export an import
export { area } from "./lib/geometry.tdm";         // re-export from elsewhere
export * from "./lib/geometry.tdm";                // re-export every name
export * as geo from "./lib/geometry.tdm";         // re-export as a namespace
export default class App { … }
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
- `export * from` forwards every named export except `default`; an explicit
  export of the same name wins. `export * as name from` exports one
  namespace object under `name`.
- Paths resolve against the importing file's directory; `.tdm` is added when
  the path has no extension.
- Each module is compiled once and initialised once, in dependency order,
  before the importing module's code runs. Imports may form cycles.
- An imported binding is the exporting module's variable, not a copy: if a
  module increments an exported `let`, every importer sees the new value.
- A module's top-level code may use `await`.

### 4.13 Built-ins and host objects

`print`, `println`, `delay(ms)` (a promise), `assert(cond, message?)`,
`Number`, `String`, `Boolean`, and the host objects `Math`, `JSON`,
`Promise`, `terminal`, `base64`, `gzip`, `crypto`, `memory`, `net`, `http`, `fs`
and `os` -- with `ws` and `h2` joining them in the networking surface. `Map`,
`Set`, `Error` and `Date` are classes rather than host objects, so the type
system sees them: see §4.16 for `Error`, and `Date` is one number of
milliseconds since the epoch with a constructor that accepts an instant, an ISO
string or calendar components, and getters for both the local and the UTC
calendar. Reading a calendar is the one place the language asks the platform,
so its arithmetic is the platform's: a month of 12 rolls into the next year
because `mktime` normalises it.

```tandem
terminal.size            // [columns, rows]; also .columns, .rows, .isTTY
base64.encode("foobar")  // "Zm9vYmFy"; also decode, encodeUrl, decodeUrl
gzip.compress(text)      // gzip bytes; gzip.decompress reverses it
crypto.sha256("abc")     // hex digest; also md5, sha1, sha512, hash(algo, data)
crypto.hmac("sha256", key, data)                   // hex
crypto.pbkdf2("sha256", password, salt, iterations, keyLength)   // hex
crypto.randomBytes(16)   // i64[]; also randomHex(n), randomInt(min, max), uuid()
crypto.aesEncrypt(key, iv, plaintext, aad?)        // base64 of ciphertext + tag
crypto.aesDecrypt(key, iv, data, aad?)             // plaintext; fails if tampered
crypto.equal(a, b)      // constant-time comparison
```

`os` is the process and system object, covering both the C/POSIX process
surface and the Node `process`/`os`/`child_process` shapes:

```tandem
os.execSync("date")                 // shell command, stdout; throws on failure
const r = os.spawnSync("git", ["status", "--short"])
r.status                            // exit code; r.stdout, r.stderr
await os.exec("sleep 1; echo done") // promise form runs on the worker pool
os.getenv("HOME")                    // also os.setenv, os.env, os.environ()
os.pid                              // os.ppid, os.platform, os.arch, os.argv
os.cpus().length                    // os.totalmem(), os.userInfo(), os.uname()
os.onSignal(os.SIGINT, (sig: i64): void => { println("caught"); })
const pid = os.fork()               // 0 in the child; also execv, waitpid, pipe
```

Strings, arrays, numbers and booleans have the usual methods and accept
Tandem functions as callbacks: `toLowerCase`, `padStart`, `slice`, `split`,
`replaceAll`, `map`, `flatMap`, `filter`, `reduce`, `reduceRight`, `find`,
`findIndex`, `findLast`, `findLastIndex`, `sort`, `join`, `splice`,
`copyWithin`, `toFixed`, `toString(radix)` and the rest. `flatMap` flattens one
level of whatever its callback returns (an array spreads, anything else is a
single element); `splice` removes in place and returns what it removed;
`copyWithin` moves a run of elements inside the same array. `find` and its
siblings take `(value, index, array)` and search forwards or backwards —
`findLast` and `findLastIndex` start at the end — with `-1` for a missing
index and `undefined` for a missing value. `reduceRight` folds from the last
element backwards, with the same `(accumulator, value, array)` callback
`reduce` gives, and the same panic on an empty array with no initial value.
Neither fold passes an index to its callback, unlike JavaScript; see
[`docs/arrays.md`](docs/arrays.md) for why and for the change that would have
to move both folds together.

The global functions are `print`, `println`, `assert`, `delay`, `Number`,
`String`, `Boolean`, `parseInt`, `parseFloat`, `setTimeout`, `setInterval`,
`clearTimeout` and `clearInterval`. `parseFloat` takes the
longest numeric prefix and stops at the first character that cannot continue
the number, so `parseFloat("12px")` is 12 and `parseFloat("px")` is `NaN`.
`String.fromCharCode` and `String.fromCodePoint` build a string from code units
or code points, and `Number.isInteger` and `Number.isFinite` answer for numbers
only — a string is not coerced. `Promise.prototype.finally` runs a callback on
either outcome, ignores its result and passes the original outcome through; a
throw inside it replaces that outcome.

`setTimeout(fn, ms, ...args)` runs `fn` once, `ms` milliseconds from now, and
returns the timer's id; `setInterval` repeats until it is cleared, and a
callback may stop its own interval with `clearInterval`; a callback the loop
has already dispatched still runs, but no further repeats are scheduled. The
two clear functions are interchangeable, as in JavaScript. Further arguments are passed
to the callback, an async callback may `await` inside itself, and a callback
that throws leaves the program through the uncaught-exception path (§4.16). A
pending timer keeps the loop alive, so a program whose last act is
`setTimeout` still runs its callback before exiting. Both kinds of timer sit on
the same heap as `delay`, so one clock orders every wake-up.

```tandem
const id = setTimeout((tag: string): void => { println(tag); }, 10, "once");
clearTimeout(id)                       // a timer that was given back does not run

let ticks = 0;
const beat = setInterval((): void => {
  ticks++;
  if (ticks === 3) clearInterval(beat);
}, 100);
```

### 4.14 Strings are Unicode, not bytes wearing a costume

Strings are UTF-8. `length`, indexing, iteration and the position-taking
methods (`slice`, `substr`, `charAt`, `at`, `indexOf`, `padStart`, …) count
**code points**, so `"héllo".length` is 5. `byteLength()` gives the byte
count, `codePoints()` and `codePointAt(i)` expose the code points, and
`graphemes()` splits into extended grapheme clusters following UAX #29 --
combining marks, emoji ZWJ sequences, flag pairs, Hangul jamo, CR LF -- with
the property tables generated from the Unicode database by
`tools/gen_unicode.py`. Case conversion covers ASCII, Latin-1, Latin
Extended-A, Greek and Cyrillic, one code point at a time. Byte-level matching
inside `includes`, `startsWith`, `replace` and friends is UTF-8-safe because it
compares whole byte sequences.

Text is text. A language that counts bytes and calls it length is lying to its
users in the one place they cannot see the lie.

### 4.15 Networking: sockets, HTTP, TLS, HTTP/2 and WebSockets

TCP sockets and HTTP are built in. A socket is an ordinary number (a file
descriptor): `net.listen(port, host?)` binds and listens, `net.connect(host,
port)` opens a connection, `net.accept(fd)` takes one, `net.send(fd, data)` /
`net.recv(fd, maxBytes?)` move bytes. `net.close(fd)` releases it,
`net.localPort(fd)` reports the bound port (useful with port `0`),
`net.setTimeout(fd, ms)` bounds how long an operation waits (`0` waits
forever). `net.resolve(host)` lists a name's addresses,
`net.shutdown(fd, "read" | "write")` half-closes a connection,
`net.localAddress(fd)` and `net.peerAddress(fd)` return `{ host, port }`, and
`net.setBroadcast(fd, on?)` allows datagrams to a broadcast address.
`net.resolveMx(host)`, `net.resolveTxt(host)` and `net.resolveSrv(name)`
return MX, TXT and SRV records as `{ priority, host }`, strings and
`{ priority, weight, port, target }` respectively (an empty array when there
is no answer).

UDP uses the same descriptors: `net.udpBind(port, host?)` binds a datagram
socket, `net.udpConnect(host, port)` connects one, `net.udpSend(fd, host,
port, data)` sends to an address, and `net.udpRecv(fd, maxBytes?)` returns
`{ data, host, port }` so a server can reply to whoever sent the datagram. A
connected UDP socket uses plain `net.send` / `net.recv`.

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

`http.get(url, headers?)`, `http.post(url, body, headers?)`, `http.put` /
`http.patch` (same shape as post), `http.delete(url, headers?)`,
`http.head(url, headers?)` and `http.request(method, url, headers?, body?)`
return an object with `status`, `statusText`, `headers` (lower-cased names),
`body`, `url` and, for TLS, `alpn`. `http.listen(port, host?)` is `net.listen`
with an HTTP default, and `http.serve(fd, handler, cert?, key?)` /
`http.serveOnce(fd, handler, cert?, key?)` read a request, call the handler
and write the response. The handler receives `{ method, path, query, headers,
body, version, alpn }` and returns a string (a `200` text body) or an object
with `status`, `headers` and `body`. `http.urlEncode` and `http.urlDecode`
handle query strings. Servers bind to `127.0.0.1` by default; pass
`"0.0.0.0"` to accept connections from the network.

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

`https://` URLs are supported by the client: the peer certificate is verified
against the system trust store and checked against the host name. The server
side is there too, given a certificate and its private key as PEM paths:
passing them to `http.serve`, `http.serveOnce` or `ws.accept` serves HTTPS or
WSS. TLS comes from the system OpenSSL, loaded on first use with `dlopen`, so
a machine without it still builds and runs plain HTTP.

WebSockets (RFC 6455) sit on the same descriptors, over `ws://` or `wss://`:

```tandem
const c = ws.connect("wss://example.com/socket", { "x-client": "tandem" });
ws.send(c, "hello");
const message = ws.recv(c);   // fragmented messages are reassembled,
ws.close(c);                 // pings are answered while reading
```

`ws.connect(url, headers?)` performs the client handshake; on the server
side, `ws.accept(fd, cert?, key?)` upgrades a connection taken with
`net.accept`. `ws.send(fd, text)` and `ws.sendBinary(fd, data)` write a
message, `ws.recv(fd, maxBytes?)` waits for the next complete message
(returning `""` once the peer closes), and `ws.ping`, `ws.close(code?,
reason?)` and `ws.isOpen(fd)` do what their names say. `wss://` uses the same
OpenSSL path as HTTPS, with certificate verification against the system trust
store.

### 4.16 Two kinds of failure

The language distinguishes them on purpose:

- **Compile errors**: undefined variables, redeclarations, use before
  declaration, assignment to `const`, `yield`/`await`/`break`/`continue`/
  `return` out of context, wrong argument counts, provably wrong types.
- **Run-time errors**: the checks that remain where the compiler could not
  prove the annotation -- reported at the binding point, not catchable as
  exceptions.
- **Language exceptions**: `throw`n values, caught by `try`/`catch`, which may
  come from user code or from runtime operations that are defined to raise
  (crypto failures, uncaught async rejections, and so on).

The distinction is the type system's honesty: a compile error means "this can
never work"; a run-time check means "this might work, and we will know at the
moment it matters".

Language exceptions have a type. `Error` is a real class -- `message`, `name`
and `stack` -- that the analyser types and the runtime builds, so a program can
subclass it, test a caught value with `is`, and read its fields instead
of guessing at the shape of a bare value:

```tandem
class NotFound extends Error {
  path: string;
  constructor(self: NotFound, path: string) { super("no such file: " + path); self.path = path; }
}

try {
  throw new NotFound("/etc/hosts.bak");
} catch (e) {
  if (e is Error) println(e.name + ": " + e.message);
}
```

`throw` still accepts any value, and that is deliberate: the untyped form is
what every existing program and every runtime operation already raises, so
`catch` sees the same mechanism either way and `is Error` is what tells
the two apart.

`.stack` is the error's text, then the line that constructed it, then every
frame the runtime can name. Frames come from the shadow stack that programs
calling `assert` keep (see §5.3), so other programs get the construction site
alone; naming the whole call path for every program is a separate change, and
this document says so rather than implying more than the runtime does.

---

## V. The machine beneath

### 5.1 The pipeline

```
source → tokens → AST → analysis → IR → code generator → objects → link → executable
         lexer.c  parser.c  analyze.c  irgen.c  clang -O3 or x64.c  elf.c + ld.lld
```

Today the default code generator is LLVM: `irgen.c` emits textual LLVM IR,
`build.c` compiles each partition with `clang -O3`, and the objects are linked
with `ld.lld`. The v5 own backend is landing beside it behind `--backend=own`:
`ir.c` is the typed SSA IR, `x64.c` and its lowering files emit x86-64, and
`elf.c` writes ELF64 objects. [`docs/without-llvm.md`](docs/without-llvm.md)
is the plan that removes clang and LLVM; [`docs/own-parity.md`](docs/own-parity.md)
is the parity gate the own backend must pass before it becomes the default.

Every arrow is a real program boundary, and every stage can be inspected:
`tandem ir` stops after IR generation; `tandem asm` goes one step further.

### 5.2 The compiler, file by file

| File | Lines | What it owns |
|---|---:|---|
| `compiler/lexer.c` | 683 | Tokenizer: source text in, flat token array out. No regexes in the hot path; classification by character code. |
| `compiler/parser.c` | 2,982 | Recursive-descent parser. Precedence, loosest first: assignment (right) < ternary < `\|\|` < `&&` < equality < relational < shift < additive < multiplicative < unary < postfix < primary. |
| `compiler/types.c` | 1,445 | The static type lattice, subtyping, joins, unification, and the annotation tables the runtime uses. |
| `compiler/analyze.c` | 6,384 | Resolver and analyzer. Scopes, symbols, name resolution, class hierarchies, static types, constant folding, dead-code removal, check elimination. Runs to a fixpoint. |
| `compiler/irgen.c` | 11,029 | LLVM IR generation. Locals as entry-block allocas for mem2reg; unboxed doubles; direct calls; module initialisers; `tandem_entry`. |
| `compiler/ir.c` | 2,454 | The own typed SSA IR: construction, printing (`tandem ir` on the core tier) and the passes entry points; `ir_verify.c` is its verifier. |
| `compiler/x64.c` | 641 | The own x86-64 emitter, with `x64_lower.c` (2,613), `x64asm.c` (2,406) and the SSE, runtime-call, exception and coroutine pieces beside it. |
| `compiler/elf.c` | 618 | The ELF64 object writer; `objdump.c` (468) is the `tandem objdump` reader. |
| `compiler/modules.c` | 435 | Module loading by canonical path, once per module, following imports and cycles; bare package names resolve through `package.tdm`. |
| `compiler/builtins.c` | 1,732 | The builtin tables: ids, arities and result types. |
| `compiler/build.c` | 1,865 | Build driver: runtime source discovery, content-hash cache, backend dispatch (`llvm` default, `own`), parallel backend, linking. |
| `compiler/util.c` | 298 | Arena allocation, growable buffers, int and string maps, error reporting. |
| `compiler/fmt.c` | 1,055 | The canonical source printer behind `tandem fmt`, and the directory walk the source tools share. |
| `compiler/lint.c` | 665 | `tandem lint`: five rules, one walk for structure and one for name uses. |
| `compiler/repl.c` | 831 | `tandem repl`: a session kept as source, compiled line by line. |
| `compiler/pkg.c` | 408 | `tandem pkg`: `package.tdm`, dependency resolution, load order. |
| `compiler/main.c` | 435 | The CLI: the commands listed in [`SPEC.md`](SPEC.md) §13. |

The compiler is 40 `.c` files and 20 `.h` files, 53,924 lines by `wc -l` over
`compiler/` on 29 December 2026 (blank and comment lines included), built in
parallel by `make -j`. Every line count in this document is `wc -l` over the
files named.

The five source tools (`fmt`, `check`, `lint`, `repl`, `pkg`) are separate
translation units because none of them is on the build path: `fmt` and `lint`
never generate code, `check` stops after analysis, and `repl` and `pkg` drive
the driver rather than the compiler. `fmt` prints from the token stream and not
from the syntax tree, which is what lets it keep every literal's spelling and
everything the parser lowers; [`docs/tooling.md`](docs/tooling.md) states the
canonical layout and the rules `lint` enforces.

Two decisions shape the whole codebase:

- **Compile-time memory is an arena.** The compiler never frees while it
  runs: a compile is one short-lived process, and a failed compile exits after
  printing its error. This removes lifetime bookkeeping from every front-end
  data structure.
- **Errors unwind with `longjmp`.** `ERR_TRY`/`ERR_END` let the recursive
  descent stay recursive: report an error with `compile_error`, unwind to the
  driver, print `file:line:col: message`, exit. The driver is the only place
  that has to care about recovery.

The front end is recursive, so nesting is bounded: expressions and blocks may
nest 32,768 levels deep by default (`TANDEM_MAX_DEPTH`, overridable at build
time). The `DEPTH_GUARD` macro turns a pathological input into a compile error
instead of a C stack overflow.

### 5.3 The runtime, file by file

| File | Lines | What it owns |
|---|---:|---|
| `runtime/core.c` | 5,934 | Values, the heap and GC, strings, arrays, closures, calls, run-time type checks, errors, number formatting. |
| `runtime/builtins.c` | 6,949 | Output, conversions, string and array methods, the host objects (`Math`, `JSON`, `Promise`), and the `Date` class with its calendar arithmetic. |
| `runtime/coro.c` | 1,633 | Stackful coroutines, promises, timers and the scheduler/event loop. |
| `runtime/objects.c` | 2,751 | Classes, instances and dynamic member access. |
| `runtime/crypto.c` | 2,070 | SHA-1/256/512, MD5, HMAC, PBKDF2, AES-256-GCM. Self-contained C11; also builds alone as a self-test against published vectors. |
| `runtime/net.c` | 5,639 | TCP/UDP sockets, the HTTP client and server, TLS (dlopen'd OpenSSL), HTTP/2 + HPACK, WebSockets. |
| `runtime/gzip.c` | 827 | gzip/DEFLATE deflation and inflation (RFC 1951/1952), no zlib. |
| `runtime/pool.c` | 587 | The native worker pool: bounded queues, adaptive threads, coroutine-aware backpressure. |
| `runtime/fs.c` | 3,883 | The filesystem host object: whole-file and directory operations, metadata, links, globbing, inotify watching, xattrs, the descriptor layer, and promise-returning async forms on the worker pool. |
| `runtime/regex.c` | 2,713 | Regular expression literals: a backtracking matcher (groups, named backrefs, lookaround, Unicode properties) and the regexp methods. |
| `runtime/os.c` | 3,170 | The process and system host object: identity and credentials, environment, signals, system statistics, command execution (sync and promise forms on the worker pool), and the raw `fork`/`exec`/`waitpid`/pipe layer. |
| `runtime/tandem.h` | 1,805 | The ABI: values, object layouts, function declarations shared with generated code. |
| `runtime/unicode_tables.h` | 3,268 | Generated Unicode property tables (grapheme clusters and general categories). |
| `runtime/hpack_tables.h` | 655 | Generated HPACK tables. |
| `runtime/crypto.h` | 144 | The crypto module's interface. |

The 48 C sources come to 61,408 lines and the 12 headers to 19,089, by
`wc -l` with blank and comment lines included, on 29 December 2026. Adding the
compiler's 20 headers gives the compiler total in Appendix A.

### 5.4 The value ABI

Values are 64-bit NaN-boxed words:

```
double    any bit pattern whose top 16 bits are not 0x7FF9 or 0x7FFA
immediate top 16 bits 0x7FF9, low 48 bits:
          0 false, 1 true, 2 null, 3 undefined,
          16 Math, 17 JSON, 18 Promise, 20 terminal, 21 base64,
          22 crypto, 23 memory, 24 net, 25 http, 26 ws, 27 h2, 28 fs, 29 os
pointer   top 16 bits 0x7FFA, low 48 bits: heap address
```

One machine word holds a number, a boolean, `null`, `undefined`, a host
object or a pointer. The runtime's heap objects -- strings, arrays, cells,
functions, coroutines, promises, bound methods, results, iterators, classes,
instances, object maps and manual buffers -- share a common `Obj` header with a
tag and a size, so the collector can walk any of them without a side table.

Object layouts are part of the ABI, not a private detail: generated code
writes array elements, closure cells and instance fields directly, and
`tandem_layout_check` verifies the offsets it relies on at start-up.

### 5.5 The calling convention

Every Tandem function has one shape:

```c
Value f(Value self, int argc, Value a0, Value a1, Value a2,
        Value a3, Value a4, Value a5);
```

Functions with more than six parameters, or a rest parameter, use the memory
form:

```c
Value f(Value self, int argc, Value *argv);
```

`self` is the closure for Tandem functions and the receiver for method calls.
The convention is uniform, which is what makes a function value callable
without knowing which kind of function it is.

### 5.6 How a program becomes a binary

- **Modules.** Each module's top-level code becomes one function.
  `tandem_entry` calls the imported modules' initialisers in dependency order
  and then runs the entry file. A module-level variable used from another
  function or module lives in a global cell, so everyone sees the same
  variable -- and an imported `let` is a live binding, not a copy.
- **Classes.** A class is a heap object holding field names, static slots and
  a method table. An instance is a pointer to its class followed by one slot
  per field, base-class fields first, so a field's index is stable across a
  class and its subclasses. Generated code reads and writes slots directly
  when the class is known; `runtime/objects.c` handles the dynamic case.
- **Runtime cache.** The runtime is compiled once and cached by a hash of its
  sources under `$XDG_CACHE_HOME/tandem` (or `~/.cache/tandem`). Rebuilds of a
  Tandem program reuse it; changes to runtime sources miss the cache and
  rebuild it.
- **Parallel backend.** A program with enough functions is split into modules
  that the backend compiles concurrently (`clang` today, the own emitter at
  `--backend=own`) and then links. Code generation is most of the cost of
  compiling a large program; the front end is a few percent.

### 5.7 The optimisation ledger

What the compiler promises to do, why it can, and what it buys:

| Optimisation | Mechanism | Payoff |
|---|---|---|
| Unboxed numbers | Static type `f64` kept as raw `double` in registers; boxed only at a dynamic boundary | Arithmetic without allocation |
| Check elimination | A check is dropped when the static type satisfies the annotation; a compile error when it cannot | No run-time cost for what was proven |
| Direct calls | Callee visible in the program: direct call, arguments in registers | No trampoline on the common path |
| Devirtualisation | No class in the program overrides the method | Direct method call |
| Inline caches | Per call site, cache last class and resolved method; call code pointer on match | Fast dynamic dispatch without a global lookup |
| Constant folding / propagation | Through `const` bindings; fixed-point analysis | Less code, fewer checks |
| Dead-code removal | Unreachable statements, constant conditions, unused declarations | Smaller IR, faster backend |
| Closure capture narrowing | Only used variables are captured; each captured variable lives in a heap cell, others in stack slots | Fewer allocations, better register promotion |
| Amortised string building | `s = s + e` / `s += e` appends in place when the buffer is provably unshared (`STR_OWNED`, frozen before any other use) | Linear, not quadratic, string building |
| In-place array append | `arr.push(v)` stores into spare capacity inline, calls out only to grow | Fewer calls in loops |
| Direct generator resume | `for ... of` over a visible generator resumes it directly | No iterator object or per-step result allocation |
| Parallel backend | Split into modules, the backend compiles them concurrently, link | Wall-clock compile time |

### 5.8 What stays dynamic, on purpose

Calls through values the compiler cannot see, arithmetic on values of unknown
type, indexing, member access on `any` or interface-typed values, and method
calls that a subclass overrides.

The list is short, and it is a design statement: dynamism is the residue
after proof, not the starting point.

### 5.9 The garbage collector

A conservative mark-and-sweep collector:

- Allocations come from an arena of blocks; freed blocks are reused.
- Roots: the generated module's globals, the C stacks of the program and of
  every coroutine, and the runtime's own state. The runtime registers root
  ranges and root functions.
- Marking is iterative (an explicit mark stack), scanning every marked
  block's words and the saved stack of every marked coroutine.
- It never frees a live object. It may keep a dead one that a stale word still
  points to.
- The default threshold is 32 MB of allocation since the last collection;
  `TANDEM_GC_STRESS=1` collects on every allocation, `TANDEM_GC_OFF=1`
  disables collection entirely.
- `memory.collect()` forces a collection; `memory.liveBytes()` reports the
  live set after the last one.

Conservative collection is a trade: it cannot move objects, so there is no
compacting, and it may retain garbage; in exchange it never needs precise
stack maps from generated code, and it never breaks a program that holds a
pointer in a register the compiler did not describe.

### 5.10 The scheduler and the event loop

Every coroutine owns a stack. On x86-64 a cooperative switch saves the six
callee-saved registers and the stack pointer -- that is all it needs. The main
program, every generator and every async function run on coroutine stacks.
`yield` and `await` are calls into `tandem_yield` and `tandem_await`, not
compiler-generated state machines.

One OS thread runs the event loop. Timers, file descriptors and the worker
pool's completion pipe are all things it polls. A socket operation that
cannot proceed parks the coroutine on the descriptor; the loop wakes it when
the descriptor is ready. This is why a server and a client can share a
program, and why `delay()` still fires while a DNS lookup is in flight.

### 5.11 The worker pool

The event loop is one thread and the allocator/collector are not thread-safe,
so threads exist only where a libc call would otherwise block the world. The
pool, as documented in [`docs/worker-pool.md`](docs/worker-pool.md):

- Two job classes: `BLOCKING` (DNS, fs, blocking crypto), capped at
  `2 * ncpu`; `CPU` (encoding, rendering, per-file scanning), capped at
  `max(1, ncpu - 1)`.
- Lazy threads, grow-by-one when every worker is busy, shrink after 30 s idle,
  64-job queue per class.
- `tandem_pool_submit` is non-blocking and returns false when full;
  `tandem_pool_submit_wait` applies backpressure -- parks a coroutine or waits
  on a condition variable -- so the queue never grows without bound.
- `TANDEM_WORKERS=auto|N` and `TANDEM_WORKERS_MAX=N` override the policy.
- A job's `run` executes on a worker with plain C data only; its optional
  `done` runs on the event-loop thread, where it may touch `Value`s. The
  `keep` field keeps a value (often the completion promise) GC-rooted until
  `done` returns.

The hard rule is the whole design: **a pool thread never runs Tandem code and
never touches the Tandem heap.** Parallelism is a C-shaped hole in a
single-threaded language, with a bounded queue around it.

---

## VI. The discipline

### 6.1 Tests are the specification's teeth

One case for every `tests/cases/*.tdm`, each a program. The support
modules in `tests/cases/lib/` are shared helpers, not cases, and nothing else
lives in that directory, so the total the runner prints at the end of a run is
exactly the number of case files. The runner compiles each with `-O1`, runs it
from the repository root (so relative paths resolve), and judges it by the
directives at the top of the file. Positive cases must exit zero and match
`stdout` where requested; negative cases must fail with stderr matching
`expect`, from the compiler or the runtime. The suite runs cases in parallel
(`TANDEM_TEST_JOBS`, default 8).

The case numbering tells the story: 001-015 are language fundamentals;
016-057 are the error surface; 058-130 cover classes, modules, crypto,
Unicode, generics, exceptions, memory and the object model; 131-141 cover deep
nesting, GC, finally; 142-160 cover the network stack -- TCP, HTTP, chunked
responses, timeouts, HTTPS handshake failure, UDP, WebSockets, addressing,
redirects, cookies, gzip, TLS options, HTTP/2 and its multiplexing, plus worker
DNS; 162-165 are regressions for method default parameters, shift expressions
and private async methods, 166-168 cover `defer` and its ownership checks, and
169-173 cover move semantics for manual buffers, 174-181 cover borrows and
their conflicts, 182-183 cover HTTP input limits, and 184-185 cover connection
isolation and response shapes, 186 covers off-loop MX/TXT/SRV lookups, 187-189
cover MX/TXT/SRV answer parsing, 190 covers the pool job deadline, 191 the
cookie storage rules, 192 WebSocket validation and 193 keep-alive reuse. The
network group exists because a network stack is only "supported" if a program
can actually speak it.

The numbering continues past the network: 194-200 cover the file system object
(whole files, descriptors, errors, symlink safety, the POSIX extras and the
promise-returning forms), 201-207 cover class self-instantiation, the language
gaps, regular expressions, promise combinators, dynamic imports and record
types, 208-213 cover the `os` object (process information, command execution,
signals, fork and wait, and the environment), and 215-220 cover object spread
and destructuring, object introspection, `env` and `argv`, `Map` and `Set`,
`Date` parsing, and tuples with named arguments. 221-224 are the formatter's
cycle handling and getter-driven array methods, 225-226 cover `for...in` keys,
227-229 cover `Math` constants, `parseInt` and `Array.from`, 230-234 cover the
source location reported for an uncaught exception or a panic, 235-238 cover
gzip compression, a gzip response, corrupt input and HEAD framing, 240-241
cover optional class fields, 242-244 cover the stack-overflow diagnostic,
246-248 cover the source location a failed assertion reports, 249-251 cover
a host call's output that outgrows its capture and the failure a capture or a
host call reports, 252-262 cover the array-bounds checks: a read and a
write past the end, a negative index, an index exactly at the length, a
non-integer index, an infinite index, the same check through a compound
assignment, an increment, a loop and a callee in another module, and the
in-range accesses that still work. 263-268 cover optional chaining and enums,
269-271 cover type aliases, 272-274 the `as` assertion, 275-277 numeric
separators, 278-280 the labelled `break` and `continue`, 281 the newer array
methods, 282 `Promise.prototype.finally`, 283 `parseFloat` and the
`String`/`Number` statics, and 284-285 the exhaustive `switch` over an enum.
300-303 cover the path a failed assertion reports: the path itself, the second
frame out, a method on the path, and an assertion inside an async function,
400-401 cover a string literal's layout and comparing string subscripts, 402-403
the type a directory listing returns and the memchr search, and 404-405 the
reusable file scanner: its sizes, its edges, and that it agrees with
`fs.readFile`. 700-709 cover `Error`: the fields and `String(e)`, a subclass
with `super` and its own name, a caught error through a plain call, an `await`
and a generator, the stack's construction site and frames, the uncaught report,
a range panic and a failed assertion staying uncatchable, an unchanged host-call
boundary, and the class used as a value. 800-803 cover the parallel scan: its
file ordering and line semantics, a FIFO in the list that parks a worker instead
of the event loop, its rejections naming the lowest failing index, and a list
longer than the pool's window. 850-856 cover `Date`: an instant and its ISO
text, the constructor from an ISO string and from calendar components, the
defaults and two-digit years, month/day/hour overflow rolling the way the
platform does, the local and UTC getters in a zone five hours ahead of
Greenwich (with `getTimezoneOffset`), the four statics, and the catchable error
a seventh component argument raises. 870-875 cover the polling watcher
`fs.watchFile`: a change firing and an unchanged file not firing, `unwatchFile`
stopping the poll, a file that disappears and comes back, the poll interval, a
second watcher replacing the first for the same path, and a watcher on its own
not keeping the program alive.

Alongside the cases, `tests/tooling.sh` asserts the source tools rather than
the language: that formatting is a fixed point over the whole case tree and
preserves comments and literals byte for byte, that `--check` refuses rather
than writes, that `check` succeeds with an unusable backend, that `lint`
reports each rule and stays quiet on clean code, that the REPL keeps a
declaration across lines, and that `pkg` resolves a load order and rejects a
cycle or a missing dependency. It runs from `make test`, and alone as
`make test-tools`.

Support modules live under `tests/cases/lib/` (geometry, units, cycle-a/b,
reexport-a/b, oob-reader) along with a localhost TLS certificate pair, so
import cycles, re-exports and HTTPS can be tested as real programs.

### 6.2 Benchmarks are arguments, not trophies

Each benchmark is written twice: in Tandem and in hand-written C. Both print
their own elapsed time, so process start-up is excluded. The harness reports
the ratio. `bench-fast.sh` repeats and keeps the fastest run for stability.

The point is not to "win" -- the C version is the compiler's own target
language, and the Tandem version is the same algorithm plus a runtime. The
point is that the gap is measured, honestly, every time. An optimisation that
does not move the ratio is a story, not an optimisation.

### 6.3 Examples and demos are acceptance tests for joy

Fourteen example programs, run by `examples/run-all.sh`, cover hello, variables
and types, functions, control flow, arrays, recursion, coroutines, async,
typed functions, a mini project, a web server+client, the file system, the
`os` object and alloc-tier collections. The two demos are the long-form test: a spinning car and a
spinning ship, each 3D maths, z-buffering, lighting, terminal sizing and
colour, all in the language.

### 6.4 Documentation is part of the artifact

`SPEC.md` documents the language, `README.md` is the front door, `AGENTS.md`
is the one-file agent guide, and `docs/worker-pool.md` documents the one place
where threads enter the runtime. This manifesto is the why. When behaviour changes, these documents are expected to
change with it -- and `verify-unicode` says so explicitly: never weaken a
property to make it pass; update the skill and the README together if the
semantics intentionally change.

### 6.5 Verification for agents, too

Under `.cursor/skills/`, the project packages its own verification:

- `verify-tandem` drives the real CLI end to end -- compile and run, native
  build, IR inspection, diagnostics -- and records evidence (the program, the
  transcript, the exit code) rather than trusting a summary. Its proof
  standard is worth repeating: *drive the real CLI on a real program, not a
  unit-test hook; keep every failing case's transcript too, because a proof
  that only records passes proves nothing about failure modes.*
- `verify-unicode` links the real `runtime/core.c` and exhaustively checks all
  1,112,064 code points for UTF-8 round-tripping, plus 2,000 generated strings
  for grapheme partition and code-point indexing invariants. It names what it
  does not cover. It pins the commit it describes.

That is the culture in miniature: an automated check that states its
coverage, its limits, and the commit it was last true for.

---

## VII. What we admit

A manifesto that hides its limits is a brochure. These are the documented
limits, and they are part of the design's honesty:

- **The collector is conservative.** It never frees a live object, but it may
  retain a dead one that a stale word still points to. It does not move
  objects, so there is no compaction.
- **Manual memory is manual.** `memory.alloc`/`memory.free` are the user's
  responsibility; the runtime detects double-free, use-after-free and
  out-of-bounds accesses, and the compiler proves what it can about ownership,
  but it cannot prove everything. Freed blocks keep a 24-byte header so those
  diagnostics stay possible.
- **Array element types are tracked, but `any` can still get in.** Reads,
  iteration and element-preserving methods keep the element type; `push`,
  `unshift`, `fill` and index assignment are checked. A value that reaches an
  array as `any` can still change what it holds, so annotated arrays keep
  their run-time checks.
- **Setting a property on a non-instance, non-object value is an error.**
- **The front end is recursive.** Expressions and blocks nest 32,768 levels
  by default; the limit is a build-time constant, not a promise of unbounded
  input.
- **Case conversion is not full Unicode case mapping.** It covers ASCII,
  Latin-1, Latin Extended-A, Greek and Cyrillic, one code point at a time.
- **Runtime type errors are not catchable.** They stop the program; only
  `throw`n values are exceptions.
- **Server push is not implemented in HTTP/2** -- deprecated in Node,
  removed from browsers.
- **The compiler trusts its own arena.** It does not free during a compile,
  because the process is short-lived by design.

The README's "Not included" line is the summary: nothing on the generics
surface that is documented above; the remaining limits are the ones in the
Memory section. Parameter types are inferred from call sites when every call
is direct, local types through their writes, and return types from the
returned expressions; annotations remain the contract.

---

## VIII. Where we came from

Tandem started as the λanguage from Mihai Bazon's tutorial, *How to implement
a programming language in JavaScript*. The first Tandem implementation was a
tree-walk interpreter in JavaScript. It was replaced by a compiler written in
TypeScript that ran on Bun. That, in turn, was replaced by the C compiler
described here. The earlier implementations have been removed.

The lineage explains the taste: a language grown from a tutorial, which means
every part was understood before it was added, and an interpreter heritage,
which means the runtime was never an afterthought. The move to C is the
project's decisive turn: the language stopped being a program that runs on a
platform and became a program that produces one.

What survived each rewrite: the syntax family, the whole-program spirit, and
the conviction that a language is its runtime as much as its grammar.

---

## IX. The pledge

We will keep the surface small enough to learn in an afternoon and the
semantics honest enough to trust for years.

We will not add a package manager to say hello.

We will not make `any` the default, or let an annotation become a comment.

We will not pay at run time for what can be proven at compile time -- and we
will not pretend to have proven what we merely checked.

We will not let an optimisation change what a program means.

We will not hide the IR. If the compiler is clever, the user gets to see it.

We will not treat the runtime as somebody else's problem, or the standard
library as an ecosystem's accident.

We will not move Tandem work onto a worker thread, and we will not let a
blocking C call silently freeze the event loop if a bounded pool can carry it.

We will not free a live object, ever -- and if that costs us some garbage, we
will say so out loud.

We will not call a feature supported without a test that proves it and, where
it can fail, a test that proves how it fails.

We will not lower the ceiling of the language to the floor of the current
implementation.

We will keep the demos.

---

## Appendix A: the inventory

| Thing | Count (29 December 2026) |
|---|---|
| Compiler sources (`.c`) | 40 |
| Compiler headers (`.h`) | 20 |
| Lines in `compiler/` | 53,924 |
| Runtime sources (`.c`) | 48 |
| Runtime headers (`.h`) | 12 |
| Lines in `runtime/` | 80,497 |
| Example programs | 14 |
| Benchmarks (each paired with C) | 15 |
| Demos | 4 `.tdm` programs under `demos/` plus the spinning-car renderer |
| Commands on the CLI | see [`SPEC.md`](SPEC.md) §13 |

## Appendix B: the command sheet

```sh
make                  # build bin/tandem
make -j               # build the compiler's translation units in parallel
make test             # the case suite
make test-docs        # the documented keywords, types, flags and Tandem blocks
make examples         # all fourteen example programs
make bench            # native Tandem against hand-written C
make clean            # remove bin/ and the object files

bin/tandem run   <file.tdm>            # compile and run
bin/tandem build <file.tdm> -o <out>   # native binary (--shared / --c-shared for a library)
bin/tandem check <file.tdm>            # typecheck only: no IR, no link
bin/tandem ir    <file.tdm>            # own IR for a core-tier program, LLVM IR otherwise
bin/tandem asm   <file.tdm>            # print assembly
bin/tandem wasm  <file.tdm> -o <out.wasm>   # wasm32-wasip1 module
bin/tandem fmt   [--check] [--strict] <paths>   # canonical layout; --check writes nothing
bin/tandem lint  [--deny]  <paths>     # unused, unreachable, self-assign, empty catch, shadow
bin/tandem repl                        # a line at a time, :quit leaves
bin/tandem pkg   <package-dir>         # resolve a local package and its load order
bin/tandem test  [--watch]             # run the case files
bin/tandem exports [--json] lib.so     # print a library's surface
bin/tandem objdump file.o              # object header, sections, symbols, relocations
bin/tandem web dev | build             # web app dev server / production build
bin/tandem update                      # install the latest release over this install

-O0 .. -O3            # optimisation level (default -O3)
--keep                # keep the generated IR next to the binary
--no-std / --tier     # core tier or runtime tier: core, alloc, std
--verify              # verify emitted IR
--backend <b>         # llvm (default) or own (x86-64, in flight)

TANDEM_CC             # compiler used for generated code
TANDEM_RUNTIME        # runtime source directory
TANDEM_JOBS           # backend parallelism
TANDEM_BACKEND        # llvm (default) or own
TANDEM_LD             # linker choice (lld default, bfd, gold, path, native)
TANDEM_GC_OFF=1       # disable collection
TANDEM_GC_STRESS=1    # collect on every allocation
TANDEM_WORKERS        # worker pool: auto | N
TANDEM_WORKERS_MAX    # cap the automatic pool size
```

## Appendix C: where to read next

- [`SPEC.md`](SPEC.md) -- the language specification, and [`README.md`](README.md) -- the short front door.
- [`AGENTS.md`](site/public/AGENTS.md) -- the one-file agent guide (also at https://tandem.artificialx.dev/AGENTS.md).
- [`docs/without-llvm.md`](docs/without-llvm.md) and [`docs/own-parity.md`](docs/own-parity.md) -- the v5 own-backend plan and its parity gate.
- [`docs/worker-pool.md`](docs/worker-pool.md) -- the threading exception, in
  detail.
- `compiler/tandemc.h`, `compiler/ast.h`, `runtime/tandem.h` -- the three
  headers that define the compiler's, the AST's and the runtime's contracts.
- `tests/cases/` -- the behaviour, as programs, including every failure the
  project promises to produce.
- `benchmarks/` -- the performance argument, in Tandem and in C.
- `examples/` and `demos/spinning-car.tdm` -- what it feels like when it
  works.

---

*Tandem: two things walking together -- the language you write and the machine
you meant. This document is the agreement between them.*
