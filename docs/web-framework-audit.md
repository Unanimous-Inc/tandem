# What a web framework needs, against what the runtime has today

An audit taken at main `9e6b8a79` (26 Dec 2026), after the web stack
(#559-#562) and bare std imports landed: what `std/` and the runtime already
give someone building a server-rendered web framework in tandem, what is
partial, and what is missing. Each line names the evidence: a module, a case in
`tests/cases`, or a function.

The starting point is present and tested: one connection loop with keep-alive
and chunked framing (`std/net/http`), a session manager (`std/web/session`),
static files and uploads (`std/web/assets`), an OAuth client (`std/net/oauth`),
and the runtime's own sockets, cookies, WebSocket and HTTP/2 primitives.

| need | state | evidence |
| --- | --- | --- |
| routing | **missing** | `std/net/http` takes one `handler` per server (`create`, `http.tdm:869`); no pattern matcher, path parameters or method table anywhere in `std/`. |
| middleware | **missing** | the server calls one handler (`http.tdm:776`); no chain, layer or `next`. Closed in the same unit as routing: `std/web/router.tdm`. |
| cookies | **present** | `Request.cookie` (`http.tdm:128`), `Response.append` for a second `Set-Cookie` (`http.tdm:254`), `http.parseCookie`/`parseSetCookie`/`formatSetCookie` (`SPEC.md:531`), signed cookie builder `session.cookieHeader` (`session.tdm:72`); cases 155, 191, 1089, 1090. |
| sessions | **present** | `std/web/session`: `Sessions`, `open`, `commit`, `rotate`, `destroy`, `MemoryStore`/`FileStore`/`SqliteStore`, CSRF (`session.tdm:546,638,669,679,722`); cases 2220-2224. Cookie or server mode both present. |
| multipart | **missing** | `Uploads.put` refuses `multipart/` with a 415 (`assets.tdm:599-600`); `docs/web-assets.md:53-54` says "A multipart parser is a later unit". `Request.form()` reads urlencoded only (`http.tdm:152`). |
| static files | **present** | `std/web/assets`: `Assets.handle` (strong ETag, Last-Modified, conditional 304, single-range 206, multi-range 416 refusal, content-range, compression, traversal and symlink refusal, content-hash cache policy with a `cacheControl` override) (`assets.tdm:197`); `Uploads.put` sniffs the type from bytes (`assets.tdm:502,608`); cases 2230-2234 and 2249-2251. |
| templating | **present** | `std/web/template`: HTML escaping by default with `{{{ … }}}` as the explicit raw escape, `{{ path }}` interpolation over a Map/object context, loops and conditionals, compile-time includes and `extends`/`block` layouts, a filter pipeline (`upper`, `lower`, `length`, `default`, `date`) and the escape-context matrix for HTML attribute, URL-component and JavaScript-string positions via `escapeAttr`/`escapeUrl`/`escapeJs`/`escapeIn` or the terminal `attr`/`url`/`js` filters, and a parsed `Template` that renders many times (`docs/web-template.md`; cases 2260-2267). |
| WebSocket | **present** | runtime `ws.connect accept acceptRequest send sendBinary recv ping close isOpen` (`SPEC.md:532`, `runtime/net.c:3562`), cases 149, 150, 153, 192, 2257-2259; client and server speak text, binary, fragmented, ping/pong and close-code framing and negotiate `permessage-deflate` (server `upgradeWebSocket` at `http.tdm:413`, `ws.acceptRequest` at `net.c:5104`, client `ws.connect`). `std/net/http` has the upgrade hook: a route answers `upgradeWebSocket(req, session, options?)`, the router sees an ordinary GET, the server validates the handshake and hands the parsed key, selected subprotocol, buffered frame bytes and deflate choice to `ws.acceptRequest`; cases 2241-2243, `docs/net-http.md`. |
| streaming | **present** | responses stream: `Response.streamWith`, `Writer` with chunked framing, assets stream in 64 KiB windows (`docs/web-assets.md:30`). Requests stream with `streaming: true`: `req.bodyStream` (`BodyStream.read/readAll/text/discard`) de-frames fixed-length and chunked bodies under the `limits.body` cap in `uploadChunk` pieces (`docs/net-http.md`, cases 2245-2248), and the std server can gzip buffered responses. No SSE helper. |
| body parsing | **present** | urlencoded `Request.form()` (`http.tdm:152`), `Request.json()` (`http.tdm:169`), query `Request.queryParam` with percent-decoding (`http.tdm:173`), byte/string conversion in `std/net/bytes`. Multipart is the gap. |
| error answers | **present** | `Server.handle` catches handler errors: `HttpError` keeps its status, anything else is a 500 (`http.tdm:783-785,841`). The App layer adds clean 404/405/500 pages with JSON negotiation (`std/web/app.tdm`). |
| application layer | **present** | `std/web/app`: an `App` owns routes and a middleware chain over `std/web/router`, error pages, static mounts, session and CSRF wiring, form/JSON/TOON body parsing, template rendering with layouts, redirects and cookie helpers (`docs/web-framework.md`; cases 2372-2376). |
| TLS and HTTP/2 | **partial** | the runtime has both on `http.listen`/`serveOnce` (`SPEC.md:531` `alpn`, `h2` `connect request read close` at `SPEC.md:533`, cases 158, 160, 153); the `std/net/http` server is HTTP/1.1 over a plain socket (`docs/net-http.md:112`). |

## In the order a framework cannot start without

1. **Routing** — every framework above the raw handler is a route table: a
   method and a path pattern to a handler. Nothing in `std/` does this yet.
   `std/web/router.tdm` now lands the first slice: literal and `:param` and
   trailing `*wildcard` patterns, method dispatch with `HEAD` fallback, a `405`
   with `Allow`, `OPTIONS` 204, a custom not-found handler, and middleware
   layers `(req, next)`. Case 2240 exercises it and runs it on the real server.
2. **Middleware** — closed with routing above, because a router without a place
   to run session loading, logging and CSRF checks around the handler is only
   half a frame.
3. **Multipart** — every browser form with a file input is
   `multipart/form-data`; today `uploads.put` answers 415. Next unit on the list.
4. **Templating** — closed by `std/web/template` and its spec
   (`docs/web-template.md`): a module over strings rather than a compiler
   feature, escaping on by default with an explicit raw escape, paths into a
   Map or object context, loops and conditionals, compile-time includes and
   layouts, and a `Template` parsed once and rendered many times. Cases
   2260-2264 pin the behaviour and the diagnostics. `md.toHtml` is not it.
5. **WebSocket upgrade on the HTTP server** — landed: `std/net/http`'s
   `upgradeWebSocket` with the runtime's `ws.acceptRequest`, subprotocol
   selection, handshake refusals, buffered-frame handoff and router dispatch
   (cases 2241-2243, `docs/net-http.md`).
6. **Request streaming** — landed: `std/net/http` hands the body to the
   handler as a bounded `BodyStream` (`streaming: true`) with fixed-length and
   chunked framing, plus optional response gzip (cases 2245-2248,
   `docs/net-http.md`).
7. **Application layer** — landed in `std/web/app.tdm` and documented in
   `docs/web-framework.md`: an `App` with routes and middleware, clean error
   pages, static mounts, session/CSRF wiring, form/JSON/TOON bodies, templates
   with layouts, redirects and cookies, plus the `examples/web-app` demo.
   Cases 2372-2376. A dev server with reload, a scaffold/loki template and a
   full blog/todo example are the follow-up units over this layer.

## Estimates for the rest

| unit | what it changes | size |
| --- | --- | --- |
| multipart parser | new `std/web/multipart.tdm` over `f64[]` bytes: boundary scan, part headers, name/filename, per-part and total limits, nested/traversed filenames refused; one wiring function for `uploads.put` to store file parts; two cases (text fields + file part; refusal shapes) and a doc page | one focused PR, ~300 lines + 2 cases |
| template story | landed: spec in `docs/web-template.md`, the engine in `std/web/template`, and cases 2260-2267 (smoke, escaping, loops, partials/layouts, malformed-tag errors, filter pipelines and the escape-context matrix) | shipped |
| WebSocket upgrade in `std/net/http` | landed: `ws.acceptRequest` completes a handshake from an already-read request, the std loop's upgrade branch and three cases over a socket (2241-2243) | done |
| request body streaming | landed: `BodyStream` in `std/net/http` for fixed-length and chunked bodies under the existing body cap, unread-body close, and a `gzip` response option; cases 2245-2248 | done |
| TLS/HTTP/2 on the std server | runtime listener with certificate and h2, `Server` options and an ALPN branch; tests with the existing test certificate | one PR, C + std |
| gzip handler output | optional in std server; assets already compress what they serve | small |
| framework follow-ups | dev server with reload; scaffold command or loki package template; a full blog or todo example with forms and a database, with tests | three PRs over `std/web/app` |

No framework needs all of this to start: routing + middleware + sessions +
assets + urlencoded forms + JSON is usable for a small site today, and
multipart is the next thing a form with a file input will hit.
