# json-stream — a streaming JSON reader

`JSON.parse` reads one whole document into a value. When the text arrives in
chunks — a response body being read, a JSON Lines log, a file larger than the
memory it is worth — `JSON.reader` pulls one event at a time instead, holding
only the input that has not been turned into events yet and the nesting it is
inside.

```tandem
const r = JSON.reader();
JSON.push(r, '{"name":"Ada","scores":[3,4.5],"ok":true,"none":null}');
JSON.end(r);
let ev = JSON.next(r);
while (ev !== null) {
  println(ev.type);
  ev = JSON.next(r);
}
JSON.close(r);
```

The reader handles the same JSON grammar as `JSON.parse` (RFC 8259) and
accepts a sequence of top-level values separated by whitespace (two documents,
JSON Lines / NDJSON), emitting `document-end` after each one.

## Surface

| method | answers |
| --- | --- |
| `JSON.reader(options?)` | a reader handle; `options.depth` is the nesting ceiling, 1..256 (default 128) |
| `JSON.push(handle, chunk)` | the number of buffered bytes not yet consumed; throws after `JSON.end` |
| `JSON.next(handle)` | the next event object, or `null` when more input is needed |
| `JSON.end(handle)` | marks the input finished; a later incomplete token is an error |
| `JSON.done(handle)` | `true` once the input has ended and every buffered byte was consumed |
| `JSON.position(handle)` | `{ offset, line, column }` of the next unconsumed byte (1-based line and column) |
| `JSON.close(handle)` | releases the handle |

`JSON.next` only consumes a token when it is complete; a string or number
split across two `push` calls waits for the next chunk (or `JSON.end`, which
turns the wait into a thrown `json:` error). The reader throws on malformed
JSON — an unescaped control byte, an unknown escape, a broken surrogate pair,
an invalid number, a trailing comma, a depth past `options.depth`, or a byte
that cannot start a value — naming the line and column where it was found.

## Events

Each event is an object with a `type`; scalar and key events carry `value`.

| type | value |
| --- | --- |
| `begin-object` / `end-object` | — |
| `begin-array` / `end-array` | — |
| `key` | the member name (string) |
| `string` | the decoded string |
| `number` | the number |
| `boolean` | `true` or `false` |
| `null` | `null` |
| `document-end` | — |

Rebuilding a value from the events is a stack walk; the round-trip case in
`tests/cases/1850-json-stream-reader-round-trip.tdm` streams a fixture written
by Python's `json` module one byte at a time, reassembles it, and checks it
against the same document parsed in one piece.
