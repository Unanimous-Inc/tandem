# The tools that read source

Five commands that are not "compile a program": `fmt`, `lint`, `check`, `repl`
and `pkg`. They are small on purpose. Each one answers a question the compiler
already knows the answer to, without making the reader wait for a build.

```
bin/tandem fmt   [--check] [--strict] <file-or-dir>...
bin/tandem lint  [--deny]  <file-or-dir>...
bin/tandem check <file.tdm>
bin/tandem repl
bin/tandem pkg   <package-dir>...
```

---

## `tandem fmt` — the canonical printer

The formatter is a printer over the **token stream**, not over the syntax tree.
Tokens are re-emitted in source order with canonical spacing and indentation;
nothing is rewritten, reordered or desugared. That choice has three
consequences worth knowing:

- **Nothing the parser lowers can be lost.** Object spread, `for...in` and
  destructuring are token sequences here, so they print as written.
- **Literals are copied from the source bytes.** The lexer stores a string's
  *decoded* value (`"a"`), so a printer working from it would have to
  re-escape; `"\x41"` would come back as `"A"`. The formatter instead copies
  the bytes between the quotes, and does the same for regular expressions and
  template literals, interpolations included.
- **A semicolon is mandatory in this language**, so a line break can never
  change what a program means and the layout is free to move.

### The layout

```tdm
fn classify(kind: string, rows: Row[]): string {
  const first = rows[0];
  let out = first === undefined ? "none" : first.name;
  switch (kind) {
    case "wide":
      out = "wide " + out;
      break;
    default:
      break;
  }
  return out;
}
```

| Rule | Canonical form |
|---|---|
| Indentation | two spaces per level |
| Statement | one per line; `;` on the same line |
| Block braces | on the head line, contents on their own lines |
| Object literal | one line when it fits, else one member per line |
| Array literal | one line when it fits, else one element per line |
| Empty literal | always inline: `{}`, `[]` |
| Trailing comma | never kept, inline or broken |
| Generic arguments | tight: `Box<number>`, `map<U>(f)` |
| Operators | spaces around a binary operator, none after a prefix one |
| Comma, semicolon, colon, `.`, `?.` | tight before, space after (colon in an object or an annotation is tight before) |
| Ternary | `cond ? then : else` |
| Comments | kept in place: a trailing `//` stays on its line |
| Blank lines | kept, runs collapsed to one |
| End of file | exactly one newline |

### The line budget

A literal — an array or an object — is printed on one line when it fits in
**100 columns measured at its own indentation**, and one element per line
otherwise: the opening bracket stays where it starts, elements sit at indent +
1, and the closing bracket gets its own line at the opening bracket's
indentation.

```tdm
const small = [1, 2, 3];          // fits: one line

const palette: Paint[] = [        // does not fit: one entry per line
  { name: "sea", light: 24, dark: 18 },
  { name: "foam", light: 231, dark: 195 },
];
```

A **call's argument list and a function's parameter list** follow the same
rule, and the callee counts towards the width, so it is the whole call
(`nbodyStep(...)`, `new Body(...)`, `obj.m(...)`) that has to fit:

```tdm
const inner = outer(
  inner(1, 2),      // this one fits at its own indent, so it stays inline
  inner(3, 4),
  inner(5, 6),
  15
);
```

The rule is recursive and local: a nested literal or call is decided at its own
indent, so a broken array of small objects keeps each object inline. It never
breaks inside an element or an argument — one longer than the budget stays on
one line — and an empty literal is always `[]` or `{}`. A trailing comma is
never kept.

The width is measured by printing the literal with the printer's own spacing
rules into a scratch buffer, not by estimating it, so the budget cannot drift
from what the printer actually emits. One consequence is not about width at
all: a literal containing a comment or a block cannot be inline, so it measures
as over budget and breaks — which is also the layout that keeps the comment
where it was.

### What the budget does not cover

Four things are out of scope, measured on this tree (28 files, 14 lines over
100 columns, longest 124) so they are decisions rather than oversights:

- **Control-flow heads** — `if (…)`, `while (…)`, `for (…)`. Previously the
  longest line in the tree, a four-clause `if`, at 124 columns. Nothing
  prevents wrapping them; nobody has decided how a condition should break, and
  a head is not a comma list. A fixture asserts they do *not* wrap so the limit
  is pinned rather than implied.
- **Operator chains** — 3 lines, all string concatenation in benchmark output,
  at 103-121 columns. Where a `+` chain breaks is a different decision from
  where a comma list breaks, and it is not taken yet.
- **Template literal text** — 1 line at 115. The text of a template is copied
  from the source and never reflowed: a formatter that reflows string content
  is a formatter that changes what a program prints.
- **A long prefix before a construct that fits** — 6 lines, e.g.
  `const p2 = mesh.point(…)` at 111 columns where the call itself is 92. The
  budget is measured at the construct's own indentation, so anything written
  before it on the line — an assignment, a type annotation — is not counted.
  This is a consequence of where the measurement starts, not a bug, and it is
  the price of a rule that is cheap to state and to test.

Formatting is a **fixed point**: the output of one run is canonical, so a
second run changes nothing. `--check` is built on that: it writes nothing and
exits 1 naming each file that would change, which is what a CI step wants.

```sh
bin/tandem fmt --check src/      # exit 1 lists the files that are not canonical
```

### What the formatter owns

The formatter owns **Tandem sources**. Two things are therefore not its
business, and the rule for both lives here rather than in three places:

- **`package.tdm` is a manifest, not a source.** It is key/value
  (`name = "geometry"`), read by `tandem pkg`, and the directory walk that
  `fmt`, `lint` and `check` share skips it by name. The name belongs to the
  manifest, so a Tandem source cannot take it.
- **A file that does not parse is skipped, not failed.** A source that does not
  tokenise — an unterminated string, an unexpected character — has no canonical
  layout because it is not a program, and this tree deliberately keeps cases
  that are *about* parse errors. Such a file is named on stderr with the
  compiler's own diagnostic and the words `(skipped: not a Tandem source)`, it
  is never written to, and it does not change the exit status. A CI step wants
  `--check` to fail on layout, not on the existence of negative fixtures:

```sh
bin/tandem fmt --check .          # 0 when every source is canonical, 1 when one would change
bin/tandem fmt --check --strict . # 2 as well, if any path does not parse
```

`--strict` is for the caller who knows every file in the tree is a program and
wants an unparseable one to be an error. `tandem fmt` without `--check` follows
the same rule: it formats what it can, names what it skipped, and still never
writes a file it could not read completely.

`tandem fmt` is deliberately not configurable. There is one style, it is the
one the tree is written in, and there is no table of options to disagree about.

---

## `tandem check` — typecheck without a build

`check` runs the front end and the analyser and stops before code generation.
It writes no `.ll`, invokes no backend and links nothing.

```sh
bin/tandem check src/main.tdm    # exit 1 on any diagnostic, nothing written
```

The message is the one `build` would print, character for character, because it
comes from the same code. What differs is the cost: a build lowers the module
to IR, runs the code generator and links a binary (the runtime cache makes the
second part cheap but not free), and `check` does neither. On this machine a
~300-line program typechecks in a few milliseconds against a few hundred for a
`build`.

It is the editor-facing command: fast enough for every save, and silent when
there is nothing to say.

---

## `tandem lint` — five mistakes that typecheck

A type checker proves a program consistent with its annotations. These five
mistakes are consistent and still wrong, so they are warnings:

| Code | What it catches | Why it is a mistake |
|---|---|---|
| `unused-binding` | a `let`, `const`, parameter, loop variable or function nothing reads | the name is dead weight, or the author meant to use it |
| `unreachable-code` | a statement after `return`, `throw`, `break` or `continue` in the same block | it never runs. Hoisted declarations are exempt |
| `self-assignment` | `x = x`, `this.x = this.x` | it does nothing, and it is usually a typo for the other side |
| `empty-catch` | `catch (e) { }` | it swallows the error silently |
| `shadowed-name` | a local that hides a **parameter** of its function, or a **module-level** name | in these two positions the reader almost always meant something else |

Shadowing is deliberately narrow. Reusing a name in a sibling scope, or in a
nested function, is ordinary code and is not reported; only a parameter and a
module-level binding are, because both are visible to the whole function that
shadows them.

```
$ bin/tandem lint examples/
src/main.tdm:12:3: warning: 'total' is never used [unused-binding]
src/main.tdm:31:3: warning: unreachable: this statement follows a return, throw, break or continue [unreachable-code]
```

Warnings only. The exit status is 0 even when there are warnings — a lint run
over a tree that is not clean yet must not break a script — and `--deny` makes
an warning-bearing run exit 1, for the place in CI where it should.

Bindings whose name begins with `_` are never reported as unused: an underscore
is how this language says "deliberately not used".

The linter runs after the analyser, because "nothing reads this name" is a
question only the analyser can answer (`Sym.refs`), and before it for the
structural rules, because analysis deletes the unreachable statements it would
otherwise report. A file that does not analyse is reported the way a build
would report it.

---

## `tandem run` and `tandem build` — a cached build

`tandem run file.tdm` compiles the program and runs it. The binary is kept in
the cache under a key of everything that shaped it: the version the compiler
reports, the compiler's own bytes, the source of the program and of every
module it imports, the optimisation flags, `-g`, the C compiler and the
runtime directory. A rebuilt compiler is different bytes and an upgraded one
is a different version, so neither ever serves a binary the other built;
running the same program again with the same flags runs the cached binary
directly, and editing any of those inputs is a new key and a new compile.

`tandem build file.tdm` uses the same key and the same cache. The binary it
links is kept under `build-<key>` and copied to the path asked for, so a
second build of an unchanged program with the same flags writes the output
almost at once and never runs clang. The copy is the caller's file: deleting
or overwriting the output leaves the cache entry alone, and `--keep` — which
asks for the merged runtime beside the output — always compiles. `--shared`,
`tandem wasm` and `tandem ir` are not cached.

The cache is one directory per user: `$XDG_CACHE_HOME/tandem`, else
`~/.cache/tandem`. `run` and `build` entry names carry different prefixes, and
`run`'s key carries the fast tier, so the two builds of one program (runtime
objects linked in, runtime IR merged in) are separate entries.

On a miss, `run` links the runtime from its cached objects at the level asked
instead of merging the runtime's IR into the program. The merge is `tandem
build`'s path, because letting the backend optimise the runtime and the
program together is what inlines the runtime's hot paths into user code; for
`run` it is what made the first compile of a one-line program take seconds.
The runtime objects and the machine's library probes are cached too, so once
that cache is warm a first compile of a small program is a fraction of a
second.

---

## `tandem repl` — a line at a time

```
$ bin/tandem repl
> const rows = [1, 2, 3];
> rows.length
3
> rows.map((v) => v * 2)
[2, 4, 6]
> :quit
```

There is no interpreter in this compiler and the REPL does not add one. Each
line is compiled **with the session in front of it**, the whole program is run,
and everything the replay printed is discarded (§ below). The value of an
expression is printed by `println`, which is the same value formatter the
language uses — an array, a class instance and a cycle print exactly as they do
in a program.

Commands: `:help`, `:reset` (forget the session), `:reload` (rebuild the
session's cached program from its source), `:history` (list this session's
commands), `:quit`.

## On a terminal

Piped input is read a line at a time exactly as shown above. On a terminal the
line is edited as it is typed:

- **The cursor keys, Home/End, Backspace and Delete** move and edit within the
  line; Ctrl-A and Ctrl-E are Home and End, Ctrl-K and Ctrl-U kill to the end
  and to the start, Ctrl-W deletes the word behind the cursor, and Ctrl-L
  clears the screen. Ctrl-C abandons the line being typed without ending the
  session; Ctrl-D on an empty line leaves.
- **Up and down recall previous commands.** The history is appended to
  `$TANDEM_HISTORY` when that is set, else to
  `$XDG_STATE_HOME/tandem/repl-history`, else to
  `~/.local/state/tandem/repl-history`, and the next session loads its newest
  thousand entries. A command equal to the newest entry is not written twice,
  and piped input never writes the file.
- **Tab completes** the word before the cursor: identifiers the session or the
  line already contains, keywords, builtins, and the host namespaces (`fs`,
  `dyn`, `Math`, ...). A word shaped like a path — a slash in it, a leading `.`
  or `~`, or sitting inside a string literal — completes files and directories
  from the current directory instead, and a directory gets a trailing slash so
  the next Tab continues inside it. One match completes the word; several
  complete their longest common prefix; a Tab with nothing left to add lists
  them.

`:reload` is there because the session's program is a compiled binary that the
lines before this one built. It removes that binary, compiles the accepted
lines again from their source and prints how many lines it rebuilt (or the
diagnostics, if it could not); the session is unchanged. `:history` prints the
session's commands with their numbers.

Two honest limitations, both a consequence of compiling rather than
interpreting:

- **A line costs a compile, a fast one.** Each line is built at `-O0` and
  linked against the runtime's cached objects instead of having the runtime's
  IR rewritten with it, so a line answers in about a sixth of a second here.
  It is still a compile, not an interpreter.
- **Side effects outside the process repeat.** The session is replayed to
  rebuild the environment, so a line that writes a file writes it again on
  every later line. Output is suppressed, side effects are not: keep them out
  of initialisers.

---

## `tandem pkg` — a local package directory

A package is a directory with a `package.tdm` in it:

```
name  = "geometry"
entry = "src/main.tdm"
deps  = ["./vendor/units", "../shared", "redis"]
```

A dependency with no `/` and no leading dot is an installed package, resolved
by the same rule as `import { connect } from "redis"` (`$LOKI_PREFIX/lib/redis`,
else `$HOME/.loki/lib/redis`, then `vendor/redis` or `redis` beside the
package). A dependency that is a path stays relative to the package.

```
$ bin/tandem pkg examples/app
units   /home/me/examples/vendor/units/src/main.tdm
shared  /home/me/examples/shared/src/main.tdm
geometry        /home/me/examples/app/src/main.tdm
```

The order is a depth-first post-order over the dependency list, taken in the
order the manifest names it: every dependency is initialised before the package
that names it, and a package reached twice is loaded once. That is the whole
feature — there is no registry, no network and no version solving, by design
(manifesto §IX: a package manager is not this language's problem).

Errors name the path that led there:

```
package.tdm:3: cannot find package '../nothere'
package.tdm:3: dependency cycle: /app -> /libb -> /app
```

`tandem run <dir>`, `tandem build <dir>` and `tandem check <dir>` accept the
directory too and use the entry module. To give the load order a meaning in a
language that compiles whole programs, the driver generates a module that
imports each package's entry in resolved order and then the program's own, so
module initialisers run dependencies-first.

## `tandem update` — put a release in place of this install

An install from a release is the compiler beside the runtime sources it compiles
on first use (`lib/tandem/tandem` and `lib/tandem/runtime`), with a launcher in
`bin/tandem`. `tandem update` replaces both with the latest release:

```
$ tandem update --check
installed     4.11.0
latest        4.12.0
$ tandem update
downloading https://github.com/Unanimous-Inc/tandem/releases/download/v4.12.0/tandem-4.12.0-linux-x86_64.tar.gz
verified against SHA256SUMS (9c1e…)
tandem 4.12.0 installed: /home/me/.local/lib/tandem/tandem
the previous compiler is at /home/me/.local/lib/tandem/tandem.old
```

`--check` prints both versions and exits 1 when they differ, 0 when the install
is current or newer than the latest release, and 2 when the latest release
cannot be asked for — offline, or a host that does not answer — with one sentence
saying so and no stack trace. `--version <v>` installs a named release,
`--dry-run` prints the plan and writes nothing, and `--force` reinstalls a
version that is already current.

The archive is hashed against the `SHA256SUMS` of that same release before
anything is written, and a mismatch refuses the update and leaves the installed
compiler alone:

```
tandem update: refusing to install tandem-4.12.0-linux-x86_64.tar.gz: it hashes to 41ab… and SHA256SUMS says 9c1e… (nothing was changed)
```

The swap itself is two renames — runtime sources first, the compiler second — so
the compiler is never missing from the tree, and the previous binary stays at
`<binary>.old`. A journal in the install directory means an update interrupted
between the two renames is repaired by the next `tandem update` rather than left
as a half-install.

A compiler that a package manager owns is refused, with the command that owns it
named: `brew upgrade tandem` for Homebrew, `sudo apt install --only-upgrade
tandem` for a dpkg package, `sudo pacman -Syu tandem` (or `yay -Syu tandem` for
the AUR package) for pacman, and a note to download the new file for an
AppImage.

`TANDEM_UPDATE_SITE` points the command at a mirror laid out like GitHub's
release page (`<site>/releases/download/v<v>/…`, `<site>/releases/latest`); a
`file://` site is read with no http client at all, which is how the tests run
the whole download, hash and swap path with no network.

## `tandem run` — the program's own arguments

`argv` is the arguments the program was called with, so `tandem run` carries
them like any other launcher: everything after the script path belongs to the
program, and the driver stops reading its own options there.

```
tandem run app.tdm                    # argv is []
tandem run app.tdm --verbose in.txt   # argv is ["--verbose", "in.txt"]
tandem run -O1 app.tdm -- a b         # argv is ["a", "b"], built at -O1
```

A `--` separator is accepted and means the same thing more explicitly: the
driver's own options end there. Both shapes leave the program reading exactly
what a built binary given the same arguments would read — `process.argv[0]` is
the executable's path and `process.argv` is `argv` with that path in front, as
[`process.argv`'s own contract](process.md) says. Nothing is inspected or
rewritten on the way: a program's `-g` is the program's, not the compiler's, so
`tandem run app.tdm -g` forwards `-g` and does not turn on debug info.

## The host surface register — `tests/hostsurface.mjs`

The host surface has four descriptions and nothing compared them:

| where | what it says |
| --- | --- |
| `tests/hostids.txt` | every id, in declaration order, as a promise that no number moves |
| `compiler/builtins.c` | which member name each id is, and which host object owns the table |
| `runtime/builtins.c` | which dispatcher answers an id |
| `README.md` and `docs/` | what a user is told exists |

The register (`tests/tooling.sh surface`) reads all four and fails on any
disagreement, printing both sides:

- **a member the compiler has and no document names** — a method a user cannot
  find;
- **a name a document gives a call to and the compiler does not have** — a
  method a user cannot call;
- **a method whose parent family is not the family the router answers it with**,
  or which no dispatcher answers at all — the fifth edit, from the surface side;
- **the two hand-written range lists drifting from the router**
  (`method_is_host` in `runtime/tandem.h` and `in_family_range` in
  `tests/hostids.c`), which is the drift this register found on its first run:
  neither knew `M_NET2`, `M_HTTP2` or `M_FS2`.

An exception is a line in `tests/surface-exempt.txt` naming the method (or a
whole family, `fs.*`) and a reason. A line without a reason fails, a line that
stops describing anything fails, and a family-wide exemption never covers the
"documented but absent" direction — a document claiming a method exists is
always a specific claim. The register prints how many exemptions are in force, so
the number is visible and can be shrunk.

The register has its own controls in the same group: a copy of the tree is broken
in four ways, once per direction, and each one has to be caught and named. A
reader with no controls is a reader nobody knows the shape of — this register's
first run is why `M_NET2` is in both lists today.

## The host family register -- `tests/hostfamilies.mjs`

The surface register compares descriptions of the *members*. It is blind to a
family that has no members in a table yet, and to a family created and then
answered by nothing: a fake `M_FAKE2` added to the enum produces no finding at all
there, because a family with no compiler rows is not part of any of the four
descriptions it reads. The family register is the family-shaped check instead, and
it is the one that fires the moment a family exists:

| where | the question |
| --- | --- |
| `runtime/hostmethods.h` | does `M_<FAM>_MIN .. M_<FAM>_MAX` resolve, and hold any member? |
| `tests/hostids.txt` | does every member have an id? |
| `runtime/*.c`, `runtime/*.h` | does a router range, a `case M_X:`, an `id == M_X` test or a `method_is_<family>` predicate answer it -- and when the router calls the family's dispatcher, does the router's own branch reach the member? |
| `runtime/tandem.h`, `tests/hostids.c` | is the family's range mirrored in `method_is_host` and `in_family_range` when the router dispatches by it? |
| `README.md`, `docs/` | does a document call a method of the family's host object? |

A family whose dispatcher is not named after it (a `net2` id answered by
`tandem_http_method`) and a member that a class predicate lets through to a switch
with no arm for it are both findings, because both are how #525's three missing
ranges happened.

**A `case` label is an arm, not a route.** `tandem_net_method` opens with
`case M_NET_NO_DELAY:` for every member it can serve, so counting case labels alone
said the `NET2` family answered even with the router's `net` branch narrowed to
nothing -- the one state where every `net2` call panics
`unknown host method`. The register therefore reads the router first: it takes the
body of `tandem_host_method`, notes which family dispatchers that body returns into,
and for those a `case M_X:` or `id == M_X` inside the dispatcher counts as the
dispatcher's own arm and nothing more. A member is routed when the router's branch
covers it by range or names it, and a family whose members are mentioned only inside
a dispatcher the router calls reds `routing: M_<FAM> answers nothing` with the
branch that failed to reach them.

The two ways a family is answered without the router are written down here because
both are easy to break in the other direction:

- **A `method_is_<family>` guard that returns a dispatcher answers its whole family.**
  `runtime/core.c`'s promise arm hands every promise id to `tandem_promise_then`,
  with `then` as the fallback argument, so no `case` or `==` ever names
  `M_PROMISE_THEN`. The register follows a guard into a `return tandem_*()` and
  counts the family answered -- except for `method_is_host`, which forwards into the
  router, the very thing being audited.
- **A `_Static_assert` is not an answer.** `_Static_assert(M_NET2_MIN ==
  M_NET_RECV_BYTES, ...)` compares a macro to a bound; an equality test on a
  `_Static_assert` line is skipped, or the assert that documents a range would
  certify that range's members are routed.

`M_MATH_MIN` and `M_MATH_MAX` are 53 and 52 -- `Math.min` and `Math.max`, in the
order the reference lists them -- and they stay that way: an inverted pair a member
is named after is worth this sentence, and renumbering an enum to tidy a name buys
no behaviour.

Four families are deliberately not what the register expects, and each says why in
`tests/family-exempt.txt`: `MATH`, whose `M_MATH_MIN` and `M_MATH_MAX` are the
methods `Math.min` and `Math.max` rather than bounds; `FS_ASYNC`, a sub-range of
`FS` by design; and the `Date` ids, which the analyser compiles by name because
`Date` is a native class.

The controls are in `tests/families-selftest.mjs` and run from the same group: a
fake family is declared in a copy of the tree, then given an id, a dispatcher under
another family's name, a documented member, and inverted bounds in turn, and each
site has to red by name. The unbroken copy has to pass first, or a control would be
"caught" by whatever else was wrong with it. One control is a lost route rather than
a lost declaration: the copy inverts the router's `net2` range so it covers no
member, and the register has to name `M_NET2` -- the shape that compiles, passes
`ids`, and panics on the first `net2` call.

`tests/cases/1507-every-family-answers-through-a-runtime-receiver.tdm` is the same
question end to end: one member of every routed family is called through a
runtime-typed `any` receiver, which is the path that makes the compiler emit the id
instead of resolving the call by name. A family that the register excuses as
answered elsewhere is exactly the family this case has to reach, so the two disagree
loudly if the register is wrong about a route.

## The receiver register — `tests/receivers.mjs`

The two registers above are about the host objects. The language's own values
have the same problem and had no register: a string, an array, a number, a
boolean and the `Array` object are described by the compiler's member tables in
`compiler/builtins.c`, and again by the runtime's name tables in
`runtime/core.c`, and nothing compared the two.

A typed call never reads either table — the compiler emits the id — so a name
missing from one of them compiles, passes every case that calls it on a typed
receiver, and then fails on the first call through a receiver whose type the
checker cannot name:

```tandem
const xs: any = [3, 1, 2];
const s = [3, 1, 2].toSorted();   // direct call: answers
xs.toSorted();                    // by name at run time: used to stop here
```

The register asks four questions of each name:

| where | the question |
| --- | --- |
| `runtime/core.c` | is the name in the family's name table? Without it the call stops as `array has no method 'toSorted'` |
| `runtime/tandem.h` | does `method_is_<family>` route the id? Without it the call stops as `unknown method`, which does not even name the member |
| `runtime/builtins.c` | does a `case` or an `id == ` answer the id? Without it the routed call falls through the dispatcher's default |
| `compiler/builtins.c` | and, in the other direction, does the name exist in the compiler's table at all? A row the runtime answers and the compiler does not is a member no typed program can reach |

Its first run, on 22 Dec, named twelve: the six array methods `lastIndexOf`,
`toString`, `toReversed`, `toSorted`, `toSpliced` and `with`; `valueOf` on a
number and a boolean; `Array.from`, `Array.of` and `Array.fromAsync`; and
`Array#toLocaleString`, which was in the name table and missing from the
routing predicate. The predicate's own comment records `toLocaleString` being
added the same way once before, which is why the check is a register and not
another repair.

`tests/receivers-selftest.mjs` is the controls, run from the same group: the
unbroken copy has to pass, and then a row is deleted from the name table, a
range is dropped from the predicate, a dispatcher arm is renamed, and a row no
compiler table carries is added, each caught by name. Cases 1790-1793 are the
same question end to end — each name called through an `any` receiver, with the
reference's answers pinned, and the refusals pinned beside them.

---

## Runtime link gate (Darwin)

`tests/tooling.sh darwin-link` is part of the default tooling run. It guards
the three ways produced programs have broken at link time on macOS:

- **undefined weak symbols** — every runtime object linked into a produced
  program is compiled and scanned with `nm`; an undefined weak reference such
  as the old `__start_tandem_gc_maps` fails the gate, and the GC map boundary
  symbols must be defined.
- **compiler-only dependencies** — `tandem_exe_path` must be defined in a
  runtime object, not only in `compiler/build.c`, so the produced program
  carries it on Darwin.
- **constructs clang rejects on Darwin** — the gate scans `runtime/` and
  `compiler/x64*` for alias attributes, `weak_import` and undefined weak
  arrays.

Each probe has a control object or source fixture that must be reported, so a
clean answer means the check ran and could have failed. There is no Darwin
sysroot on the Linux build host, so the gate inspects objects and source
instead of cross-compiling.
