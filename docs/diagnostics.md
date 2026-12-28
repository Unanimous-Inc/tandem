# Diagnostics: the house style

Every compiler diagnostic is one line of prose, printed after the location
prefix `path:line:col:`. It says **what is wrong**, names the construct, and
proposes **how to fix it**. A bare noun phrase, a code like Node's
`ERR_INVALID_ARG_TYPE`, or a message that leaves the author with nowhere to go
is not the house style.

## The rule

1. **Where comes from the prefix.** `file.tdm:7:3:` is printed by the compiler;
   the message body never repeats the path or the line. Where the location
   cannot name the construct, the sentence does: the field, the argument, the
   module, the parameter.
2. **Say what is wrong, in words.** Name the exact identifier, type, or value
   (`'x' expects f64 but got string`), not a category (`type mismatch`,
   `invalid argument`). Quote program names with single quotes and write type
   names as the program wrote them.
3. **Say how to fix it.** After a `; `, add an imperative clause the author can
   apply: write the expected type, convert the value, add the argument, add the
   import, change the annotation. When two ways out exist, name both: "give 'x'
   a value of type f64, or change its declared type to string".
4. **One line, no trailing full stop.** Compile diagnostics never carry a stack
   trace and never carry a machine code.
5. **Speak about the author's program.** The fix names their identifier, their
   argument count, their field — not a generic prototype.

The message shape is:

    path:line:col: <what is wrong, naming the construct>; <how to fix it>

## Before and after

| before | after |
| --- | --- |
| `Type error: 'x' expects f64 but got string` | `Type error: 'x' expects f64 but got string; give 'x' a value of type f64, or change its declared type to string` |
| `Type error: parameter 'a' of 'f' expects f64 but got string` | `Type error: parameter 'a' of 'f' expects f64 but got string; give it a value of type f64, or change the parameter's type to string` |
| `Type error: return value of 'f' expects f64 but got string` | `Type error: return value of 'f' expects f64 but got string; return a value of type f64, or change the return type to string` |
| `'f' expects at most 1 argument but got 2` | `'f' expects at most 1 argument but got 2; remove 1 argument, or declare a rest parameter` |
| `'f' expects at least 2 arguments but got 1` | `'f' expects at least 2 arguments but got 1; add 1 more argument, or give the parameter a default value` |
| `Undefined variable 'nope'` | `Undefined variable 'nope'; declare it with 'let nope = ...' or 'const nope = ...', or import it from the module that exports it` |
| `Unknown type 'Foo'` | `Unknown type 'Foo'; check the spelling, or declare it with 'class Foo', 'interface Foo' or 'type Foo = ...'` |
| `Module './lib/kind-names.tdm' does not export 'Hidden'` | `Module './lib/kind-names.tdm' does not export 'Hidden'; check the name, or add 'export' to its declaration in that module` |
| `Cannot find module './nothing.tdm' imported from main.tdm` | `Cannot find module './nothing.tdm' imported from main.tdm; check the path relative to the importing file, and that the file exists` |
| `Type error: 'n' expects u8 but the value 256 is out of range` | `Type error: 'n' expects u8 but the value 256 is out of range; write a value from 0 to 255, or widen the type` |
| `Property 'y' does not exist on class 'C'` | `Property 'y' does not exist on class 'C'; check the spelling, or declare it on the class` |
| `Type error: i64 is not a function` | `Type error: i64 is not a function; call a function value, or check the value you are calling` |

## What this pass rewrote

The first-hit families a new author meets were rewritten; their expected-message
tests (`tests/cases`, `tests/negative`) were updated in the same pull request
and now pin the fix clause:

- **type mismatches** — every `check()` position (binding, assignment,
  parameter, argument, return, field, property, tuple element, array element),
  arithmetic and comparison operands, literal range/exactness and `char`
  length; the fix follows the position (`give 'x' a value of ...`,
  `pass a value of ...`, `return a value of ...`, `assign a value of ...`,
  `store a value of ...`).
- **arity** — the call-arity sentence (`expects at least`/`expects at most`),
  named arguments (`has no parameter named`, `is missing argument`, `was
  already given`), and the closure/function-type arity checked through
  `arity_message`.
- **unknown names** — `Undefined variable`, `Unknown type`, `Cannot access ...
  before its declaration`, `is already declared in this scope`, property and
  enum-member lookups, and `Cannot assign to const`.
- **missing imports** — `Cannot find module`, `Cannot read module`,
  `Module ... does not export`, `has no default export`, `Cannot export`, and
  duplicate exports.

## The audit

Every `compile_error`/`parse_error` call site in `compiler/*.c` was read at
this head and classified against the rule above.

**Remaining sites that break the style: 0.**

The first pass left 143 sites in the table that used to live here. The
follow-up pass rewrote all 143, plus 20 diagnostics added since that pass
(`compiler/coregen.c`'s tier refusals and the `#![...]` attribute refusals in
`compiler/modules.c`), so every compiler diagnostic now states what is wrong
and gives the author a way out: a parser message names the token to write, a
lexer message names the closing delimiter or escape form, an analyzer message
names the declaration or type to change, and a `dynlib`/`coregen` refusal names
the tier or export shape that is accepted instead.

Two families were left out of the count because they did not break the rule:
`compiler/analyze.c`'s `'this'`/receiver messages and the named-argument
messages that already ended in an instruction, plus three messages that already
ended with a concrete fix (`Package ... run loki add`, the missing `entry`
attribute, and the shared-library export advice). They were audited and left as
they were.

The next time a diagnostic is added it should be written to this rule in the
same PR, and the audit check below should stay at zero. The audit is mechanical:
a call is compliant when its format string carries a `; <fix>` clause (the
`arity_message` and `type_fix` helpers supply one for their call sites).
