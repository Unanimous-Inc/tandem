# Routing and middleware (`std/web/router`)

`std/net/http` hands every request to one handler. `std/web/router` is the
layer above it: path patterns with parameters and a tail wildcard, dispatch by
method, the `405` and its `Allow`, a not-found handler, and middleware that
wraps every request.

```tandem
import * as web from "../../std/net/http.tdm";
import * as routing from "../../std/web/router.tdm";

const app = new routing.Router();
app.use((req, next) => {
  const started = Date.now();
  const answer = next();
  return answer;
});
app.get("/", () => web.Response.html("<h1>home</h1>"));
app.get("/users/:id", (req, ctx) => "user " + ctx.params.get("id"));
app.get("/files/*rest", (req, ctx) => "file " + ctx.params.get("rest"));
app.post("/users", () => web.Response.status(201, "created"));

const server = web.create(app.handler(), { port: 8080 });
server.start();
```

## Patterns

A pattern starts with `/` and is read in segments:

| segment | matches |
| --- | --- |
| `users` | that literal segment, compared percent-decoded |
| `:name` | one non-empty segment, captured under `name` |
| `*name` | the rest of the path, including none, captured under `name`; must be last |

A captured value is percent-decoded once and a `%2F` stays inside its segment.
Captured segments are empty-safe: a trailing slash is its own empty segment, so
`/users/` and `/users` are different paths.

A pattern that does not start with `/`, mixes `:` or `*` into a literal, leaves a
parameter unnamed, or puts a wildcard before the last segment is refused when it
is registered. Registering the same method and pattern twice is refused too: a
second handler for the same route would be dead code, not an override.

## Methods

`get`, `post`, `put`, `patch`, `delete`, `head` and `options` register a route;
`add(method, pattern, handler)` is the same call under any method name.

Dispatch prefers an exact method match; `HEAD` falls back to the `GET` route.
When the path fits some routes but none for the request's method, the answer is
a `405` with `Allow` naming every method the path has (plus `HEAD` when it has
`GET`). `OPTIONS` on such a path is a `204` with no body and the same `Allow`.
A path no route matches answers through `notFound(handler)` or a plain 404.

## Resolving without answering

`router.resolve(method, path)` answers a `Match` with the selected `route` and
its `params`, or with `allowed` naming the methods the path does have when no
route answers that method. It runs no middleware and no handler: an outer
layer such as `std/web/app` uses it to add its own request context, sessions,
CSRF and error pages while sharing this module's matching rules. `method` is
compared upper-case and the `HEAD` fallback to `GET` applies as it does in
`handle`.

## Handlers and middleware

A route handler is `(req, ctx) => answer`. `ctx` carries:

- `params`: a `Map<string, string>` of captured segments
- `route`: the `Route` that matched
- `method` and `path`: what the request asked

The answer is anything `http.toResponse` accepts, promise included: a
`Response`, a string, a nullish value, or `{ status, headers, body }`.

Middleware is `(req, next) => answer`. `next()` runs the rest of the chain and
returns the route's answer, so a layer can return it as is, inspect it, or
answer itself and never call `next()`. `Router.use` layers run in registration
order with the first one outermost, and they also wrap the 404, 405 and
`OPTIONS` answers. A handler that throws reaches the server as it would without
the router: `HttpError` keeps its status, anything else is a 500.
