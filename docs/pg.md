# pg — PostgreSQL over its own wire protocol

`lib/sql/pg.tdm` is the second driver behind [`sql`](sql.md). It speaks
protocol 3.0 directly on a TCP socket in tandem — no libpq, no C binding — and
implements the same `Connection`/`Statement` interface as
[`bsqlite`](sqlite.md). A program that holds a `sql.Connection` does not know
which one it has.

```tandem
import * as pg from "../lib/sql/pg.tdm";

const db = pg.connect({
  host: "127.0.0.1", port: 5432, user: "app", password: "…", database: "app",
});
db.exec("CREATE TABLE IF NOT EXISTS users(id SERIAL PRIMARY KEY, name TEXT)", []);
db.exec("INSERT INTO users(name) VALUES($1)", ["Ada"]);

const rows = db.query("SELECT id, name FROM users WHERE id > $1", [0]);
for (let i = 0; i < rows.length; i++) println(rows[i][0], rows[i][1]);
db.close();
```

## What the driver speaks

| part of the protocol | what it does here |
| --- | --- |
| Startup | protocol 3.0 with `user`, `database`, `application_name`, `client_encoding=UTF8` |
| Authentication | trust (0), cleartext (3), MD5 (5), **SCRAM-SHA-256** (10/11/12) with the server signature verified |
| Simple query (`Q`) | `exec` for statements with no parameters, `LISTEN`/`NOTIFY`, `COPY` |
| Extended query | `Parse`/`Describe` for a statement's parameters and columns, `Bind`, `Execute`, `Sync`, with `Close` on `finalize` |
| Parameters | positionally bound in **text** format — the server parses them exactly as it parses a literal, so a quote in a value is a byte in a value and there is no type-inference guess to get wrong |
| Results | **binary** for every oid this file can decode, per column (`Bind`'s result format codes), and **text** for any other type; `binary: false` forces text for all |
| Notices and parameters | `NoticeResponse` and `ParameterStatus` are collected as they arrive: `db.notices()` and `db.parameter("server_version")` |
| Errors | `SqlError` with SQLSTATE in both `code` and `sqlState`, the server's message, the refused statement in `query`, and `fatal` for `FATAL`/`PANIC` |

### Types decoded in binary

`bool`, `int2`, `int4`, `int8`, `oid`, `float4`, `float8`, `numeric`, `text`,
`varchar`, `bpchar`, `name`, `char`, `bytea`, `date`, `time`, `timestamp`,
`timestamptz`, `uuid`, `json`, `jsonb`.

A value's tandem type is the one `sql.SqlValue` allows: a `timestamp` /
`timestamptz` is epoch milliseconds (a number), a `date` is midnight UTC in
milliseconds, a `time` is milliseconds past midnight, a `numeric` is a number
(beyond 2^53 it is the double's approximation — read it as `text` when the
exact digits matter), a `bytea` is the 0..255 array, a `uuid` is its hyphenated
hex, `json`/`jsonb` is the text. A type this file has never heard of is asked
for as text and read as its text, so an extension type still arrives.

### Rows stream

`Execute` asks for at most `chunk` rows per round trip (1000 by default, an
option on `connect`). `step` requests the next chunk only when the current one
has been consumed, so a table larger than memory is a loop over `step`, and
`all(maxRows)` bounds what it collects:

```tandem
const st = db.prepare("SELECT id, balance FROM wallets WHERE owner = $1");
st.bind([owner]);
while (st.step()) println(st.int(0), st.text(1));
st.finalize();
```

## Transactions and isolation

`begin()`, `commit()`, `rollback()`, `inTransaction()`, and `transaction(body)`
(the body runs in a transaction; a throw rolls it back and re-raises).
`beginWith` takes the isolation level and read-only/deferrable:

```tandem
db.beginWith({ isolation: "serializable", readOnly: true });
const n = db.query("SELECT count(*) FROM wallets", []);
db.rollback();
```

A connection whose session is in a failed transaction reports
`inTransaction() === true` and its next statement fails with `25P02`, which is
the server's rule, not this driver's.

## COPY

`copyIn(sql)` answers a handle with `write(text)` (one or more rows in COPY's
text format), `end()` (returns the rows the server reports) and `fail(message)`;
`copyOut(sql)` answers a handle with `read()` (one line at a time), `rest()`
and `close()`. A million rows is a million `write` calls and no memory.

```tandem
const copy = db.copyIn("copy bulk FROM stdin");
for (let i = 0; i < 1000000; i++) copy.write(String(i) + "\n");
assert(copy.end() === 1000000);
```

## LISTEN / NOTIFY

`listen(channel)`, `unlisten(channel)`, `notify(channel, payload)`,
`notifications()` (what has arrived, drained) and `awaitNotifications(ms)` —
which waits up to `ms` on the socket and returns the notifications that
arrived, so a quiet channel is an empty list and a dropped server is still an
error.

## Pooling

`PgPool(options, max)` keeps up to `max` connections and checks each one before
it is handed out: a closed socket is discarded, a transaction a previous user
left open is rolled back, and `select 1` must answer. `withConnection(body)`
borrows one, runs the body, and returns it — or discards it when the body threw.

```tandem
const pool = new pg.PgPool(options, 8);
pool.withConnection((db: pg.PgConnection) => {
  db.exec("INSERT INTO hits(v) VALUES($1)", [1]);
});
```

## A dropped server is an error

Every read is bounded: `timeout` milliseconds on the socket (30 s by default)
and an empty read is `SqlError` with SQLSTATE `08006` and `fatal`. Nothing in
this file waits on a socket without a bound, and a connection that has failed
that way refuses every later call with `08003` instead of reaching for the dead
descriptor. `tests/live/pg.sh` proves it by killing the container while a query
is waiting on `pg_sleep(30)`.

## Testing

`./tests/live/pg.sh` starts `postgres:16` in Docker (its default
`scram-sha-256` auth), runs `tests/live/pg.tdm`'s `main` stage — a quote in a
value, NULL, an empty `bytea`, a 1 MB `bytea` both ways, `numeric` and
`timestamptz` in binary, a rolled-back transaction, a serializable read-only
transaction, a 2500-row stream, a million-row COPY in and out, LISTEN/NOTIFY
across two connections, and the pool's health check — then kills the server
under a waiting query and checks that the driver answers with a fatal
`SqlError`. It is not part of `make test`: it needs Docker, which the CI case
suite does not provide.
