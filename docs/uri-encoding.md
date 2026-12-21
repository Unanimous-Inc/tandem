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

## File URLs

`url.pathToFileURL(path)` and `url.fileURLToPath(url)` are the reference's pair
for moving between a path on this machine and a `file:` URL, and the encoder is
the whole subject: a file name may contain `%`, `?` and `#`, and each written
literally changes what the URL means.

| character | in the URL |
| --- | --- |
| `A-Z a-z 0-9` and `- _ . ~ ! $ & ' ( ) * + , ; = : @` | literal |
| `/` | literal: it stays a separator |
| `%` `?` `#` `\`, space, every byte above `0x7F`, every control byte | a UTF-8 percent escape in upper case |

So `/tmp/a b.txt` is `file:///tmp/a%20b.txt`, `/tmp/a#b?c` is
`file:///tmp/a%23b%3Fc`, `/tmp/100%.txt` is `file:///tmp/100%25.txt` and
`/tmp/ü.txt` is `file:///tmp/%C3%BC.txt`. A relative path is resolved against the
working directory first, the way the reference resolves it.

The way back decodes every escape with the **strict** decoder, so a `%` that is
not an escape throws `URIError: URI malformed` — the lenient `url.decode` would
have answered the literal text, which is not the file it names. Three inputs are
refused with a `TypeError` a program can catch:

- a URL whose scheme is not `file:`;
- a host other than an empty one or `localhost`, because a host is a network
  location and this runtime reads files on this machine;
- a path with an encoded `/` (`%2F`), because that would name a directory
  separator the URL does not have.

`url.fileURLToPath` takes the string or the object `url.parse` answers, so the
pair composes without formatting anything back out.

A `file:` URL always carries its authority marker: `file:///tmp/x.js` is what the
reference answers and what `url.parse` here answers, and the parsed object's
`slashes` field (`true`, or `null` when the reference string had none) is what
`url.format` reads to put the marker back. Without it `file:///x` came back from
a parse-then-format as `file:/x`, which is a different reference.

`url.encodeComponent(text)` and `url.decodeComponent(text)` are the same two
escapes for a value rather than a whole URI: the component form escapes the
reserved characters (so a value can sit inside a query), the URI form keeps them.
