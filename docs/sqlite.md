# sqlite

The system SQLite behind handle numbers. A database and a prepared statement
are plain numbers, the way a socket is a descriptor, so a program can put them
in a variable, pass them to a function and compare them without a wrapper type.
The build links `libsqlite3` when the machine has it; when it does not, every
call answers one Error saying the build has no database, so a program that
cannot run says so at the call instead of failing to link.

`sqlite.available()` answers whether this build has it, and `sqlite.version()`
the library's version string.

| Door | Answers | Notes |
| --- | --- | --- |
| `sqlite.open(path)` | handle number | `":memory:"` for a private database |
| `sqlite.close(db)` | `undefined` | a closed handle refuses every other call |
| `sqlite.exec(db, sql)` | `undefined` | DDL and one-shot statements; throws on refusal |
| `sqlite.changes(db)` | number | rows the most recent write touched |
| `sqlite.lastInsertRowid(db)` | number | the row the last insert created |
| `sqlite.errmsg(db)` | string | the last refusal in sqlite's own words |
| `sqlite.openWith(path, options)` | handle number | `{ readOnly, create, uri, memory, nomutex, fullmutex }`, or a raw `sqlite3_open_v2` mask |
| `sqlite.columnCount(stmt)` | number | columns in the statement's row |
| `sqlite.columnName(stmt, i)` | string | the name the query gave column `i` |
| `sqlite.columnDeclType(stmt, i)` | string | the type the column was declared with, `""` for an expression |
| `sqlite.columnBlob(stmt, i)` | number[] | a blob's bytes as 0..255 values; refuses a column that is not a blob |
| `sqlite.bindCount(stmt)` | number | how many parameters the statement has, so a list can be checked at the call |
| `sqlite.reset(stmt)` | `undefined` | back to the first row with the same bindings |
| `sqlite.errorCode(db)` | number | the extended result code of the database's last refusal, `0` if none |
| `sqlite.errorName(db)` | string | its symbol, `SQLITE_CONSTRAINT_PRIMARYKEY` and friends |
| `sqlite.prepare(db, sql)` | statement number | for anything that runs more than once |
| `sqlite.bind(stmt, index, value)` | `undefined` | 1-based parameter index |
| `sqlite.step(stmt)` | boolean | `true` while a row is available |
| `sqlite.column(stmt, i)` | value | the row's column as a Tandem value, 0-based |
| `sqlite.columnType(stmt, i)` | string | `integer`, `float`, `text`, `blob`, `null` |
| `sqlite.finalize(stmt)` | `undefined` | releases the statement |

`columnType` names the storage class of the value in the row, not the column's
declared type: a column declared `INTEGER` still reports `text` when it holds
text.

## exec answers nothing

`sqlite.exec` returns `undefined`, as the reference does: node's
`DatabaseSync.exec` returns no results and better-sqlite3's `db.exec` returns
the database for chaining. Neither exposes a change count, and neither does
this door.

It used to answer `sqlite3_changes()`, which was wrong twice over: no reference
does that, and `sqlite3_changes` still describes the last write after a
statement that only read, so `sqlite.exec(db, "SELECT * FROM t")` answered a
stale count. The count lives in `sqlite.changes(db)`, which means exactly that
and nothing else. A program that read the count out of `exec` should read it
from `changes` instead; this is noted in the release notes for the version that
changed it.

## Blobs

A blob's bytes are an array, one number each from 0 to 255 — the shape
`net.recvBytes` already answers. `sqlite.bind` takes one as its value and
`sqlite.columnBlob` reads one back; the empty blob is the empty array, and a
megabyte is a megabyte of numbers. `sqlite.column` still answers a blob as a
string of its bytes, which is what it always did, and that string is not safe
to index as text: the array door is the one to use.

## Refusals carry their code

Every failing `exec`, `prepare`, `bind` and `step` records the extended result
code on the database. `sqlite.errorCode(db)` is the number (2067 for a unique
violation) and `sqlite.errorName(db)` its symbol; a successful call does not
clear it, which is `sqlite3_errcode`'s own rule. The extended symbols the
module knows are the constraint, busy, locked, readonly, ioerr and abort ones;
anything else answers its primary name (`SQLITE_ERROR`) while the number stays
exact, so nothing is guessed.

## The `bsqlite` driver

`lib/sql/bsqlite.tdm` is the same engine behind the [`sql`](sql.md) interface,
which is what most programs should use — a program that talks to this door
directly is reaching under the driver. The driver is where a SQLite result
becomes a `SqlError` (the extended symbol in `code`, the number behind it, the
refused statement in `query`, and `fatal` for the codes where the connection
itself is wrong: `SQLITE_CORRUPT`, `SQLITE_NOTADB`, `SQLITE_IOERR`,
`SQLITE_CANTOPEN`, `SQLITE_FULL`, `SQLITE_MISUSE`), where a statement is cached
by its text so `exec` and `query` prepare once, and where a transaction nests on
savepoints so a repository function called inside another one is the normal
shape of application code.

`open(path, options)` answers the concrete connection, so `changes()`,
`lastInsertRowid()`, `cached()` and `path()` stay reachable; a function that
takes a `sql.Connection` takes it too.

## Durability and crash recovery

`open(path, { durable: true })` asks for a crash-safe connection: journal mode
`wal` and `synchronous=FULL` on a writable database file. A commit that answers
has been written to the write-ahead log and flushed, so a process killed after
it reopens with the committed transaction present; a transaction that was open
at the kill is rolled back whole by SQLite's recovery. `durable` refuses
`:memory:`, a read-only open, unknown modes and a non-integer wait before the
handle opens; explicit `journalMode` and `synchronous` values override the
preset, and `busyTimeout` sets the lock wait in milliseconds.

The connection reads back what SQLite actually applied and can checkpoint and
check itself:

| door | answers |
| --- | --- |
| `conn.journalMode()` | the applied journal mode, lower case (`wal` after durable) |
| `conn.synchronous()` | `off`, `normal`, `full` or `extra` |
| `conn.checkpoint(mode?)` | `{ busy, log, checkpointed }` from `PRAGMA wal_checkpoint`; `mode` is `passive` (default), `full`, `restart` or `truncate` |
| `conn.integrityCheck()` | `ok`, or the first problem `PRAGMA integrity_check` reports |

See [docs/durability.md](durability.md) for the full recovery contract and the
kill-mid-write recovery test.
