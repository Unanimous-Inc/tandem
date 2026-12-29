# What a web framework needs, against what the runtime has today

Updated at main `454d487` (28 Dec 2026): what `std/` and the runtime already
give someone building a server-rendered web framework in tandem, what is
partial, and what is missing. Each line names the evidence: a module, a case in
`tests/cases`, or a function.

The starting point is present and tested: one connection loop with keep-alive,
chunked framing and request streaming (`std/net/http`), routing and middleware
(`std/web/router`), a session manager (`std/web/session`), static files and
uploads (`std/web/assets`), templates (`std/web/template`), the application
layer (`std/web/app`), an OAuth client (`std/net/oauth`), and the runtime's own
sockets, cookies, WebSocket and HTTP/2 primitives.

| need | state | evidence |
| --- | --- | --- |
| routing | **present** | `std/web/router`: literal, `:param` and trailing `*wildcard` patterns, method dispatch with `HEAD` fallback, a 405 with `Allow`, `OPTIONS` 204, `notFound` and case 2240; `docs/web-router.md`. |
| middleware | **present** | `Router.use((req, next) => answer)` runs in registration order and wraps routes and the 404/405/OPTIONS answers (case 2240; `docs/web-router.md`). `std/web/middleware` adds the App-ready chain helpers `chain`/`before`/`after`, `requestLogger` (`{ method, path, status, ms }`), `cors` over an origin allowlist with preflights, and `bodyLimit` with a JSON 413; cases 2582-2585, `docs/web-framework.md`. |
| cookies | **present** | `Request.cookie`, `Response.append` for a second `Set-Cookie`, `http.parseCookie`/`parseSetCookie`/`formatSetCookie`, signed cookie builder `session.cookieHeader`; cases 155, 191, 1089, 1090. |
| sessions | **present** | `std/web/session`: `Sessions`, `open`, `commit`, `rotate`, `destroy`, `MemoryStore`/`FileStore`/`SqliteStore`, CSRF; cases 2220-2224. Cookie or server mode both present. |
| multipart | **present** | `std/net/http` has `multipartBoundary`, `parseMultipart`, `MultipartParser`, `FileSink` and `Request.multipart()`; the server parses multipart bodies off the socket by default and writes file parts to disk when `options.multipart` names a `dir` or `sink`, and cases 2270-2273 cover parts, files, limits and malformed input (`docs/net-http.md`). `Uploads.put` still takes a raw file body and refuses `multipart/` with 415. |
| static files | **present** | `std/web/assets`: `Assets.handle` (strong ETag, Last-Modified, conditional 304, single-range 206, multi-range 416 refusal, content-range, compression, traversal and symlink refusal, content-hash cache policy with a `cacheControl` override); `Uploads.put` sniffs the type from bytes; cases 2230-2234 and 2249-2251. |
| dev server | **present** | `tandem web dev` (`compiler/web.c`) builds the app, serves a static root on `127.0.0.1`, injects the SSE live-reload client into HTML, rebuilds on source changes and serves a 500 build-error page; cases 2290-2291. Production `tandem web build` emits a deployable out-dir with the compiled server, content-hashed static assets, rewritten HTML references, cache policy, precompressed `.gz` siblings and content-hash ETags; cases 2384-2385 and 2600-2601, `docs/web-dev.md`. |
| templating | **present** | `std/web/template`: HTML escaping by default with `{{{ … }}}` as the explicit raw escape, `{{ path }}` interpolation over a Map/object context, loops and conditionals, compile-time includes and `extends`/`block` layouts, a filter pipeline (`upper`, `lower`, `length`, `default`, `date`) and the escape-context matrix for HTML attribute, URL-component and JavaScript-string positions via `escapeAttr`/`escapeUrl`/`escapeJs`/`escapeIn` or the terminal `attr`/`url`/`js` filters, and a parsed `Template` that renders many times (`docs/web-template.md`; cases 2260-2267). |
| WebSocket | **present** | runtime `ws.connect accept acceptRequest send sendBinary recv ping close isOpen`, cases 149, 150, 153, 192, 2257-2259; client and server speak text, binary, fragmented, ping/pong and close-code framing and negotiate `permessage-deflate`. `std/net/http` has the upgrade hook: a route answers `upgradeWebSocket(req, session, options?)`, the router sees an ordinary GET, the server validates the handshake and hands the parsed key, selected subprotocol, buffered frame bytes and deflate choice to `ws.acceptRequest`; cases 2241-2243, `docs/net-http.md`. |
| streaming | **present** | responses stream: `Response.streamWith`, `Writer` with chunked framing, assets stream in 64 KiB windows (`docs/web-assets.md`). Requests stream with `streaming: true`: `req.bodyStream` (`BodyStream.read/readAll/text/discard`) de-frames fixed-length and chunked bodies under the `limits.body` cap in `uploadChunk` pieces (`docs/net-http.md`, cases 2245-2248), and the std server can gzip buffered responses. |
| server-sent events | **present** | `SseWriter` over a streamed response emits id/event/retry fields, automatic `: resync <id>` comments, keepalive `: ping` comments, and blocks on socket write as backpressure. `SseClient` reads through `Client.openStream`, parses the line grammar, reconnects with `Last-Event-ID`, and honours the server's `retry` (`docs/net-http.md`; cases 2620-2623). |
| body parsing | **present** | urlencoded `Request.form()`, `Request.json()`, query `Request.queryParam` with percent-decoding, multipart `Request.multipart()`, and byte/string conversion in `std/net/bytes` (`docs/net-http.md`). |
| error answers | **present** | `Server.handle` catches handler errors: `HttpError` keeps its status, anything else is a 500; the router lets the same errors reach the server. The App layer renders clean 404/405/500 pages with JSON negotiation and an `Allow` header on a 405 (`std/web/app.tdm`). |
| application layer | **present** | `std/web/app`: an `App` owns routes and a `(ctx, next)` middleware chain over `std/web/router`, error pages, static mounts, session and CSRF wiring, form/JSON/TOON body parsing, template rendering with layouts, redirects and cookie helpers (`docs/web-framework.md`; cases 2372-2375, 2378 and 2388-2389). |
| TLS and HTTP/2 | **partial** | the runtime has both on `http.listen`/`serveOnce` (`alpn`, `h2.connect request read close`, cases 158, 160, 153); the `std/net/http` server is HTTP/1.1 over a plain socket (`docs/net-http.md`). |

## What remains

1. **TLS and HTTP/2 on the std server** — the runtime listener has certificates
   and ALPN, but `std/net/http` is still plain HTTP/1.1; a deployment puts TLS
   in front of it.
## Landed in this stack

- **Routing and middleware** — `std/web/router` with literal, `:param` and
  trailing `*wildcard` patterns, method dispatch, 405 with `Allow`, `OPTIONS`
  204, custom not-found handler and `(req, next)` middleware; case 2240;
  `docs/web-router.md`.
- **Multipart** — `std/net/http` parses buffered and streamed multipart bodies
  with part limits, filename safety and `FileSink` streaming to disk; cases
  2270-2273; `docs/net-http.md`.
- **Templating** — `std/web/template` with escaping on by default, raw escape,
  loops/conditionals, compile-time includes/layouts and the filter pipeline;
  cases 2260-2267; `docs/web-template.md`.
- **WebSocket upgrade** — `std/net/http`'s `upgradeWebSocket` with the
  runtime's `ws.acceptRequest`, subprotocol selection, handshake refusals,
  buffered-frame handoff and router dispatch; cases 2241-2243; `docs/net-http.md`.
- **Request streaming and response gzip** — `std/net/http` hands the body to
  the handler as a bounded `BodyStream` (`streaming: true`) with fixed-length
  and chunked framing, plus optional response gzip; cases 2245-2248;
  `docs/net-http.md`.
- **Server-sent events** — `std/net/http` `SseWriter` over streamed responses
  with id/event/retry fields, resync comments, keepalive pings and socket
  backpressure, and `SseClient` over `Client.openStream` with parsing,
  reconnect and `Last-Event-ID`; cases 2620-2623; `docs/net-http.md`.
- **Application layer** — `std/web/app` with routes and middleware, clean error
  pages, static mounts, session/CSRF wiring, form/JSON/TOON bodies, templates
  with layouts, redirects and cookies, plus `examples/web-app`; cases
  2372-2375, 2378 and 2388-2389; `docs/web-framework.md`.
- **Scaffold and full example** — `tandem new webapp <dir>` writes a working
  project with a relative std import; `examples/web/notes` is a full app with a
  `lib/db` table over in-memory SQLite, CSRF form posts, create/detail/delete
  routes and a JSON API; cases 2580-2581; `docs/web-framework.md`.
- **Middleware helpers** — `std/web/middleware` composes `(ctx, next)` layers
  with `chain`, `before` and `after`, and ships `requestLogger`, `cors` over an
  origin allowlist and `bodyLimit` (JSON 413), wired into the scaffold default
  app; cases 2582-2585; `docs/web-framework.md`.

## Estimates for the rest

| unit | what it changes | size |
| --- | --- | --- |
| TLS/HTTP/2 on the std server | runtime listener with certificate and h2, `Server` options and an ALPN branch; tests with the existing test certificate | one PR, C + std |
