# Where a token ends

The lexer's boundary rules, written down because four of them differ from the mainstream and one of them is the
opposite of it. Each rule below is pinned by a case: the groups are `tests/cases/1502`-`1506`, and the refusals are
`tests/negative/961`-`982`. The sentences those refusals print are in the table at the end, because a rule a person
cannot read on failure is half a rule.

## Names and keywords

An identifier is the longest run of `[A-Za-z0-9_]`, and the whole run is then looked up in the keyword table — never a
prefix of it. So `ifx`, `forall`, `elsewhere`, `trueish`, `whilex` and `classy` are ordinary names, and `if(` splits
into a keyword and a parenthesis because `(` is not an identifier byte.

The reverse is refused, not reinterpreted: `let if = 1` is *Expected a variable name but found 'if'; write a variable name*. A keyword is never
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
`\uNNNN`, `\u{...}`, and an unknown escape keeps its character (`"\q"` is `q`). A quote that never closes and a
backslash at end of input are both *Unterminated string*, with different sentences: the first names the quote it wanted
and the second says the backslash escapes nothing.

**A `"` string may span lines.** A literal newline inside the quotes is part of the value — `"one\ntwo"` written across
two lines is seven characters in a code-point-counted string. The reference refuses this (*Invalid or unexpected token*),
and the difference is deliberate: the loop ends a string at its quote, not at a line, so a string with a newline in it
is a value rather than a missing quote. Nothing in the runtime needs the restriction.

A comment opener inside a string is text. `"// not a comment"` and `"/* nor this */"` are strings, because the string arm
consumes bytes before the comment arm ever sees them.

## Comments and whitespace

`//` runs to the next newline **or to end of input**, so a file whose last line is a comment is complete. `/* */` is
*not* nested: it ends at the first `*/`, which is the reference's rule and C's, so a file that opens two comments and
closes one still ends with an open comment.

A `*/` with no opener is refused by name — *Unexpected '*/': no block comment is open; remove the stray '*/', or add an opening '/*'* — at the `*`. It used to be
reported as an unterminated regular expression, which was true of the mechanism and useless to the reader: the `*` was
lexed as an operator because nothing could have been multiplied there, the `/` then began a pattern, and the pattern ran
to the end of the line. The refusal now describes the source.

**What that refusal must not swallow is a real multiplication.** `a*/x/` is `a * /x/` when a value precedes the `*`,
and a pattern may contain `*/` (`/a*/` is a pattern of two characters and a slash): case 1506 pins both, because a
diagnostic that fires on valid arithmetic is worse than the vague one it replaced.

Whitespace is space, tab, newline, carriage return, vertical tab and form feed. Nothing else separates tokens.

## What the refusals say

Every message carries `file:line:col`; the table adds what the sentence says and where the column lands. When the fault
is mid-token the column points at the character the reader has to look at, not at the token's start — that is the
difference a reader feels, and each row below is pinned by the case named beside it.

| source | the sentence | column points at | case |
|---|---|---|---|
| `"open` | *Unterminated string: expected a closing '"' before the end of the file; add the closing quote* | the opening quote | 966 |
| `'open` | the same, naming the apostrophe | the opening quote | 970 |
| `"a` + backslash at EOF | *Unterminated string: the backslash at the end of the file escapes nothing; remove the trailing backslash, or escape the character after it* | the opening quote | 966 |
| `` `open `` | *Unterminated template literal: expected a closing '`' before the end of the file; add the closing backtick* | the opening backtick | 980 |
| `/* open` | *Unterminated block comment: expected '*/' before the end of the file; add '*/' to close the comment* | the `/*` | 971 |
| `*/` with no opener | *Unexpected '*/': no block comment is open; remove the stray '*/', or add an opening '/*'* | the `*` | 967 |
| `"\xGG"` | *\x needs two hex digits, but 'G' is not one; write two hex digits, as in \x41* | the first non-hex character | 972 |
| `"\u12g4"` | *\u needs four hex digits, but 'g' is not one; write four hex digits, as in \u0041* | the first slot that is not a hex digit | 973 |
| `"\u{}"` | *\u{...} needs one to six hex digits and a closing '}'; write a code point like \u{41}* | the `}` that arrived without them | 974 |
| `"\u{110000}"` | *Invalid code point U+110000 in a \u escape; write a code point up to U+10FFFF* | the backslash that opened the escape | 979 |
| `"\uD800"` | *U+D800 is half a surrogate pair in a \u escape; write the full pair as two \u escapes, or one code point with \u{...}* | the backslash that opened the escape | 982 |
| `0x` | *Expected digits after the base prefix; write at least one digit after the prefix, as in 0xFF* | the byte after the prefix | 965 |
| `1_`, `1__0`, `0x_1` | *A numeric separator must sit between two digits; put the '_' between two digits, as in 1_000* | the offending `_` | 969 |
| `0x1G` | *Expected ';' after let declaration but found 'G'; add ';' after the let declaration* | the `G` | 975 |
| `o.5` | *Expected a property name but found number 5; write a property name* | the digit | 976 |
| `let if = 1` | *Expected a variable name but found 'if'; write a variable name* | the keyword | 968 |
| `/abc` | *Unterminated regular expression literal; add the closing '/'* | the opening `/` | 981 |

Two faults on one line are reported one per run, each at its own column: case 977 has a broken number and an unclosed
string on one line and reports the number at its `;`, and case 978 fixes the number and reports the string at its own
quote — neither at column 1.

An unknown escape is **not** a refusal. `"\q"` is `q`, `"\b"` is a backspace and `"\f"` a form feed, which is the
reference's rule for a string and the reason the escape table names the control characters it once missed.
