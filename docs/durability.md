# Durability and crash recovery

SQLite is transactional and crash-safe by default with a rollback journal.
Tandem's `bsqlite` driver adds an explicit durable mode on top: write-ahead
logging (WAL) with `synchronous = FULL`, applied at open and verified against
SQLite's own answer, plus checkpoints and an integrity check so a program can
prove its database is consistent after a crash.

## Opening a durable connection

```tandem
import * as bsqlite from "../lib/sql/bsqlite.tdm";
import * as db from "../lib/db/db.tdm";

const conn = bsqlite.open("app.db", { durable: true });
const jobs = db.table(conn, "jobs");

conn.transaction(() => {
  jobs.create({ name: "import", state: "done" });
});
```

`durable: true` refuses `:memory:` and read-only opens, then sets:

- `journal_mode = WAL` — commits append to the write-ahead log, which SQLite
  replays on the next open after a crash;
- `synchronous = FULL` — a returning `COMMIT` has been written through to the
  log and flushed before it answers.

The open fails if SQLite does not answer `wal` for the requested journal mode,
so a filesystem that cannot provide WAL does not silently leave a caller
believing they have a crash-safe connection. The plan is validated before the
handle opens; a refused option never leaks a handle.

Explicit options override the preset:

| option | values | meaning |
| --- | --- | --- |
| `durable` | `true` / `false` | WAL + `synchronous=FULL` preset |
| `journalMode` | `delete`, `truncate`, `persist`, `memory`, `wal`, `off` | SQLite journal mode |
| `synchronous` | `off`, `normal`, `full`, `extra` | SQLite synchronous level |
| `busyTimeout` | whole milliseconds, zero or more | lock wait (the runtime default is 5000) |

```tandem
const conn = bsqlite.open("app.db", {
  durable: true,
  synchronous: "normal",
  busyTimeout: 2500,
});
```

## Reading back and checkpointing

```tandem
const conn = bsqlite.open("app.db", { durable: true });
conn.journalMode();      // "wal"
conn.synchronous();      // "full"
conn.integrityCheck();   // "ok", or the first problem SQLite reports
const cp = conn.checkpoint("truncate");
// cp = { busy: 0, log: 12, checkpointed: 12 }
```

`journalMode()` asks SQLite what it actually applied (lower case);
`synchronous()` answers the option spelling. `checkpoint(mode)` runs
`PRAGMA wal_checkpoint` with `passive` (default), `full`, `restart` or
`truncate` and returns SQLite's `busy`, `log` and `checkpointed` counts.
`truncate` resets the log to empty after copying it into the database file.
`integrityCheck()` runs `PRAGMA integrity_check` and returns its first row.

A checkpoint is not required for durability: it bounds the WAL's size and
moves its frames into the database file. The last connection to close a WAL
database normally checkpoints on its own.

## Crash recovery semantics

A committed transaction is all-or-nothing after a process is killed:

- every transaction that answered `COMMIT` before the kill is present on the
  next open;
- a transaction that was open when the process died is rolled back in full by
  SQLite's log recovery, so no partial row group is ever visible;
- the reopened database passes `integrityCheck()`.

The recovery test (`tests/cases/2356-db-durability-recovers-after-kill-mid-write.tdm`)
spawns a writer process that commits batches of rows through the `db` table
handle, signals from inside an open batch transaction, and is killed with
`SIGKILL`. The parent then reopens the database and asserts that SQLite
recovers the WAL, `integrity_check` is `ok`, the committed seed rows are
present, and every surviving batch has exactly its full row count — no partial
batch.

## What durable does not mean

- It is a local SQLite durability story; PostgreSQL durability is the server's.
- It does not wrap the `db` table calls in a transaction. Use
  `conn.transaction(body)` around the calls that must commit together, exactly
  as with raw statements.
- `durable` is a connection setting, not a promise that every filesystem lies
  honestly about flushing to stable storage.
