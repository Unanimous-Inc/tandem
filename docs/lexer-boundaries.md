# Where a token ends

The lexer's boundary rules, written down because four of them differ from the mainstream and one of them is the
opposite of it. Each rule below is pinned by a case: the four groups are
`tests/cases/1502`-`1505`, and the refusals are `tests/negative/961`-`971`.

## Names and keywords

An identifier is the longest run of `[A-Za-z0-9_]`, and the whole run is then looked up in the keyword table — never a
prefix of it. So `ifx`, `forall`, `elsewhere`, `trueish`, `whilex` and `classy` are ordinary names, and `if(` splits
into a keyword and a parenthesis because `(` is not an identifier byte.

The reverse is refused, not reinterpreted: `let if = 1` is *Expected a variable name but found 'if'*. A keyword is never
usable as a name anywhere, so the boundary is one-way — a name may contain a keyword, a keyword is not a name.

## Numbers

Digits run through `_`, which must sit between two digits (`1_000` yes; `1_`, `1__0`, `0x_1` refused). `0x`, `0o`, `0b`
are read in their base and need at least one digit. An exponent is part of the number only when a digit follows the `e`,
with an optional sign — so `1e3` and `1.5e-2` are numbers and `1e` is a number and a name.

**Three boundaries differ from the mainstream, and they all come from one decision: the dot belongs to member access,
not to the number.**

| source | the reference | this runtime |
|---|---|---|
| `.5` | `0.5` | refused — *Unexpected '.'*: a fraction needs a leading digit |
| `1.` | `1` | refused — the `.` is member access, so it wants a name after it |
| `1.toString()` | refused (the `.` is read as a fraction and then fails) | **works** |
| `1..toString()` | works | refused — the second `.` wants a name |

So a float is written with digits on both sides of the dot or in exponent form (`1.0`, `1e0`), and a member read on an
integer literal needs no extra dot. This is the one place where this lexer is *more* permissive than the reference on
the same keystrokes, and it is deliberate: the alternative is a lexer that decides a literal's type by looking one byte
past its end.

**Adjacency is the parser's problem, not the lexer's.** `2px` is a number `2` and a name `px`; `1abc` is a number and a
name. The lexer ends the number at the first byte that cannot continue it and never errors on what follows; the parser
then refuses the pair with *Expected ';' after let declaration but found 'px'*. The reference refuses the same source at
the lexer with *Invalid or unexpected token*. Same door closed, different room.

## Strings

`'` and `"` strings are read byte by byte until the matching quote; `\` starts an escape, including `\n`, `\t`, `\xNN`,
`\uNNNN`, `\u{...}`, and an unknown escape keeps its character (`"\q"` is `q`). A backslash at end of input and a quote
that never closes are both *Unterminated string*.

**A `"` string may span lines.** A literal newline inside the quotes is part of the value — `"one\ntwo"` written across
two lines is seven characters in a code-point-counted string. The reference refuses this (*Invalid or unexpected token*),
and the difference is deliberate: the loop ends a string at its quote, not at a line, so a string with a newline in it
is a value rather than a missing quote. Nothing in the runtime needs the restriction.

A comment opener inside a string is text. `"// not a comment"` and `"/* nor this */"` are strings, because the string arm
consumes bytes before the comment arm ever sees them.

## Comments and whitespace

`//` runs to the next newline **or to end of input**, so a file whose last line is a comment is complete. `/* */` is
*not* nested: it ends at the first `*/`, which is the reference's rule and C's. A `*/` with no opener is not reported as
a stray comment close — a `/` where an expression may start begins a regular-expression literal, so the diagnostic is
*Unterminated regular expression literal*. That is the honest description of what the lexer did: it did not see a
comment, it saw a regex.

Whitespace is space, tab, newline, carriage return, vertical tab and form feed. Nothing else separates tokens.
