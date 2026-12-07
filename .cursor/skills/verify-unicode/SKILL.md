---
name: verify-unicode
description: Check the UTF-8 and grapheme-cluster invariants of the Tandem runtime (runtime/core.c) after changing string encoding, decoding, indexing or grapheme segmentation. Use when a change touches tandem_utf8_encode/next, tandem_str_char, tandem_str_cp_length or tandem_grapheme_next.
---

# Verify Tandem's UTF-8 / grapheme invariants

Two promises the string semantics rest on:

1. **Round-trip.** Every Unicode code point can be encoded to UTF-8 and decoded
   back to the same code point, consuming exactly the bytes written, and a
   truncated sequence never consumes more bytes than it was given.
2. **Consistent indexing.** For any string, grapheme clusters partition it
   (concatenating them gives the string back, none is empty), their count
   never exceeds the code point count, and `s[i]` returns exactly the i-th
   code point's bytes.

Breaking either silently corrupts text handling (wrong lengths, slices that
split a character, indexes that drift after the first non-ASCII character).

## Tool, and why

No verifier for Tandem exists, and CBMC/z3/TLC are not installed here, so per
the guidance this checks the **real C code** with an exhaustive sweep (all
1,112,064 code points) plus generated strings (a fixed seed, 2000 cases from an
alphabet of multi-byte, combining, emoji, flag, Hangul and control characters).
It links `runtime/core.c` itself - not a model - with stubs only for runtime
symbols the string code never calls.

## How to run

```sh
.cursor/skills/verify-unicode/check.sh
```

It prints `PASS: all code points round-trip; 2000 generated strings partition`
and exits 0, or names the failing property and code point/string and exits 1.

## Telling a real bug from a bad check

- A `FAIL roundtrip` / `FAIL index mismatch` with a concrete `U+XXXX` or index
  is a real defect in the runtime (or an intentional semantic change: then
  update this skill and the README together).
- If the harness itself no longer builds because runtime symbols changed, fix
  the stubs in `check_utf8.c`, not the property.
- Never weaken a property to make it pass. If a case is out of contract (like
  decoding an empty buffer), state the contract in the harness comment.

## Coverage record

| Check | Covers |
|---|---|
| round-trip | `tandem_utf8_encode`, `tandem_utf8_next`, `utf8_len_at`, `utf8_decode_at` (runtime/core.c) |
| grapheme partition | `tandem_grapheme_next` (runtime/core.c) |
| code point length / indexing | `tandem_str_cp_length`, `tandem_str_char`, `cp_to_byte` (runtime/core.c) |

Not covered: grapheme *correctness* against the Unicode specification beyond
the partition invariants (the runtime's clustering is compared to UAX #29
rules by reading, and by `tests/cases/127-unicode.tdm` for known cases);
invalid-UTF-8 inputs beyond single bad bytes; `tandem_str_method`'s per-method
behaviour.

Last confirmed to describe the code at commit `d68d76f` (2026-12-07). When the
covered code changes, rerun the check; only after it confirms the verification
still describes the code should you move this commit forward.
