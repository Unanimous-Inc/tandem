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

## The audit: what is left

Every `compile_error`/`parse_error` call site in `compiler/*.c` was read at
this head. The table below is the **143 sites that still break the style** —
they say what is wrong but do not propose a fix. Line numbers are at this
commit. None of these are on the first-hit path of a new author except the
parser's `Expected ... but found ...` family, which is the largest remaining
chunk and the next pass's job.

| location | message without a fix |
| --- | --- |
| `compiler/analyze.c:772` | '%s' is not a class |
| `compiler/analyze.c:786` | Cyclic inheritance involving '%s' |
| `compiler/analyze.c:803` | '%s' is not an interface |
| `compiler/analyze.c:957` | 'Record' expects 2 type arguments but got %d |
| `compiler/analyze.c:976` | Record keys must be strings or numbers, not %s |
| `compiler/analyze.c:999` | Type alias '%s' expects %d type argument%s but got %d |
| `compiler/analyze.c:1075` | Interface declarations must be at the top level of a file |
| `compiler/analyze.c:1093` | Function declarations must be inside a block |
| `compiler/analyze.c:1099` | Class declarations must be inside a block |
| `compiler/analyze.c:1109` | Extern declarations must be at the top level of a file |
| `compiler/analyze.c:1114` | Interface declarations must be at the top level of a file |
| `compiler/analyze.c:1206` | 'for await' is only allowed inside an async function |
| `compiler/analyze.c:1237` | 'return' is only allowed inside a function |
| `compiler/analyze.c:1262` | 'break' is only allowed inside a loop |
| `compiler/analyze.c:1266` | 'continue' is only allowed inside a loop |
| `compiler/analyze.c:1349` | '%s' is declared more than once in class '%s' |
| `compiler/analyze.c:1370` | '%s' is not a class |
| `compiler/analyze.c:1375` | Cyclic inheritance involving '%s' |
| `compiler/analyze.c:1383` | '%s' is not an interface |
| `compiler/analyze.c:1395` | Class '%s' expects %d type argument%s but got %d |
| `compiler/analyze.c:1408` | Interface '%s' expects %d type argument%s but got %d |
| `compiler/analyze.c:1551` | A getter takes only its receiver, not an argument |
| `compiler/analyze.c:1554` | A setter takes its receiver and one value |
| `compiler/analyze.c:1745` | 'await' is only allowed inside an async function |
| `compiler/analyze.c:1753` | 'yield' is only allowed inside a generator function |
| `compiler/analyze.c:1773` | 'super' is only allowed inside a method |
| `compiler/analyze.c:1778` | 'super' is only allowed in a class that extends another |
| `compiler/analyze.c:1795` | 'super(...)' is only allowed in a class that extends another |
| `compiler/analyze.c:1799` | 'super(...)' is only allowed in a constructor |
| `compiler/analyze.c:1802` | 'super(...)' must be the first statement of a constructor |
| `compiler/analyze.c:1834` | Type alias '%s' refers to itself |
| `compiler/analyze.c:2187` | Member '%s' of class '%s' implements interface '%s' and must be public |
| `compiler/analyze.c:2192` | Class '%s' does not implement method '%s' of interface '%s' |
| `compiler/analyze.c:2202` | Method '%s' of class '%s' takes %d argument%s but interface '%s' expects %d |
| `compiler/analyze.c:2217` | Parameter %d of method '%s' in class '%s' has type %s, which does not match interface '%s' (%s) |
| `compiler/analyze.c:2225` | Method '%s' of class '%s' returns %s but interface '%s' expects %s |
| `compiler/analyze.c:2236` | Class '%s' does not implement property '%s' of interface '%s' |
| `compiler/analyze.c:2244` | Property '%s' of class '%s' has type %s but interface '%s' expects %s |
| `compiler/analyze.c:2282` | Class '%s' is not abstract but declares abstract method '%s' |
| `compiler/analyze.c:2299` | Class '%s' does not implement abstract method '%s' from '%s' |
| `compiler/analyze.c:2540` | Case '%s' is not a member of enum '%s' |
| `compiler/analyze.c:3488` | '%s' is private to class '%s' |
| `compiler/analyze.c:3491` | '%s' is protected in class '%s' |
| `compiler/analyze.c:4004` | Cannot read property '%s': it only has a setter |
| `compiler/analyze.c:4011` | Cannot call abstract method '%s' of class '%s' through super |
| `compiler/analyze.c:4438` | Function '%s' expects %d type argument%s but got %d |
| `compiler/analyze.c:4464` | Type '%s' does not satisfy constraint '%s' of type parameter '%s' |
| `compiler/analyze.c:4582` | argument %d of '%s' expects %s but got %s |
| `compiler/analyze.c:4819` | Cannot instantiate abstract class '%s' |
| `compiler/analyze.c:4861` | Type '%s' does not satisfy constraint '%s' of type parameter '%s' |
| `compiler/analyze.c:4901` | Cannot add properties to %s through a dynamic index |
| `compiler/analyze.c:5069` | Cannot assign to read-only property '%s' of class '%s' |
| `compiler/analyze.c:5075` | Cannot assign to method '%s' of class '%s' |
| `compiler/analyze.c:5109` | Cannot assign to method '%s' of interface '%s' |
| `compiler/analyze.c:5193` | Cannot use an interface as a value |
| `compiler/analyze.c:5195` | Cannot use the type alias '%s' as a value |
| `compiler/analyze.c:5591` | 'is' expects a class on the right-hand side |
| `compiler/analyze.c:5762` | Cannot use '%s': it is mutably borrowed |
| `compiler/analyze.c:5771` | Cannot %s '%s': it is borrowed |
| `compiler/analyze.c:5780` | Cannot borrow '%s' mutably: it is already borrowed |
| `compiler/analyze.c:5862` | Use after free: '%s' has already been freed |
| `compiler/analyze.c:5866` | Use after move: '%s' has already been moved |
| `compiler/analyze.c:5881` | Double free: '%s' has already been freed |
| `compiler/analyze.c:5885` | Use after move: '%s' has already been moved |
| `compiler/dynlib.c:52` | An async function cannot be exported from a shared build (%s): a promise crosses a library boundary as a coroutine the loader cannot await |
| `compiler/dynlib.c:57` | A generator cannot be exported from a shared build (%s): its coroutine would live in the library's image |
| `compiler/dynlib.c:66` | A rest parameter cannot be exported from a shared build (%s): the callable the loader hands out has a fixed arity |
| `compiler/dynlib.c:70` | Parameter '%s' of exported %s needs a type annotation: a shared build's surface has to be describable, and an unannotated parameter is not |
| `compiler/dynlib.c:80` | Exported %s needs a return type annotation: its signature is part of the library's surface |
| `compiler/dynlib.c:117` | Exported value '%s' needs a type annotation: it is part of the library's surface |
| `compiler/dynlib.c:134` | Exported '%s' cannot be part of a shared build's surface |
| `compiler/irgen.c:2807` | Unknown label '%s' for 'break' |
| `compiler/irgen.c:2814` | A labeled 'break' cannot leave a try block that has a 'finally' |
| `compiler/irgen.c:2829` | Unknown label '%s' for 'continue' |
| `compiler/irgen.c:2834` | A labeled 'continue' cannot leave a try block that has a 'finally' |
| `compiler/lexer.c:171` | \\x needs two hex digits, but %s is not one |
| `compiler/lexer.c:190` | \\u{...} needs one to six hex digits and a closing '}' |
| `compiler/lexer.c:203` | \\u needs four hex digits, but %s is not one |
| `compiler/lexer.c:220` | U+%04X is half a surrogate pair in a \\u escape |
| `compiler/lexer.c:285` | Unterminated regular expression literal |
| `compiler/lexer.c:293` | Unterminated regular expression literal |
| `compiler/lexer.c:327` | A numeric separator must sit between two digits |
| `compiler/lexer.c:372` | Unterminated block comment: expected '*/' before the end of the file |
| `compiler/lexer.c:441` | Expected digits after the base prefix |
| `compiler/lexer.c:504` | Unterminated string: expected a closing \"'\" before the end of the file |
| `compiler/lexer.c:517` | Unterminated string: the backslash at the end of the file escapes nothing |
| `compiler/lexer.c:559` | Unexpected '*/': no block comment is open |
| `compiler/lexer.c:593` | Unexpected character '%c' |
| `compiler/lexer.c:594` | Unexpected character 0x%02X |
| `compiler/lexer.c:613` | Unterminated template literal: expected a closing '`' before the end of the file |
| `compiler/lexer.c:635` | Unterminated template literal: expected a closing '`' before the end of the file |
| `compiler/lexer.c:647` | Unterminated template literal: expected a closing '`' before the end of the file |
| `compiler/parser.c:87` | %s |
| `compiler/parser.c:101` | Expected %s but found %s |
| `compiler/parser.c:115` | Expected a property name but found %s |
| `compiler/parser.c:123` | Expected ';' after %s but found %s |
| `compiler/parser.c:176` | Expected '}' to close this block |
| `compiler/parser.c:297` | A rest element cannot have a default |
| `compiler/parser.c:302` | Expected a property name but found %s |
| `compiler/parser.c:312` | A shorthand binding must be a name |
| `compiler/parser.c:323` | A rest element must be last in a pattern |
| `compiler/parser.c:351` | A rest element cannot have a default |
| `compiler/parser.c:361` | A rest element must be last in a pattern |
| `compiler/parser.c:436` | A rest binding must be a name |
| `compiler/parser.c:470` | A destructuring declaration needs an initializer |
| `compiler/parser.c:629` | 'for await' requires the for-of form |
| `compiler/parser.c:694` | 'try' must be followed by 'catch' or 'finally' |
| `compiler/parser.c:753` | A rest parameter must be a name, not a pattern |
| `compiler/parser.c:797` | A parameter pattern needs a body to bind in |
| `compiler/parser.c:962` | Expected '{' after 'unsafe' but found %s |
| `compiler/parser.c:979` | Expected a function name but found %s |
| `compiler/parser.c:1146` | A constructor cannot be %s |
| `compiler/parser.c:1173` | An abstract method has no body |
| `compiler/parser.c:1181` | Class '%s' has more than one constructor |
| `compiler/parser.c:1188` | '%s' must be a method |
| `compiler/parser.c:1189` | A field cannot be abstract |
| `compiler/parser.c:1190` | A field cannot be async or a generator |
| `compiler/parser.c:1229` | Expected a class name but found %s |
| `compiler/parser.c:1257` | Expected '}' to close this class |
| `compiler/parser.c:1294` | Enum '%s' has more than one member '%s' |
| `compiler/parser.c:1304` | Enum member values must be 32-bit integers |
| `compiler/parser.c:1380` | Type alias '%s' is declared more than once |
| `compiler/parser.c:1405` | Expected '}' to close this interface |
| `compiler/parser.c:1619` | Expected a type but found %s |
| `compiler/parser.c:1671` | Invalid assignment target: an optional chain cannot be assigned through |
| `compiler/parser.c:1675` | Invalid assignment target |
| `compiler/parser.c:1895` | 'delete' expects a property or an index |
| `compiler/parser.c:2002` | Expected a class name after 'new' but found %s |
| `compiler/parser.c:2071` | Expected '(' after type arguments |
| `compiler/parser.c:2267` | Expected a property name but found %s |
| `compiler/parser.c:2281` | Expected ':' after property '%s' |
| `compiler/parser.c:2377` | Expected '(' or '.' after 'super' |
| `compiler/parser.c:2425` | 'async' must be followed by 'fn' or an arrow function |
| `compiler/parser.c:2511` | Unexpected %s |
| `compiler/parser.c:2533` | A switch has more than one default clause |
| `compiler/parser.c:2537` | Expected 'case' or 'default' but found %s |
| `compiler/parser.c:2555` | Only a loop can be labelled: '%s:' is followed by %s |
| `compiler/parser.c:2596` | Unknown label '%s' for 'continue' |
| `compiler/parser.c:2632` | Expected 'from' but found %s |
| `compiler/parser.c:2684` | Expected an imported name but found %s |
| `compiler/parser.c:2706` | Expected 'as' after '*' but found %s |
| `compiler/parser.c:2721` | Expected an import clause but found %s |
| `compiler/parser.c:2832` | Only declarations can be exported |

The next pass's order: parser `Expected ... but found ...` messages (add the
token to write), then `lexer.c` refusals, then interface and abstract-class
conformance (`does not implement ...`), then ownership (`Use after move`,
`borrowed`), then shared-library export checks in `dynlib.c`.
