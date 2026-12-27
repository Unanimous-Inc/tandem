# sql — one interface, several drivers

`lib/sql/sql.tdm` is the shape a program talks to a database through. The
drivers — [`bsqlite`](sqlite.md) for the system SQLite, [`pg`](pg.md) for
PostgreSQL, `redis` for its own protocol, and whatever is written next —
implement it, and a function that takes a `Connection` does not know which one
it holds. The [`db`](db-api.md) layer builds a Tandem-native table handle on
top of this interface, emitting the SQL text for you.

```tandem
import * as sql from "../lib/sql/sql.tdm";
import { open } from "../lib/sql/bsqlite.tdm";

const db: sql.Connection = open("app.db");
db.exec("CREATE TABLE IF NOT EXISTS users(id INTEGER PRIMARY KEY, name TEXT)", []);

const insert = db.prepare("INSERT INTO users(name) VALUES(?)");
insert.bind(["Ada"]);
insert.step();
insert.finalize();

db.transaction(() => {
  const read = db.prepare("SELECT id, name FROM users WHERE id > ?");
  read.bind([0]);
  while (read.step()) println(read.int(0), read.text(1));
  read.finalize();
});
db.close();
```

## The three rules the interface exists to keep

**A value is bound, never pasted.** Parameters are an array, one entry per
placeholder. `bindValue` is the only door a value goes through, and it refuses
anything that is not a scalar or an array of bytes, naming the position that
was wrong. There is no call anywhere in this module that takes a string of SQL
with values already inside it, so a quote in a value is a byte in a value:
`"it's"` binds, and `little bobby tables` is a row.

**Rows stream.** `step` advances one row and every other read describes the row
it last moved to. `all(maxRows)` and `each(body)` are built on `step`, and
`maxRows` bounds `all`, so a result set bigger than memory is a loop rather
than an allocation.

**A refusal carries its code.** A `SqlError` holds the driver's own code
(`SQLITE_CONSTRAINT_UNIQUE`, PostgreSQL's `23505`), the SQLSTATE when the
server has one, the driver's name, the statement that was refused, and whether
the connection is still usable.

## The surface

| door | answers |
| --- | --- |
| `conn.driver()` | the driver's own name |
| `conn.prepare(sql)` | a `Statement` |
| `conn.exec(sql, params)` | rows touched by a statement that answers none worth reading |
| `conn.query(sql, params)` | every row, built on prepare/bind/step |
| `conn.begin()` / `commit()` / `rollback()` | transactions, by name |
| `conn.transaction(body)` | begin, body, commit — or rollback and the error re-raised |
| `conn.inTransaction()` | whether a transaction is open |
| `conn.close()` / `isClosed()` | the connection's life |
| `stmt.columns()` | the column names and the driver's type names |
| `stmt.bind(values)` | the whole parameter list, in order |
| `stmt.step()` | `true` while there is a row |
| `stmt.reset()` | back to the start, for the same bindings |
| `stmt.int/float/text/blob/isNull/value(i)` | a typed read of the current row |
| `stmt.row()` / `rowObject()` | the row by position, or by column name |
| `stmt.all(maxRows)` / `each(body)` | the remaining rows, collected or streamed |
| `stmt.finalize()` | release the statement |

A typed read refuses a value of the wrong kind rather than converting it:
`text(0)` on an integer column is a `SqlError` that names the column, not a
string nobody expected. `value(i)` is the untyped read, and it answers exactly
one of `number`, `string`, `boolean`, `null` or `number[]` (a blob's bytes).

`params` on `exec` and `query` is always an array; a statement with no
placeholders takes an empty one. A driver's implementation gives it a default,
so `db.exec("BEGIN", [])` and a driver called directly with one argument are
both fine.

## Keywords are upper case

A SQL keyword is written in upper case in every statement Tandem sends, through
a driver or through the `sqlite.*` doors. A lower-case or mixed-case keyword is
refused before the engine parses the text, and the sentence names the spelling
to write:

    select name from users
    SqlError: KEYWORD_CASE SQL keywords are upper case: write 'select' as 'SELECT'

A string literal, a quoted identifier and a comment are free text, so the
words inside them keep whatever case they need. `SELECT` runs, `select` does
not; `SELECT 'select'` runs.

## Statement caching

`StatementCache` is the core's, not a driver's: preparing is the expensive half
of a query in both engines, so a program that runs one statement in a loop
should prepare once, and a program that runs many shapes should not keep every
one of them for ever.

```tandem
const cache = new sql.StatementCache((text: string) => db.prepare(text), 32);
const stmt = cache.take("SELECT name FROM users WHERE id = ?");
stmt.bind([7]);
while (stmt.step()) println(stmt.text(0));
```

The cache holds the most recently used `limit` statements and finalizes the
least recently used when it is full, so it is bounded by construction.
`take` re-binds on every use: a cached statement is a plan, not a row. `size`,
`prepared` and `reused` answer what it is doing, `drop(sql)` closes one, and
`clear()` closes all of them — which is what a connection does before it
closes itself, because a statement that outlives its connection is a handle to
freed memory.

## Writing a driver

A driver exports a class implementing `Connection` and one implementing
`Statement`, and `open(...)`/`connect(...)` functions that build them. Two
helpers are here so drivers agree:

- `bindValues(values)` — the whole list, `undefined` folded to `null`, each
  value checked once at `bind` rather than per value at the wire.
- `runTransaction(conn, body)` — the begin/commit/rollback sequence, so
  `conn.transaction(body)` is one line in every driver.

`placeholders(n)` and `numberedPlaceholders(first, n)` are the two spellings
of a parameter list in the SQL text, for a driver that builds a statement's
text from a count.
