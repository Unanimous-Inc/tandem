# Sessions (`std/web/session`)

Who a request belongs to — in a signed cookie or on the server behind an id —
with session-fixation defence, an idle and an absolute timeout, and the CSRF
token a form needs.

```tandem
import * as session from "../../std/web/session.tdm";

const store = new session.SqliteStore("sessions.db");            // or MemoryStore / FileStore
const sessions = session.Sessions.fromEnv("SESSIONS_KEY", { mode: "server" }, store);

// per request
const s = session.open(sessions, req);          // loads or creates
s.set("user", "42");
session.commit(sessions, s, res);               // stores it and sets the cookie
```

## Two modes

| mode | the cookie carries | needs a store | for |
| --- | --- | --- | --- |
| `cookie` (default) | the session itself, HMAC-SHA256 signed | no | ids, roles, flash — small data that travels on every request |
| `server` | a 32-byte random id and its MAC | yes | anything bigger; the cookie carries no data |

The MAC is over the whole cookie value, so a client cannot forge a payload
(`cookie` mode) or ask the server to load an id it never issued (`server` mode).

## The key

`Sessions.fromEnv("SESSIONS_KEY")` reads **64 hex characters (32 bytes) or more**
and refuses anything shorter or missing. `Sessions.ephemeral()` generates a key
that dies with the process — development only, and named so.

## Stores

The `Store` interface is `load`, `save`, `destroy` and `reap`:

| store | survives restart | notes |
| --- | --- | --- |
| `MemoryStore` | no | development; `reap(now)` drops expired records |
| `FileStore(dir)` | yes | one JSON file per session, written through a temp file and a rename |
| `SqliteStore(path)` | yes | one row per session; `reap(now)` is one `DELETE` |
| `redis`, `pg` | — | implement the same four methods when those packages land; nothing above the interface changes |

A record is the session's own fields: `id`, `data` (string to string), `createdAt`,
`lastSeenAt`, `idleExpiresAt`, `absoluteExpiresAt`, `csrfToken`.

## Timeouts

| clock | default | what happens |
| --- | --- | --- |
| idle | 2 h | a session not used within its window is destroyed on the next load and a new one is issued |
| absolute | 7 d | a session dies 7 days after it was created however often it is used |
| renewal | 15 min | a server-mode record is written again only after this much of the idle window has passed, so a page of assets does not write one row per request |

An expired record is `destroy()`ed, not returned.

## Fixation and rotation

`session.rotate(sessions, s)` gives the session a new id, keeps its data and its
CSRF token, and destroys the old record. Call it whenever privilege changes —
after a login — and the renewal path does it on its own. An id that existed
before the person proved who they were is not an id they keep. In cookie mode
the payload is re-signed with the new id.

## Cookies

`CookieOptions` defaults to `HttpOnly`, `Secure`, `SameSite=Lax`, `Path=/`, and
no `Domain`; when the cookie is host-only and secure the name is prefixed
`__Host-`, which is the browser's own guarantee that a subdomain cannot set it.
`session.destroy(sessions, s, res)` expires it (`Max-Age=0`).

## CSRF

| call | does |
| --- | --- |
| `csrfToken(s)` | the session's random token (32 bytes), minted on first use |
| `csrfFromRequest(sessions, req)` | the token from the `x-csrf-token` header or the `_csrf` form field |
| `verifyCsrf(s, token)` | constant-time comparison |
| `requireCsrf(sessions, s, req)` | throws `HttpError(403)` when it does not match |

The token is kept in the session and survives rotation, so a form already on
screen when the person logs in still submits.

## Limits

- **The runtime has no Redis or Postgres door yet.** `std/sql` is landing them;
  this module's `Store` is the interface they implement. The restart proof today
  is `SqliteStore` and `FileStore`, both of which a restarted process reads back.
- **No cookie encryption.** A signed cookie is readable by the client; if the
  data must not be seen, use `server` mode.
- **No concurrent-refresh coordination.** Two rotations of the same id race, and
  the last one wins.
