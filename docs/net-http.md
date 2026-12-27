# HTTP/1.1 server (`std/net/http`)

`http` in the runtime is a client and a one-shot server: `http.serveOnce` answers
one request on a connection and says `Connection: close`. A page needs more than
that — a browser fetches the document, the stylesheet, the script and every image
over one or two connections — so `std/net/http` is the connection loop, written
in Tandem on the same sockets.

```tandem
import * as web from "../../std/net/http.tdm";

const server = web.create((req) => {
  if (req.path === "/hello") return "hello " + req.queryParam("name");
  if (req.path === "/api") return web.Response.json({ ok: true });
  return new web.Response(404, "no route");
}, { port: 8080 });

server.start();          // runs until stop(); drop the promise to keep going
println(server.port);    // 8080, or the port the kernel chose when asked for 0
```

## A handler

`(req: Request) => Response`, and the answer may be a promise. A handler that
answers something other than a `Response` is read by `toResponse`:

| answer | sent as |
| --- | --- |
| `Response` | itself |
| `string` | 200, `text/plain; charset=utf-8` |
| `null` / `undefined` | 204, no body |
| `{ status, headers, body }` | the shape `http.serveOnce` handlers already use |

That last row is the point of the shape: a handler written for the runtime's
one-shot server runs on this one unchanged.

## Request

| member | answers |
| --- | --- |
| `method`, `target`, `path`, `query`, `version` | the request line, split |
| `headers` | a map with lowercased names; a repeated field is joined `, `, except `cookie`, joined `; ` |
| `header(name)` | the field or `null` |
| `cookie(name)` | one cookie's value, or `null` |
| `queryParam(name)` | one query parameter, percent-decoded, or `null` |
| `body` | the body as bytes (`number[]`), chunked or fixed-length, already de-chunked |
| `text()` | the body decoded as UTF-8, refusing invalid sequences |
| `form()` | `application/x-www-form-urlencoded` as a map, `+` read as a space |
| `json()` | `JSON.parse` of the body |
| `multipart(limits?, sink?)` | the parsed `multipart/form-data` form; the server has already streamed it when the content type is multipart |
| `peer`, `keepAlive`, `declaredLength` | the client's address, whether the connection stays open, the body size the client claimed |

A body is bytes, not a string. `std/net/bytes` is where the two directions meet,
and the reason is in its header: a string counts code points, so a body sliced at
a code-point offset corrupts at the first byte above `0x7f`.

## Response

| call | effect |
| --- | --- |
| `new Response(status, body?)` | a response; a non-empty body sets `text/plain` when no type is set |
| `Response.text`, `.html`, `.json`, `.bytes`, `.status`, `.redirect` | the same, with the type set |
| `set(name, value)` | replace a field |
| `append(name, value)` | add another field of the same name (that is how two `Set-Cookie` lines are sent) |
| `remove(name)` | drop a field |
| `send(text)` / `sendBytes(bytes)` | replace the body |
| `streamWith(producer)` | answer with chunks; `producer(writer)` writes them |

Framing is the server's: a handler's own `Content-Length`, `Transfer-Encoding`
and `Connection` fields are dropped, because a handler that sets them can only
disagree with the bytes that follow.

## Request body streaming

By default a request body is read before the handler runs, under the `body`
limit, and `req.body` is the whole value. For an upload that is larger than a
convenience limit, create the server with `streaming: true`:

```tandem
import * as web from "../../std/net/http.tdm";

const server = web.create((req) => {
  if (req.path !== "/upload") return new web.Response(404, "no route");
  const body = req.bodyStream as web.BodyStream;
  let total = 0;
  while (true) {
    const chunk = body.read();          // at most uploadChunk bytes
    if (chunk.length === 0) break;
    total += chunk.length;
  }
  return web.Response.json({ total: total });
}, { port: 8080, streaming: true, limits: { body: 16 * 1024 * 1024 } });
server.start();
```

In streaming mode the request head is still parsed first, but the body is
handed over as a `BodyStream` in `req.bodyStream` and `req.body` stays empty.
`BodyStream` understands both framings:

- `read()` returns the next chunk (at most `limits.uploadChunk`, default 64
  KiB) or an empty array at the end; chunked framing is de-framed as it is read
  and chunk extensions and trailers are consumed;
- `readAll()` returns the rest concatenated under the same cap, `text()` decodes
  it as UTF-8, and `discard()` drops the rest.

The body never grows in memory past one chunk. The total is still bounded by
`limits.body`: a fixed `Content-Length` over the cap is answered 413 before the
handler runs, and a chunked body is answered 413 as soon as its next chunk
crosses the cap. If a handler answers without reading the full body, the server
does not drain it: it marks the connection `Connection: close` instead of
reusing a socket with unread bytes on it.

## Compressing responses

`create(handler, { gzip: true })` compresses a buffered response body with gzip
when the request's `Accept-Encoding` accepts gzip and the handler has not set
its own `content-encoding`. The response gets `Content-Encoding: gzip`, a
`Vary: accept-encoding`, and a `Content-Length` of the compressed size. Bodies
that are not needed (204/304/HEAD), range responses (206), streaming responses
and bodies that are not valid UTF-8 are left as they are; `Accept-Encoding:
gzip;q=0` and `identity` are not compressed.

## multipart/form-data

`multipartBoundary(contentType)` extracts and validates the boundary from a
`multipart/form-data` content type: required, at most 70 characters from RFC
2046's boundary alphabet, no trailing space, quoted parameters unquoted. A
missing or malformed boundary is a `400`, and another `multipart/*` subtype is
a `415`.

`parseMultipart(contentType, body, limits?, sink?)` parses a buffered body and
answers a `MultipartForm`:

| member | answers |
| --- | --- |
| `parts` | every `MultipartPart` in order |
| `field(name)` | one text field, or `null` |
| `file(name)` | the first file part under that field name, or `null` |
| `files(name)` | every file part under that field name |

A `MultipartPart` carries `name`, `filename` (nullable), `contentType`
(nullable), `headers`, `size`, `body` (bytes when buffered) and `tempPath`
(when streamed to a file). Part headers are parsed with the request header
rules; `Content-Disposition: form-data` with a non-empty `name` is required,
and a `filename` carrying `/`, `\`, `.` or `..` is refused.

For a body too large to hold, drive `MultipartParser` with chunks. It scans
boundaries incrementally, keeps only one delimiter's length of pending bytes,
and hands each part's bytes to a sink as they arrive:

```tandem
import * as web from "../../std/net/http.tdm";

const sink = new web.FileSink("/tmp/uploads");
const parser = new web.MultipartParser(req.header("content-type"), {
  body: 32 * 1024 * 1024,   // whole body, boundaries included
  parts: 64,                // number of parts
  header: 8192,             // one part's header block
}, sink);
parser.write(chunk);        // any number of times, any chunk size
const form = parser.finish();
const photo = form.file("photo");   // photo.tempPath is a 0600 file under /tmp/uploads
```

A sink is any object with `begin(part)`, `write(part, bytes)` and `end(part)`,
called for file parts only (`begin` may return the temp path to record on
`part.tempPath`); `FileSink` is the temp-file one and also has `abort()`, which
removes every file it created when a parse fails. With no sink, file parts
stay in `part.body`. Field parts are always decoded into `form.field(name)`.

The server treats a multipart request specially: the connection loop feeds the
body to `MultipartParser` in 64 KiB windows (fixed-length or chunked) instead
of buffering it on `req.body`, and the handler receives the parsed form from
`req.multipart()`. Configure it with `options.multipart`:

```tandem
web.create(handler, {
  port: 8080,
  multipart: { dir: "uploads", body: 32 * 1024 * 1024, parts: 64, header: 8192 },
});
```

`dir` makes the server use a `FileSink`; `sink` accepts a custom sink object.
With neither, parts are buffered in memory under the same `body` limit, whose
default is 1 MiB. A multipart body over its limit is answered `413`, part
headers over `header` are `431`, too many parts are `413`, and every malformed
boundary or part header is `400`. RFC 2047 and 5987 encoded filenames are not
decoded.

## The client

`Client` is a plain HTTP/1.1 client over TCP, with no TLS and no HTTP/2. A
`https://` URL is refused with a `501` naming TLS, and a response whose status
line is not `HTTP/1.1` or `HTTP/1.0` is refused with a `505`. Create one client
and reuse it for a page's requests:

```tandem
import * as web from "../../std/net/http.tdm";

const client = new web.Client({
  timeout: 10000,   // milliseconds for one logical request, redirects included
  redirects: 5,     // maximum hops
  pool: 4,          // idle connections kept for reuse
});
const res = await client.get("http://127.0.0.1:8080/health");
if (res.status === 200) println(res.text());
client.close();
```

`client.request(method, url, options)`, `client.get(url, options)` and
`client.post(url, body, options)` are async and resolve to a `Response` with `status`, `fields`,
`body`, `url` (the final URL after redirects), `get(name)`, `text()` and
`json()`. `options` accepts `headers` (an object or a `Map`), `body` (a string
or bytes), `redirects` and `timeout`; the client's `limits` carry the same
knobs as fields plus its response bounds.

`keepAlive: true` is the default. A response that is not closed by the server
and whose framing is explicit (or `HEAD`, 204, 304) returns its socket to the
client's idle pool, keyed by origin; the pool holds at most `pool` connections.
A `Connection: close` response and any framing error close the socket instead.
The client requires an explicit `Content-Length` or chunked framing on a body; a
close-delimited response is refused rather than read to EOF.

Redirects follow `301`, `302`, `303`, `307` and `308` up to the hop limit, and a
`508` is raised past it. `303` always turns into a bodyless `GET`; `301` and
`302` do the same for methods other than `GET`/`HEAD`; `307` and `308` keep the
method and body. Relative `Location` values are resolved against the current
URL. Crossing to another origin drops an explicit `Authorization` or `Cookie`
field; the cookie jar still chooses what the new origin may receive.

With `gzip: true` (the default) the client sends `Accept-Encoding: gzip` and
decodes a gzip response body, leaving `Content-Encoding: identity` and the
decoded length on the response. Any other content coding is left untouched.
The cookie jar in `client.jar` stores each `Set-Cookie` from a response and
sends matching cookies by host and path; a `Secure` cookie is never sent over
this plain-HTTP client. A session cookie can be cleared with `client.jar.clear()`.

Every logical request has one deadline (default 30 seconds, `0` disables it).
It covers the connect/send/head/body waits and every redirect hop, and expiry
raises `HttpError` with status `408` instead of hanging the caller. The client
reads at most `head` bytes of response head (32768), `headers` response fields
(100), and `body` bytes of response body (4 MiB); a bigger body is refused with
`413`. A response with neither `Content-Length` nor chunked framing is refused
with `502`.

## Server-sent events

`SseWriter` writes a `text/event-stream` response over a `Response.streamWith`
producer. `event(data, options?)` writes the `id`, `event` and `retry` fields
and one `data:` line per newline-separated line of `data`; `start()` sends the
configured `retry` and the opening `: resync 0` comment. After an event
changes the id, the writer automatically sends a `: resync <id>` comment, and
`ping()` sends a `: ping <id>` keepalive comment. The `pingEvery` option makes
an idle gap trigger a ping before the next event. The producer's `event()` call
returns only when the runtime has written the bytes to the socket, so a slow
reader applies backpressure instead of building an unbounded queue.

```tandem
const res = new web.Response(200)
  .set("content-type", "text/event-stream")
  .set("cache-control", "no-cache");
res.streamWith((out: web.Writer) => {
  const sse = new web.SseWriter(out, { retry: 5000, pingEvery: 15000 });
  sse.start();
  sse.event("hello\nworld", { id: "1", event: "greeting" });
  sse.ping();
});
```

`SseClient` is the matching reader over the async client. Its `next()` method
resolves to one `SseEvent` (`id`, `event`, `data`, `retry`, `lastEventId`) in
stream order. It parses the SSE line grammar, ignores ordinary comments, and
treats a `: resync <id>` comment as a cursor update. When a stream ends or a
read fails, it closes the socket, waits for the server's `retry` value (default
1 s, overridden by `options.retryMs`), reconnects, and sends the last event id
as `Last-Event-ID`. `options.maxRetries` bounds consecutive failed reconnects
(default 5; `0` waits forever). `close()` stops the reader and closes its
stream; `lastEventId()` reports the current cursor.

```tandem
const client = new web.Client({ timeout: 10000 });
const sse = new web.SseClient(client, "http://127.0.0.1:8080/events");
const first = await sse.next();
if (first !== null) println(first.id + ": " + first.data);
sse.close();
```

The underlying `client.openStream(method, url, options)` sends one request and
returns a `ClientStream` with `status`, `fields`, `get(name)`, `read()` and
`close()`; `read()` answers the next chunk or an empty array at the end. Streams
do not follow redirects and require an explicit `Content-Length` or chunked
framing. The client's plain-HTTP limits still apply: no TLS, no HTTP/2, and a
502 for a response with no framing.

## Limits

Every limit is checked before a byte is trusted, and every refusal is named:

| limit | default | answered |
| --- | --- | --- |
| request line | 8192 bytes | 431 |
| head (request line + headers) | 32768 bytes | 431 |
| header fields | 100 | 431 |
| body | 1 MiB | 413 |
| upload chunk | 65536 bytes | chunk size ceiling in streaming mode |
| multipart body | 1 MiB | 413 |
| multipart parts | 64 | 413 |
| multipart part headers | 8192 bytes | 431 |
| connections | 256 | 503 |
| requests per connection | 100 | connection closed |
| idle keep-alive | 30000 ms | connection closed silently |
| header deadline | 10000 ms | 408 and connection closed |
| shutdown grace | 5000 ms | remaining connections closed after drain |

`create(handler, { limits: { body: 4096 } })` overrides them, including
`requestLine`, `head`, `headers`, `body`, `connections`, `requestsPerConnection`,
`idleTimeout`, `headerTimeout` and `shutdownGrace`.

The framing refusals are the security-relevant ones, and they are deliberate:

- a body with **both** `Content-Length` and `Transfer-Encoding` is a 400 — that
  is the request-smuggling shape;
- two different `Content-Length` values are a 400;
- a transfer coding other than `chunked` is a 501;
- an obs-fold continuation line is a 400;
- a method or header name that is not a token is a 400;
- `HTTP/1.1` without `Host` is a 400, and a version that is not 1.0 or 1.1 is a 505.

## Connections

Each connection is an async function, so the runtime's event loop interleaves
them while their sockets wait: there is no thread per connection, and nothing
blocks the loop except synchronous file I/O. Keep-alive is HTTP/1.1's default and
is dropped by `Connection: close`, by a framing error, or when an idle socket
passes `limits.idleTimeout`.

A request head gets a single deadline from its first byte: a client that sends
half a header and stalls is answered with `408` and the connection closes, rather
than occupying a task forever. The deadline is armed as a silent socket timeout,
so expiry is a clean end of stream rather than a runtime panic. Request-line and
header-block byte caps are a `431`; a body over `limits.body` is a `413` before it
is read, and a chunked body is a `413` as soon as its next chunk crosses the cap.
Each refusal carries `Connection: close` and the server closes the socket.

`stop()` sets the flag and then connects to the listener to wake the parked
`accept`, which is the only way to interrupt it without leaving an accept reading
a closed descriptor. The loop then closes the listener and returns `server.port`
when its promise settles.

`await server.shutdown()` is the graceful form: it stops accepting immediately,
waits up to `limits.shutdownGrace` (or an explicit millisecond argument) for
in-flight responses to finish writing, and then closes whatever connections are
still open. `stop()` remains the immediate stop for tests and shutdown paths that
have already drained their work.

## WebSocket client and framing

`ws.connect(url, headers?, options?)` is the client side of the same framing:
`ws://` and `wss://`, masked client frames, text and binary messages,
fragmented messages reassembled across continuation frames, `ping` answered by
`pong` (and `pong` skipped), close codes validated and echoed, and invalid UTF-8
text closed with `1007`. `ws.send` sends text, `ws.sendBinary` sends binary, and
`ws.recv` returns the assembled message or `""` once the close handshake ends.
`ws.isOpen` reports whether the connection is still open; `ws.close(fd, code?,
reason?)` sends the close frame and closes the socket.

A `ws.connect` client offers `permessage-deflate` with
`client_no_context_takeover` and `server_no_context_takeover`. A server that
accepts it echoes the extension in the `101` response, and both directions then
set RSV1 on compressed data frames and inflate them on receipt. `upgradeWebSocket`
accepts the extension when the request offers it, or a route can turn it off with
`{ permessageDeflate: false }`; pass `{ permessageDeflate: false }` to
`ws.connect` to keep a client uncompressed.

## WebSocket upgrades

A route answers a WebSocket handshake with `upgradeWebSocket(req, session,
options?)`. The router sees the request as an ordinary `GET` on its path:
middleware runs, the route table dispatches, and the handler returns the
upgrade answer like any other response. The handshake headers are what make it
an upgrade, and `req.isWebSocketUpgrade()` is true when `Upgrade: websocket`
and `Connection: upgrade` are both present:

```tandem
import * as web from "../../std/net/http.tdm";

const server = web.create((req) => {
  if (req.path !== "/chat") return new web.Response(404, "no route");
  return web.upgradeWebSocket(req, (sock) => {
    while (true) {
      const message = ws.recv(sock);
      if (message.length === 0) break;
      ws.send(sock, message);
    }
  }, { protocols: ["chat"] });
}, { port: 8080 });
server.start();
```

The std connection loop has already read the request head when the handler
answers, so the socket cannot be handed to `ws.accept`: that reads the
handshake itself and would wait for bytes already consumed. Instead the server
calls the runtime's `ws.acceptRequest(fd, key, { protocol, buffered })`:

- the 101 response, `Sec-WebSocket-Accept` and the selected
  `Sec-WebSocket-Protocol` are written by the runtime from the parsed request;
- bytes the connection reader buffered after the head (a first frame that
  arrived in the same packet as the handshake) are seeded into the WebSocket
  reader, so the first message is not lost;
- the descriptor is registered as a WebSocket connection, and the session
  receives it; `ws.send`, `ws.sendBinary`, `ws.recv`, `ws.ping` and `ws.close`
  work on it until the session returns;
- after the session returns or throws, the server closes the WebSocket and the
  connection — an upgraded connection never re-enters the HTTP keep-alive loop.

The handshake is validated before anything switches protocols. A wrong request
gets a plain HTTP refusal, not a 101: a non-GET method is a 405 with
`Allow: GET`; a missing `Upgrade: websocket` or `Connection: upgrade` token is
a 400; a `Sec-WebSocket-Version` other than `13` is a 426 naming version 13; a
key that is not the base64 of sixteen bytes is a 400.

`Sec-WebSocket-Protocol` is negotiated from the server's preference:
`protocol: "chat"` or `protocols: ["chat", "superchat"]` lists what the handler
accepts, and the first one the client offered is selected and echoed. If the
handler names a subprotocol and the client offered none of them, the handshake
is refused with 400 rather than answered without the protocol the session
expects. With no list, any client offer is ignored and no protocol field is
sent.

## What it does not do

- **No HTTP/2 and no TLS.** The runtime has both on `http.serveOnce`
  (`alpn`, `cert`, `key`); this server is HTTP/1.1 over a plain socket. A
  deployment puts TLS in front of it, which is what a reverse proxy is for, so
  a `wss://` WebSocket terminates at that proxy and reaches this server as a
  plain `ws://` upgrade.
- **No automatic gzip of streaming output.** `gzip: true` compresses buffered
  responses only; a streamed response sets its own `content-encoding` if it
  wants one.
