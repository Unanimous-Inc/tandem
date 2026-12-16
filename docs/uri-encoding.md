# URI encoding: the four ECMAScript functions

`encodeURI`, `encodeURIComponent`, `decodeURI` and `decodeURIComponent` are
globals, and they are the ECMAScript functions rather than the `url`
namespace's own encoders. The two pairs are not the same escape and both are
kept, deliberately:

- `url.encode(text, keepReserved)` / `url.decode(text)` are the URL-internal
  escape (RFC 3986) for building and reading a URI. `url.decode` is lenient: a
  `%` that is not followed by two hex digits is left as it is, because text
  taken out of a URL in practice has such things in it.
- The four globals are what a program compares against node. A value sent to a
  server has to match the server's own reference implementation byte for byte,
  which is why they are implemented separately (`runtime/url.c`) instead of
  sharing the URL-internal set.

## The sets

`encodeURIComponent` escapes everything except `A-Z a-z 0-9` and the marks
`- _ . ! ~ * ' ( )`. Those marks are the part a hand-rolled encoder usually
gets wrong: they are explicitly **not** escaped.

`encodeURI` keeps the same characters plus `; / ? : @ & = + $ , #`, so the
result is still the URI it was. `[` and `]` are reserved in RFC 3986 and
escaped by both functions, which is what ECMAScript does.

Encoding is over UTF-8 bytes: `👍` is four escapes, `₹` is three, and the hex
digits are upper case.

## Decoding

`decodeURIComponent` decodes every escape. `decodeURI` keeps the escapes of
`; / ? : @ & = + $ , #` exactly as they were written — `%2C` stays `%2C` and
`%3f` stays `%3f` — so the URI still means what it meant.

Both decoders throw `URIError: URI malformed` and decode nothing else when the
text is not valid: a `%` that is not two hex digits, or escaped bytes that are
not one UTF-8 sequence, including overlong forms, escaped surrogates and
anything past U+10FFFF. A caller validating input depends on that throw, which
is why the lenient `url.decode` behaviour is not reused here.

Like every other runtime-thrown error in Tandem, the message carries the name
as a prefix (`URIError: …`) and the error itself is an `Error`, matching what
`JSON.parse` does with `SyntaxError`.

## Pinned against node

`tests/differential/947-uri-encoding` runs the same matrix through Tandem and
node and compares stdout byte for byte, including the malformed cases; the
divergence file would record any difference rather than absorb it.
`tests/cases/985-uri-functions-match-ecmascript.tdm` states the rules and the
`URIError` message for a reader.
