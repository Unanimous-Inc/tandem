# The application layer (`std/web/app`)

`std/web/app` is the framework layer above the pieces the web stack already
ships: `std/web/router` matches patterns, `std/web/session` keeps a session and
its CSRF token, `std/web/template` renders HTML, `std/web/assets` serves files
and `std/net/http` speaks HTTP/1.1. An `App` owns one router, one template
registry, a middleware chain, optional sessions, static mounts and error pages,
so a server is a list of routes and a `createServer` call rather than plumbing.

```tandem
import * as http from "../../std/net/http.tdm";
import * as appkit from "../../std/web/app.tdm";

const app = new appkit.App({
  name: "notes",
  views: "views",
  layout: "layout",
  staticPrefix: "/static",
  staticRoot: "public",
});

app.use((ctx, next) => {
  const started = Date.now();
  const answer = next();
  return answer;
});

app.get("/", (req, ctx) => {
  const data = new Map();
  data.set("title", "Notes");
  return ctx.render("home", data);
});

app.post("/notes", (req, ctx) => {
  const form = ctx.form();
  if ((form.get("text") ?? "").length === 0) {
    throw new http.HttpError(422, "a note needs text");
  }
  return ctx.redirect("/", 303);
});

const server = app.createServer({ port: 8080 });
server.start();
```

## Creating a project

`tandem new webapp <dir>` writes a working project on this layer: an `app.tdm`
with a rendered home page, a `/health` JSON route and a `/static` mount, plus
`views/layout.html`, `views/home.html`, `public/style.css` and a README. The
generated import points at the `std/web/app.tdm` of the checkout the command
found by walking up from the working directory or the compiler binary; pass
`--std <dir>` when the `std` tree is elsewhere. The command refuses a target
that already holds files and lists every file it wrote. From the new project:

```sh
tandem run app.tdm
# webapp listening on http://127.0.0.1:3000/
```

## Options

`new App(options?)` reads each option by its kind; unknown keys are ignored:

| option | default | meaning |
| --- | --- | --- |
| `name` | `"app"` | carried in `config.name` for a custom error view or log |
| `debug` | `false` | when true a thrown non-`HttpError` shows its message on the 500 page |
| `views` | `""` | directory of `.html` files loaded as views by file stem |
| `layout` | `""` | template name rendered around every `ctx.render` unless the call overrides it |
| `errorView` | `""` | template name used for 404/405/500 pages instead of the built-in HTML |
| `csrf` | `true` | verify the session's CSRF token on unsafe methods (active only with sessions) |
| `staticPrefix` | `"/static"` | prefix for the mount created from `staticRoot` |
| `staticRoot` | `""` | directory mounted on construction when non-empty |
| `sessions` | none | a `session.Sessions` instance, or `{ config, key, store }` to construct one |

A missing views directory is a construction error naming the directory; a
duplicate static prefix is refused when the mount is added. `sessions` of any
other shape is refused with the sentence that names what to pass.

## Handling a request

`app.handle(req)` (and the `app.handler()` closure handed to `http.create`)
runs one request through this order:

1. **Static mounts.** A GET/HEAD whose path is under a mount's prefix is
   answered by `assets.Assets` with the prefix stripped; sessions, CSRF and
   middleware do not run, and the request path is restored afterwards. The bare
   prefix (`/static`) redirects `301` to `/static/`.
2. **Session.** When sessions are configured, `session.open` loads or creates
   the session and it is available as `ctx.session` in every layer and handler.
3. **Middleware.** Layers run in registration order with the first outermost:
   `(ctx, next) => answer`. `next()` runs the rest of the chain and answers
   what the route (or the 404/405) answered; a layer may inspect it, replace
   it, or answer without calling `next()`.
4. **Dispatch.** The router resolves the method and path. A matching route's
   handler is called; `HEAD` falls back to `GET`; `OPTIONS` on a path that has
   routes answers `204` with `Allow`; a path under other methods is a `405`;
   no path is a `404` (through `notFound` when set).
5. **CSRF.** On a route for `POST`, `PUT`, `PATCH` or `DELETE` with `csrf` on
   and sessions configured, the token must match the session's (form field or
   `x-csrf-token` header); a missing or wrong token throws a `403`.
6. **Answer.** `http.toResponse` normalizes the answer, queued cookies are
   appended, and a dirty session is committed (or destroyed after `logout`).

Route handlers are `(req, ctx) => answer`; the answer may be a `Response`, a
string, `null`/`undefined`, or `{ status, headers, body }`, promise included.
`ctx` carries `req`, `method`, `path`, `params` (the router's `Map`), `route`,
`session` (or `null`) and the helpers below.

## Middleware and routing

`app.use(layer)`, `app.get/post/put/patch/delete/head/options(pattern, handler)`
and `app.add(method, pattern, handler)` follow `std/web/router` exactly:
`:name` captures one segment, a trailing `*name` captures the rest, captured
text is percent-decoded once, patterns are validated at registration and a
duplicate method and pattern is refused. `app.router` is the underlying
`Router` and `app.router.resolve(method, path)` exposes the match without
answering when a layer wants to inspect it.

A handler that throws an `http.HttpError` keeps its status and message; any
other thrown value is a `500` whose message is hidden unless `debug` is on.

## Middleware helpers (`std/web/middleware`)

`std/web/middleware` is the composable layer between the App and its routes.
Layers are `(ctx, next) => answer`; the first layer registered with `app.use`
is outermost. Before-code runs in registration order, after-code runs in
reverse order as the answers unwind.

| helper | what it does |
| --- | --- |
| `chain(layers, final?)` | compose an array of layers into one middleware; the first is outermost and `final(ctx)` is the tail after the last `next()` |
| `before(hook)` | run `await hook(ctx)` before `next()`, then return the downstream answer |
| `after(hook)` | await `next()`, convert the answer with `http.toResponse`, run `await hook(ctx, res)`, and return the response |
| `requestLogger({ sink? })` | time each request and emit `{ method, path, status, ms }` after the answer is known; the default sink is `log.info("request", entry)`, and a custom `sink(entry)` replaces it. A thrown error is logged with its status (`HttpError.status` or 500) and rethrown to the App's error page |
| `cors({ origins, methods?, headers?, maxAge?, credentials?, expose? })` | require an `origins` allowlist (`*` is allowed). For an allowed Origin, a simple request gets `Access-Control-Allow-Origin` (the origin, or `*` for a wildcard without credentials), `Vary: Origin` when echoing, optional `Access-Control-Allow-Credentials: true` and `Access-Control-Expose-Headers`. A preflight (`OPTIONS` with `Access-Control-Request-Method`) answers `204` with the allow-headers/methods/max-age; a disallowed preflight is a JSON `403` and a disallowed simple request passes through with no CORS headers |
| `bodyLimit(maxBytes)` | refuse a request whose declared `Content-Length` or buffered body is larger than `maxBytes` with `413` and the JSON document `{ error: "payload too large", status: 413, limit: maxBytes }` before the route runs. A body exactly at the limit is allowed; streaming bodies are still bounded by the server's own limit |

The project written by `tandem new webapp` wires the three layers in this
order: `requestLogger()`, `cors({ origins: [...] })`, then
`bodyLimit(64 * 1024)`. With that order a request refused by the body limit is
logged by the outer logger and still carries the CORS headers set by the
middle layer.

```tandem
import * as middleware from "../../std/web/middleware.tdm";

app.use(middleware.requestLogger());
app.use(middleware.cors({ origins: ["https://app.example"] }));
app.use(middleware.bodyLimit(64 * 1024));
```

## Context helpers

| call | answer |
| --- | --- |
| `ctx.form()` | the urlencoded body as a `Map`; wrong type is a 415 |
| `ctx.json()` | `JSON.parse` of the body (`application/json` or `*+json`); malformed is a 400 naming the parse failure |
| `ctx.toon()` | `TOON.parse` of the body (`application/toon` or `text/toon`); malformed is a 400 naming the codec's complaint |
| `ctx.body()` | the parser chosen by `Content-Type`; anything else is a 415 naming all three types |
| `ctx.render(name, data?, layout?, status?)` | an HTML `Response` from the named template, see below |
| `ctx.redirect(location, status?)` | a redirect `Response` (302 by default) |
| `ctx.cookie(name, value, options?)` | queues a `Set-Cookie` on this response |
| `ctx.clearCookie(name, options?)` | queues an expiring `Set-Cookie` (`Max-Age=0`) |
| `ctx.html(markup, status?)`, `ctx.text(text, status?)`, `ctx.jsonResponse(value, status?)` | typed responses |
| `ctx.csrfToken()` | the session's CSRF token, or `""` without a session |
| `ctx.logout()` | destroys/expires the session when the response is committed |

The module also exports `setCookie(res, name, value, options?)`,
`clearCookie(res, name, options?)`, `redirect(location, status?)`,
`errorPageHtml(status, message, allow?)` and `mediaType(req)` for code that
builds a `Response` directly. Cookie options follow `session.CookieOptions`
(`path` `/`, `secure` true, `httpOnly` true, `sameSite` `"Lax"`, `maxAge` -1);
pass `{ secure: false }` for a plain-HTTP development server.

## Templates and layouts

`app.view(name, source)` registers a template and `app.views(dir)` loads every
`.html` file in a directory by its stem (`views/home.html` is `"home"`). The
registry is `std/web/template`'s `Templates`, so `{% extends %}`/`{% block %}`
works as documented in [`docs/web-template.md`](web-template.md).

`ctx.render(name, data)` builds a `Map` context from the request (`csrf`,
`path`, `method`) plus the keys of `data` (a `Map` or plain object), renders
the view and, when a layout is in effect, renders the layout with the page
attached as the raw `content` value (`{{{ content }}}`). The layout comes from
the `layout` option; pass the third argument to override it for one call
(`""` renders the page alone). Escaping is the template engine's: `{{ ... }}`
escapes, and `{{{ ... }}}` is the explicit raw form.

## Error pages

A 404, 405, 500, thrown status (`HttpError`) or failed parse produces a clean
HTML page: `<!doctype html>`, the escaped status line and message, and for a
405 the `Allow` header plus an `Allowed: …` line. A client whose `Accept`
names `application/json` without `text/html` gets JSON instead:
`{ "error": message, "status": status }`, plus `"allow"` on a 405. A 500 from
anything other than an `HttpError` says `internal server error` unless `debug`
is on, so an exception's message never leaks by default.

Two hooks replace the defaults:

- `app.notFound((req, ctx) => answer)` for a missing path;
- `app.onError((ctx, status, message, allow) => answer)` for every error page.
  A custom error handler that throws falls back to the built-in page, so a
  broken error view cannot hide the original failure.

With `errorView` set, the named template is rendered with `status`, `title`
(`http.statusText`), `message`, `allow` and `path`.

## Sessions and CSRF

Pass `sessions: new session.Sessions(...)` or `sessions: { config, key, store }`.
Every non-static request then has `ctx.session`; a fresh session is created
when no cookie is present, and a session the handler changed is committed as
the response leaves (cookie mode signs the payload; server mode writes the
store row and sends the id). A loaded session that is only read does not
rewrite its cookie. When the session asks for rotation (`needsRotation`), the
app rotates it before committing.

With `csrf: true` (the default) and sessions configured, an unsafe method must
carry the session's token in `x-csrf-token` or the configured form field
(`_csrf` by default). `ctx.render` puts the token in the context as `csrf` for
a hidden form field. A multipart body is not read by `session.csrfFromRequest`;
send those requests with the header. `GET`/`HEAD`/`OPTIONS` skip the check.
`ctx.logout()` destroys the server-side record and expires the cookie.

## Static mounts

`app.static(prefix, rootOrOptions)` creates an `assets.Assets` over a directory
at a normalized prefix (leading slash, no trailing slash). The options object
is `assets.Options` (`root`, `index`, `maxAge`, `cacheControl`, …). The longest
matching prefix wins; a second mount on the same prefix is refused. Mounts are
answered before sessions and middleware, and a missing file is the assets
module's plain 404 (`not found`, `Cache-Control: no-cache`).

## Limits

- One process, one server; `tandem web dev` ([`docs/web-dev.md`](web-dev.md)) is
  the development server with live reload, and `tandem new webapp <dir>` writes
  a starting project over this layer.
- Multipart forms are parsed by `req.multipart()`/`std/net/http`; `ctx` reads
  urlencoded, JSON and TOON bodies, and `ctx.body()` refuses the rest with 415.
- The default session layer opens a session on every non-static request when
  sessions are configured (a fresh session is committed so the browser gets a
  cookie even if the handler never touched it).
- `app.views(dir)` is one directory deep; subdirectories are not walked.
- Static answers skip middleware, so a global logging layer does not see asset
  requests; put request logging inside the route table or an outer server.
- Error JSON is selected by `Accept`; a route that wants JSON errors regardless
  can override `onError`.
- `bodyLimit` checks the declared length and any buffered body; a streaming
  request body is bounded by the server's `limits.body`, not by this layer.

## Tests

| case | what it pins |
| --- | --- |
| `tests/cases/2372-app-routes-middleware-and-error-pages.tdm` | routes and `ctx`, middleware order, HEAD/OPTIONS/405/404, HTML and JSON errors, hidden 500 detail, `debug`, custom `notFound`/`onError`, live server |
| `tests/cases/2373-app-body-parsers-form-json-toon.tdm` | form decoding, JSON and `+json`, TOON, malformed bodies as 400, wrong types as 415, `ctx.body()` dispatch |
| `tests/cases/2374-app-sessions-csrf-and-cookie-helpers.tdm` | session cookie round trip, stable CSRF token, header and form field, refusals, cookie helpers, logout, server-mode store destruction |
| `tests/cases/2375-app-templates-layouts-and-error-view.tdm` | escaped rendering, default/alternate/no layout, views directory and the error view |
| `tests/cases/2388-app-live-server-end-to-end.tdm` | views + layout + server sessions + CSRF form + 303 redirect + JSON route + static + 404 over a live socket |
| `tests/cases/2389-app-static-mounts.tdm` | static prefix serving, ETag/304, bare-prefix redirect, index, path restoration, duplicate refusal |
| `tests/cases/2378-router-resolve-match-table.tdm` | `Router.resolve` exact/HEAD/wildcard/405 table without running layers or handlers |
| `tests/cases/2580-notes-example-end-to-end-form-post.tdm` | the `examples/web/notes` app over a live socket: CSRF form post, db-layer list/detail, JSON API, static mount, delete and 404 |
| `tests/cases/2581-notes-example-refusals-and-ordering.tdm` | the notes example's 422/403 refusals, JSON 404s, oldest-first API order and delete behaviour |
| `tests/cases/2582-middleware-request-logger-status-and-duration.tdm` | request logger entries with method, path, status and duration over real requests, including 404 and a thrown 418 |
| `tests/cases/2583-middleware-cors-allowlist-and-preflight.tdm` | CORS allowlist: allowed simple and preflight headers, denied preflight 403 JSON, and wildcard origin |
| `tests/cases/2584-middleware-body-limit-json-413.tdm` | body limit: exact-size pass, over-limit JSON 413 before the route, no side effect |
| `tests/cases/2585-middleware-chain-order-and-integration.tdm` | before/after/chain order and logger -> cors -> bodyLimit stack over a real 413 and accepted request |

Two examples ship in the tree: [`examples/web-app/`](../examples/web-app/) is a
small guestbook and [`examples/web/notes/`](../examples/web/notes/) is the full
app with a `lib/db` table, sessions and CSRF, a create/delete flow and a JSON
API. The notes example boots on `127.0.0.1:3000` from the repository root:

```sh
bin/tandem run examples/web/notes/main.tdm
```
