# UTF-8 strings: length and indexing

Status: **option A is implemented, in the two forms that cost nothing per
string.** The rest of the note is still a design note.

## What exists

Strings are UTF-8 bytes. `length`, indexing, iteration and position-taking
methods count **code points**; `byteLength()`, `codePoints()`, `codePointAt(i)`
and `graphemes()` expose the byte/code-point/grapheme views
(`runtime/core.c`).

## Converting a value to a string

`String(v)`, an interpolation, `"x" + v`, the join an array does over its
elements, and a message built by concatenating into an `Error` all go through
one conversion (`tandem_str_from_value` in `runtime/core.c`), so they cannot
disagree with each other.

A value that carries a `toString` answers for itself: a class method, or a
function-valued `toString` property on a plain object. The rule is:

- The method is used, and a string result is the conversion.
- A result that is not a string is converted again, the way JavaScript coerces
  a `toString` result. `{ toString: () => 42 }` prints `42`.
- No `toString` is not an error: the value keeps its representation, the form
  it prints as in the REPL and as a field inside another value.
- A `toString` that comes back to the value it is converting stops at the
  cycle and prints `[Circular]` instead of looping.

A join is the one place the rule differs, and it differs on purpose: a
nullish element is an empty field, so `[1, null, 2].join(",")` is `"1,,2"` and
`String([null])` is `""`, while `String(null)` is still `"null"` and
`"x" + null` is `"xnull"`. `String(array)` is the join, so it follows the same
rule, and the rule holds at every depth because a nested array is joined by
the same path. This is `tandem_join_item` in `runtime/core.c`, deliberately
separate from `tandem_str_from_value`: putting it in the conversion would
change what `String(null)` means for everyone.

`print`/`println` are not part of this: they are the inspection printer and
show the representation, so `println(obj)` displays the object's fields even
when the object has a `toString`.

## Costs

- `s.length` is O(1) for an ASCII string and O(bytes) otherwise.
- `s[i]` is O(1) for an ASCII string. Otherwise it decodes from the previous
  lookup in the same string, so a forward walk is O(1) per step and only a
  backward jump to an earlier index costs a rescan from the start.
- Loops like `for (let i = 0; i < s.length; i++) s[i]` are O(n) for ASCII text
  and for any forward walk; they used to be O(n^2) in every case.
- Concatenation allocates a new buffer; only the narrow `s += e` shape appends
  in place.

Implemented as: `STR_ASCII` in the capacity word, set where the bytes are first
known and propagated through concat and append; and a `(code point index, byte
offset)` pair in the string header, written by the index path and used as the
starting point for the next lookup. Neither changes semantics: the flag is only
a fast path, and the pair is only a starting point for a forward decode.

## Option A: cached code-point length

Store a code-point count (and a "valid UTF-8" flag) in the string header,
computed once on creation. Immutable strings make the cache safe; the in-place
append path invalidates or increments it.

Trade-off: O(1) `length`, small memory cost per string, and one more invariant
to maintain in every string constructor. Does not help indexing.

## Option B: byte-oriented indexing by default

Make `s[i]` return the i-th *byte* as a one-byte string, like a `Uint8Array`
view, and keep code-point indexing as `codePointAt(i)`/`codePoints()`.

Trade-off: O(1) indexing and slicing, but a semantic break for every program
that indexes strings and expects code points (and it can split a character).
Would need a migration note and probably an opt-in flag.

## Option C: cached byte-offset table

For long strings, cache every k-th code-point byte offset (a sparse index), so
indexing is O(k) after the first build.

Trade-off: fast repeated indexing, more memory (one entry per k code points),
and cache invalidation on every mutation. Good for parsers that scan a string
many times.

## Option D: document and warn

Keep code-point semantics, document the O(n) cost, and let users call
`codePoints()` once when they need repeated access.

Trade-off: no code risk, no speedup.

## Proposal

Do A now (small, safe, removes the most common quadratic: `length` in a loop).
Measure indexing hot spots before B or C; B is a semantic break that needs a
deliberate decision, and C only if a profile shows repeated indexing of long
strings. Defaults stay code-point based.


## Builder: the growable text buffer

`Builder` is a built-in class (runtime/builder.c) for building text from many
pieces without an array in between. A `Builder` has an inline 32-byte first
block; when the text outgrows it, the bytes move to a normal string block whose
capacity doubles (64, 128, ...), so appends are amortised constant and a
counted loop of literal appends reserves once and writes at a cursor.

| method | what it does |
|---|---|
| `append(part: string): Builder` | appends the text; returns the builder (a `char` converts to its one code point like any value `String` takes) |
| `clear(): void` | empties the text; keeps the buffer for reuse unless it was handed out |
| `len(): f64` | the code-point count, the same number `toString().length` answers |
| `toString(): string` | the text, with the builder left usable; the first call hands the backing string out without a copy and the next append copies it, so a held string never changes |
| `take(): string` | the text, handed over without a copy when it is in the backing block, and the builder reset to empty |

```tandem
const parts = new Builder();
for (let i = 0; i < 3; i++) parts.append("abcd");
const joined = parts.take();   // "abcdabcdabcd", length 12
parts.len();                   // 0
```

The buffer's flags are kept per append: an ASCII piece never sets `STR_ASCII`
back on a non-ASCII buffer, and the code-point count is folded alongside it, so
`length` and `charCodeAt` on the result are right without a scan. The ASCII rule
is the same one `string` uses; see the top of this note.

## Sorting a string array

`Array#sort()` with no comparator orders strings by code unit, the same
`tandem_str_cmp` order any `<` uses. The runtime does not send that case
through the generic merge with its per-comparison conversions: an all-string
array is turned into a key array once (first eight bytes as one big-endian
word, length, value) and quicksorted in place. A key of at most eight bytes
is fully held by its word; longer keys fall through to `memcmp` from byte
eight only when the words tie. Equal strings are indistinguishable, so
stability is not observable there and the path is free to be a quicksort;
arrays with a comparator or with any non-string element keep the stable merge.
See the control row `str-sort` in `benchmarks/control/README.md` for the
measured before and after.
