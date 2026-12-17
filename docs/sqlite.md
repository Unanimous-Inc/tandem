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
statement that only read, so `sqlite.exec(db, "select * from t")` answered a
stale count. The count lives in `sqlite.changes(db)`, which means exactly that
and nothing else. A program that read the count out of `exec` should read it
from `changes` instead; this is noted in the release notes for the version that
changed it.
