# UTF-8 strings: length and indexing

Status: **design note only.** Current semantics are unchanged.

## What exists

Strings are UTF-8 bytes. `length`, indexing, iteration and position-taking
methods count **code points**, so each one decodes from the start of the
string; `byteLength()`, `codePoints()`, `codePointAt(i)` and `graphemes()`
expose the byte/code-point/grapheme views (`runtime/core.c`).

## Costs

- `s.length` is O(bytes): it walks the whole string every time.
- `s[i]` is O(bytes): it decodes from the start to the i-th code point.
- Loops like `for (let i = 0; i < s.length; i++) s[i]` become O(n^2).
- Concatenation allocates a new buffer; only the narrow `s += e` shape appends
  in place.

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
