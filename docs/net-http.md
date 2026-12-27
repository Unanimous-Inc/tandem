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

## Limits

Every limit is checked before a byte is trusted, and every refusal is named:

| limit | default | answered |
| --- | --- | --- |
| request line | 8192 bytes | 414 |
| head | 32768 bytes | 431 |
| header fields | 100 | 431 |
| body | 1 MiB | 413 |
| connections | 256 | 503 |
| requests per connection | 100 | connection closed |

`create(handler, { limits: { body: 4096 } })` overrides them.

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
is dropped by `Connection: close`, by a framing error, or by the runtime's
30-second socket timeout on an idle connection.

`stop()` sets the flag and then connects to the listener to wake the parked
`accept`, which is the only way to interrupt it without leaving an accept reading
a closed descriptor. The loop then closes the listener and returns `server.port`
when its promise settles.

## WebSocket upgrades

A route answers a WebSocket handshake with `upgradeWebSocket(req, session,
options?)`. The router sees the request as an ordinary `GET` on its path:
middleware runs, the route table dispatches, and the handler returns the
upgrade answer like any other response. The handshake headers are what make it
an upgrade, and `req.isWebSocketUpgrade()` is true when `Upgrade: websocket`
and `Connection: upgrade` are both present:

```tandem
import * as http from "../../std/net/http.tdm";

const server = http.create((req) => {
  if (req.path !== "/chat") return new http.Response(404, "no route");
  return http.upgradeWebSocket(req, (sock) => {
    while (true) {
      const message = ws.recv(sock);
      if (message.length === 0) break;
      ws.send(sock, message);
    }
  }, { protocols: ["chat"] });
}, { port: 8080 });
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
- **No automatic gzip of handler output.** The runtime's one-shot server does
  that; here the asset module compresses what it serves, and a handler that wants
  a compressed body sets `content-encoding` itself.
