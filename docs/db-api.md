# db — writing the query in Tandem

`lib/db/db.tdm` is a thin Tandem-native layer on top of [`sql`](sql.md).
[`bsqlite`](sqlite.md) and [`pg`](pg.md) are the two drivers behind `sql`; the
`db` layer turns a Tandem table handle and a closed filter shape into
upper-case SQL with quoted identifiers and bound placeholders, so the statement
text is the layer's output and never the caller's input. It sits beside the
other data surfaces on main: [`kv`](kv.md) for the key-value interface,
[`mongo`](mongo.md) for the document wire protocol, and [`pg`](pg.md) for the
PostgreSQL driver.

## The shape

```tandem
import * as db from "../lib/db/db.tdm";
import { open } from "../lib/sql/bsqlite.tdm";

const conn = open("app.db");
const users = db.table(conn, "users");

users.create({ name: "Ada", age: 36 });
const adults = users.find({
  where: { age: { atLeast: 18 } },
  columns: ["id", "name"],
  order: [{ by: "name" }, { by: "id", desc: true }],
  limit: 10,
  offset: 0,
});
users.update({ age: 37 }, { where: { name: "Ada" } });
users.remove({ where: { name: "Ada" } });
```

`db.table(conn, name)` answers a `Table` bound to one `sql.Connection`, whether
that connection is SQLite or PostgreSQL; the builder does not know or care
which, beyond the two dialect facts below. The connection stays the caller's:
the table handle does not open, close or transact. `conn.transaction(...)`
wraps the calls exactly as it wraps raw statements today.

| door | answers | compiles to |
| --- | --- | --- |
| `table.create(values)` | rows inserted (1) | `INSERT INTO "t" ("a", "b") VALUES (?, ?)` |
| `table.createMany(values[])` | rows inserted | one `INSERT` with one row group per record |
| `table.find(options?)` | rows as `DynRow`s | `SELECT ... FROM "t" [WHERE ...] [ORDER BY ...] [LIMIT ?] [OFFSET ?]` |
| `table.findOne(options?)` | the first row or `null` | `find` with `LIMIT 1`, no allocation of the rest |
| `table.update(patch, options)` | rows changed | `UPDATE "t" SET "a" = ? [WHERE ...]` |
| `table.remove(options)` | rows removed | `DELETE FROM "t" [WHERE ...]` |
| `table.createIndex(name, columns, options?)` | rows changed by DDL (0) | `CREATE [UNIQUE] INDEX "name" ON "t" ("a", "b")` |
| `table.dropIndex(name)` | rows changed by DDL (0) | `DROP INDEX "name"` |
| `table.indexes()` | sorted index names | `PRAGMA index_list("t")` on SQLite, `pg_indexes` on PostgreSQL |
| `table.explain(options?)` | engine plan rows | `EXPLAIN QUERY PLAN` on SQLite, `EXPLAIN` on PostgreSQL |
| `table.analyze()` | table row count | `COUNT(*)` plus `COUNT(DISTINCT "col")` per indexed column into `db_stats` |
| `table.stats()` | stats rows for the table | `SELECT ... FROM "db_stats" WHERE "table_name" = ?` |
| `table.autoIndex(options?)` | created index names | `idx_auto_<table>_<column>` on an unindexed equality column |
| `table.plan(options?)` | plan text plus `reason:` line | engine plan text; names the chosen index or explains the scan |

`find` with no options is every row and every column. `columns` names the
projection, so a caller that wants one column does not read the whole row.
`order` is a list of `{ by, desc }`, applied in the order given, and an empty
list is refused rather than silently ignored; `desc` must be `true` or `false`.
`limit` and `offset` are bound parameters, so no number is pasted into the text
either.

`create` and `update` take the column names from the object's own keys, checked
against the same bare-name rule as the table, and bound as `?`/`$n`
placeholders in a fixed, deterministic order (the object's insertion order).
An empty `patch` and an empty `values` object are refused: there is no `SET`
clause with nothing in it and no column list with nothing to insert.
`createMany` takes its column list from the first record; every later record
must carry the same columns (in any key order) and is bound in the first
record's column order. An empty list is refused.

`find` and `findOne` return `DynRow`, which is
`Record<string, sql.SqlValue>` keyed by the selected column names read from the
statement's own column list. A projection costs what it names; an unprojected
`find` still knows its column names.

## The filter

A filter is a plain Tandem object. Its keys are the column names and its
top-level entries are ANDed:

```tandem
users.find({
  where: {
    name: { like: "A%" },
    age: { atLeast: 18, below: 65 },
    deletedAt: null,
  },
});
```

- A bare value is equality: `{ name: "Ada" }` is `"name" = ?`.
- `null` is `IS NULL`, and `{ not: null }` is `IS NOT NULL`.
- An array is `IN (...)`: `{ id: [1, 2, 3] }` is `"id" IN (?, ?, ?)`.
- An operator object uses one fixed name from this closed table, and an
  unknown name is refused with the list of names that exist:

| name | SQL |
| --- | --- |
| `eq` / `ne` | `= ?` / `<> ?` (`IS NULL` / `IS NOT NULL` when null) |
| `lt` / `lte` / `gt` / `gte` | `<`, `<=`, `>`, `>=` |
| `atLeast` / `atMost` | `>=`, `<=` (the same two, spelled for readability) |
| `in` | `IN (?, ...)` |
| `like` | `LIKE ?` |
| `not` | `<> ?` (or `IS NOT NULL` when its value is null) |

Several operators in one column object are ANDed in insertion order.
`{ or: [filter, filter] }` and `{ not: filter }` are the two combinators, so a
compound predicate is nested objects rather than a string:

```tandem
users.find({
  where: {
    or: [{ name: { like: "A%" } }, { age: { gte: 65 } }],
    not: { deletedAt: { not: null } },
  },
});
```

That compiles to
`("name" LIKE ?) OR ("age" >= ?) AND NOT ("deletedAt" IS NOT NULL)` with the
two groupers around the `or` and the `not` kept as SQL parentheses:
`SELECT * FROM "users" WHERE (("name" LIKE ?) OR ("age" >= ?)) AND NOT ("deletedAt" IS NOT NULL)`.
Empty `in` and empty `or` are refused: a predicate with no values in it is a
mistake at the call, not `0 = 1` the caller did not write.

There is no door for a raw SQL fragment, and no filter key may be a string of
SQL: every column name is validated as a bare identifier and quoted, every
operator is chosen from the table above, and every value is a `sql.SqlValue`
(`number`, `string`, `boolean`, `null` or a byte array), checked by
`sql.bindValue` at compile time so the placeholder count and the bound list
cannot disagree.

`update` and `remove` require a `where` filter. Passing an empty object is
refused with a sentence saying to narrow it; there is no "all rows" spelling in
the first cut, so a statement that touches every row must be written as raw SQL
through `conn.exec` and read as such.

## Grouping and aggregates

`find` takes `groupBy`, a non-empty list of column names, and `aggregates`, a
non-empty list of `{ fn, column?, as }`. The functions are closed: `count`,
`sum`, `min` and `max`, emitted as `COUNT`, `SUM`, `MIN` and `MAX`. `count`
takes no column or `"*"` for `COUNT(*)`; the other three need a column and
refuse `"*"`. Every aggregate has an `as` result name, which must be a bare
identifier and must not repeat another result name.

```tandem
const totals = sales.find({
  groupBy: ["dept"],
  aggregates: [
    { fn: "count", as: "rows" },
    { fn: "sum", column: "amount", as: "total" },
    { fn: "min", column: "amount", as: "least" },
    { fn: "max", column: "amount", as: "most" },
  ],
  order: [{ by: "total", desc: true }],
});
```

That compiles to

```sql
SELECT "dept", COUNT(*) AS "rows", SUM("amount") AS "total", MIN("amount") AS "least", MAX("amount") AS "most" FROM "sales" GROUP BY "dept" ORDER BY "total" DESC
```

When `columns` is omitted, the projection is the grouped columns followed by
the aggregates; an aggregate list with no `groupBy` aggregates the whole table
and answers one row. `where` runs before the group and `order`, `limit` and
`offset` after it. `groupBy` on its own answers the distinct groups.

`having` filters groups after `where` and before `order`, using the same closed
filter shape. Its keys are grouped columns or aggregate aliases; an aggregate
alias is expanded to its aggregate expression in the SQL, so the statement also
works on PostgreSQL, where `HAVING` cannot see the `SELECT` alias. A `having`
with no `groupBy` or `aggregates` is refused.

```tandem
const big = sales.find({
  groupBy: ["dept"],
  aggregates: [{ fn: "count", as: "rows" }, { fn: "sum", column: "amount", as: "total" }],
  having: { rows: { atLeast: 2 }, total: { gt: 100 } },
  order: [{ by: "total", desc: true }],
});
```

```sql
SELECT "dept", COUNT(*) AS "rows", SUM("amount") AS "total" FROM "sales" GROUP BY "dept" HAVING COUNT(*) >= ? AND SUM("amount") > ? ORDER BY "total" DESC
```

SQL's aggregate NULL rules apply: `COUNT(column)` skips NULL values,
`COUNT(*)` counts the group's rows, and `SUM` over only NULL values is NULL. A
`total` comparison therefore excludes that group unless the predicate tests for
NULL (`{ not: null }`).

A `columns` entry may also be `{ column, as }` to rename its result key, with
`as` checked as a bare identifier.

## Joins

One `join` option adds a second table. `type` is `"inner"` (the default) or
`"left"`, and `on` names the equality pair: `left` a column of the base table,
`right` a column of the joined table.

```tandem
const rows = users.find({
  join: { table: "orders", on: { left: "id", right: "user_id" } },
  columns: [{ column: "users.name", as: "user" }, { column: "orders.total", as: "total" }],
  where: { "orders.total": { atLeast: 10 } },
  order: [{ by: "orders.total", desc: true }],
});
```

```sql
SELECT "users"."name" AS "user", "orders"."total" AS "total" FROM "users" INNER JOIN "orders" ON "users"."id" = "orders"."user_id" WHERE "orders"."total" >= ? ORDER BY "orders"."total" DESC
```

`type: "left"` keeps every base row. An optional `filter` is a closed filter
shape placed inside the `ON` clause, so it restricts which joined rows match
without removing the base row:

```tandem
const rows = users.find({
  join: {
    type: "left",
    table: "orders",
    on: { left: "id", right: "user_id" },
    filter: { status: "paid", total: { atLeast: 10 } },
  },
  columns: [{ column: "users.name", as: "user" }, { column: "orders.total", as: "total" }],
});
```

```sql
SELECT "users"."name" AS "user", "orders"."total" AS "total" FROM "users" LEFT JOIN "orders" ON "users"."id" = "orders"."user_id" AND "orders"."status" = ? AND "orders"."total" >= ?
```

In a join filter a bare column key is qualified with the joined table, so
`status` above becomes `"orders"."status"`; a `table.column` key naming either
of the two tables is also accepted, and the usual `or`/`not` combinators work.
A `WHERE` filter on the joined table behaves differently: it removes unmatched
base rows after the join.

Inside a joined query a column name may be `table.column`, with both segments
bare and the table one of the two in the query; a filter key, `groupBy` entry,
aggregate column, order entry and projection may use that form. Only the
matching side comes back in an inner join, so a base row with no match is
absent. In a left join every column of the joined side is SQL NULL when there
is no match: the row key is present with the value `null`. `{ "orders.id": null }`
emits `IS NULL` and selects those unmatched rows, `{ "orders.id": { not: null } }`
selects matched rows, and aggregates follow SQL rules (`COUNT("orders"."id")`
skips NULLs, while `COUNT(*)` counts the base row). A join with no `columns`
(and no `groupBy` or aggregate) is refused: `*` would repeat column names.
Joined queries group and aggregate like single-table ones and accept `having`.
There is one join per query, `INNER` or `LEFT`, on one equality pair with an
optional `ON` filter; no self-join, table aliases, `RIGHT`/`FULL`/`CROSS` join
or multiple joins.

## Indexes and the planner

`table.createIndex(name, columns, options?)` creates a single-column or
composite index on a table; `options` accepts `{ unique?: boolean }`.
`table.dropIndex(name)` removes it, and `table.indexes()` answers the sorted
index names on the table. The pure `compileCreateIndex` and `compileDropIndex`
functions produce the same upper-case DDL with every identifier quoted and no
bound parameters:

```tandem
const ddl = db.compileCreateIndex("bsqlite", "orders", "idx_orders_user_status",
  ["user_id", "status"], { unique: false });
println(ddl.sql);
```

```sql
CREATE INDEX "idx_orders_user_status" ON "orders" ("user_id", "status")
```

The engine maintains each index on every insert, update and delete; a unique
index also refuses a duplicate insert or update with the engine's own error.
There is no client-side index structure to rebuild, and a dropped index is
removed from the engine's catalog.

The planner is the engine's own: with an index present, an equality predicate
`where: { code: "c500" }` searches the index, and a composite index serves an
equality on all its columns or on its leading prefix. A join's `on` equality
searches an index on the joined column, and a composite index such as
`("user_id", "status")` serves the `ON` equality together with an `ON` filter.
`table.explain(options?)` asks the engine for the plan of the same compiled
find and bound parameters; on SQLite each row's `detail` carries
`SEARCH ... USING INDEX "name"`, and after `dropIndex` the same lookup reports
`SCAN`.

```tandem
const steps = users.explain({ columns: ["id"], where: { code: "c500" } });
println(String(steps[0]["detail"]));
```

The SQL text itself does not carry an index hint: the engine chooses the
access path, so the same query source works on SQLite and PostgreSQL. A
composite index's column order matters; put the columns that equality and join
predicates constrain first.

## Analyze and plan

`table.analyze()` records the table's row count and a distinct-value count for
every indexed column in the reserved `db_stats` table (`table_name`,
`column_name`, `row_count`, `distinct_count`, `index_name`). It replaces the
previous rows for that table and answers the row count; a table with no index
gets one row with `column_name` `*` for the row count. `table.stats()` answers
those rows ordered by column name. Statistics are refreshed when `analyze` is
called, not automatically on every write.

`table.autoIndex(options)` looks for equality predicates in `where` (a bare
value, an `IN` list, or an operator object with `eq`/`in`). For a base-table
column that no index leads with, it creates `idx_auto_<table>_<column>`,
refreshes the table's statistics and answers the created index names.
`find`, `findOne` and `plan` call it before compiling, so an equality predicate
on an unindexed column stops scanning. A composite index only covers its
leading column; an equality on a later column gets an automatic single-column
index.

`table.plan(options)` returns the engine's query plan text with a final
`reason:` line. When an index is searched the plan detail names it (for example
`SEARCH users USING INDEX idx_users_code (code=?)`) and the reason is
`index-backed plan`. When the engine scans, the reason says why: a range or
`LIKE` filter reports `no equality predicate on filter columns (...)`, an empty
filter reports `no WHERE predicate to index`, and a join that still scans
reports the equality columns with no usable index. The planner is still the
engine's own; `plan` adds the reason and the automatic index, and no index hint
enters the SQL text.

## Order, limit and offset

`order` takes a non-empty list of `{ by, desc? }`, applied in the order given:

```tandem
const page = events.find({
  columns: ["id", "kind", "seq"],
  order: [{ by: "kind" }, { by: "seq", desc: true }],
  limit: 2,
  offset: 2,
});
```

```sql
SELECT "id", "kind", "seq" FROM "events" ORDER BY "kind" ASC, "seq" DESC, "rowid" ASC LIMIT ? OFFSET ?
```

`desc: true` emits `DESC`; omitted or `false` emits `ASC`. On SQLite a
single-table, ungrouped query with an `order` ends with `"rowid" ASC` after the
keys the caller named, so rows whose sort keys are equal come back in insertion
order rather than in whatever order the engine chooses. Naming `rowid` yourself
(`{ by: "rowid" }`) puts it where you wrote it and is not appended twice.
PostgreSQL has no rowid and gets no tiebreak; a grouped or joined query has no
single row to tiebreak on and is ordered by its named keys alone. A SQLite
`WITHOUT ROWID` table also has no rowid; give a unique last key when it needs a
stable order.

`limit` and `offset` are whole numbers of zero or more bound as placeholders in
clause order. SQLite requires a LIMIT before OFFSET, so an `offset` with no
`limit` emits `LIMIT -1 OFFSET ?`; PostgreSQL emits `OFFSET $1` on its own.

Order keys are checked before a statement reaches the engine. A table handle
supplies the real columns of its table (and of a joined table), so an order key
may be any column the table has, even one the query does not project, as well
as a selected alias, a grouped column, an aggregate alias or `rowid`. A grouped
query may only order by its grouped columns and aggregate aliases. An unknown
name is refused with the list of names that exist. The pure `compileFind` has
no connection to read a schema from, so without its optional known-column list
it checks only grouped queries and lets an unprojected query's order key reach
the engine.

## How it compiles

The compilation is a pure function from the options to `{ sql, params }`,
separate from the connection so it can be tested without an engine. Those
functions are exported as `compileCreate`, `compileCreateMany`, `compileFind`,
`compileUpdate`, `compileRemove`, `compileCreateIndex` and `compileDropIndex`,
each taking the driver name, the table name and the options and answering
`{ sql, params }`:

```tandem
const c = db.compileFind("bsqlite", "users", {
  where: { age: { atLeast: 18 }, name: { like: "A%" } },
  columns: ["id", "name"],
  limit: 10,
});
// c.sql    === 'SELECT "id", "name" FROM "users" WHERE "age" >= ? AND "name" LIKE ? LIMIT ?'
// c.params === [18, "A%", 10]
```

Four rules keep that output small and predictable:

1. **Keywords are upper case.** The compiled text is Tandem SQL, so it follows
   the same rule the engines' doors enforce: `SELECT`, `FROM`, `WHERE`, `AND`,
   `ORDER BY`, `LIMIT`, `OFFSET`, `INSERT INTO`, `VALUES`, `UPDATE`, `SET`,
   `DELETE`, `GROUP BY`, `INNER JOIN`, `ON`, `AS`, `COUNT`, `SUM`, `MIN`,
   `MAX`, `ASC`, `DESC`, `NULL`, `NOT`, `IN`, `LIKE`. No user text ever
   becomes a keyword, and every compiled text passes `sql.keywordCaseError`.
2. **Identifiers are quoted by the builder.** A table name or column name is
   checked against `[A-Za-z_][A-Za-z0-9_]*` and wrapped in double quotes;
   anything else is refused naming the identifier. Schema-qualified names and
   quoted identifiers with spaces are out of scope in this first cut.
3. **Every value is a placeholder.** The compiler emits the placeholder
   spelling the connection's dialect uses and returns the parameters in the
   same order. SQLite (`bsqlite`) uses `?`, PostgreSQL (`pg`) uses `$1, $2,
   ...`; `db` reads that from the driver's name, and an unknown driver is
   refused naming itself rather than guessing.
4. **One statement per call.** `find` is one `SELECT`; `create` is one
   `INSERT`; `update` and `remove` are one statement each. There is no
   multi-statement text and no batching that rewrites a statement shape.

`find` runs through `conn.prepare` and streams rows with `step`, finalizing the
statement in a `finally`; `findOne` stops after the first row. `create`,
`createMany`, `update` and `remove` run `conn.exec(sql, params)` and answer its
count. An example: `users.find({ where: { age: { atLeast: 18 }, name: {
like: "A%" } }, columns: ["id", "name"], limit: 10 })` on SQLite compiles to

```sql
SELECT "id", "name" FROM "users" WHERE "age" >= ? AND "name" LIKE ? LIMIT ?
```

with parameters `[18, "A%", 10]`, and the same call on PostgreSQL emits
`$1`, `$2`, `$3` in the same places.

## Durability

The table handle inherits the connection's durability. Open a SQLite connection
with `open(path, { durable: true })` and every write it makes goes through a
write-ahead-log commit that SQLite flushes before answering, so a killed
process reopens with its committed transactions intact and an open transaction
rolled back whole. `conn.checkpoint(mode)` moves the WAL into the database file
and `conn.integrityCheck()` answers `ok` on a consistent database. The details
and refusals are in [durability.md](durability.md).

## Migrations

`lib/db/migrate.tdm` is a versioned schema migration runner over the same
`sql.Connection`. A migration list is contiguous numbered steps from 1, and
each step has an `up` body and an optional `down`:

```tandem
import * as migrate from "../lib/db/migrate.tdm";

const migrations: any[] = [
  {
    version: 1,
    name: "create users",
    up: (conn: sql.Connection): void => {
      conn.exec('CREATE TABLE "users"("id" INTEGER PRIMARY KEY, "name" TEXT NOT NULL)', []);
    },
    down: (conn: sql.Connection): void => {
      conn.exec('DROP TABLE "users"', []);
    },
  },
  {
    version: 2,
    name: "seed users",
    up: (conn: sql.Connection): void => {
      conn.exec('INSERT INTO "users"("name") VALUES (?)', ["Ada"]);
    },
    down: (conn: sql.Connection): void => {
      conn.exec('DELETE FROM "users" WHERE "name" = ?', ["Ada"]);
    },
  },
];

migrate.migrate(conn, migrations);
const back = migrate.rollback(conn, migrations); // reverts version 2 only
```

The runner:

- validates the whole list before touching the database: whole version
  numbers from one, non-empty names, `up` functions, no duplicate number and
  no gap, sorted by version so the list may be passed in any order;
- creates and maintains `schema_migrations` (`version`, `name`, `applied_at`)
  as the record of what ran;
- applies pending steps in version order, wrapping each step's `up` body and
  its record insert in one `conn.transaction`, so a failing step leaves
  neither its schema change nor its record behind;
- skips steps already recorded, so a second run is idempotent and answers
  `{ applied, skipped }`;
- runs `PRAGMA integrity_check` after applying (on `bsqlite`) and raises
  `MigrationError` with code `MIGRATION_INTEGRITY` unless the answer is `ok`;
- `rollback(conn, migrations)` reverts only the last applied migration through
  its `down` body and deletes its record in one transaction, answers
  `{ version, name }`, answers `null` when nothing is applied, and refuses a
  migration with no `down` or an applied version missing from the supplied
  list;
- `status(conn, migrations)` answers `{ applied, pending }`.

Every refusal is a thrown `MigrationError` with code `MIGRATION_REFUSED`
(`MIGRATION_INTEGRITY` for the post-apply check).

## Snapshots and compaction

`lib/db/snapshot.tdm` adds consistent copies and space reclamation for SQLite
connections. Both are SQLite's own operations on `bsqlite`:

```tandem
import * as snap from "../lib/db/snapshot.tdm";

const copy = snap.snapshot(conn, "backups/app-1.db"); // VACUUM INTO ?
snap.verifySnapshot(copy.path);                       // read-only integrity_check
const saved = snap.compact(conn);                     // VACUUM in place
```

| door | answers |
| --- | --- |
| `snapshot(conn, path)` | writes a consistent, compacted copy of the committed state to a new file with `VACUUM INTO ?`; answers `{ path, bytes }`; refuses an existing destination, an empty path or a non-SQLite connection |
| `verifySnapshot(path)` | opens the copy read-only, runs `integrityCheck()` and answers `{ path, integrity, bytes }`; a missing path is refused |
| `compact(conn)` | checkpoints the WAL, measures the file, runs `VACUUM`, checkpoints again and answers `{ beforeBytes, afterBytes, savedBytes }`; refuses `:memory:` and unnamed connections |

A snapshot sees every transaction committed before it, including frames still
in the write-ahead log, and never sees writes committed after it. The
destination is bound as a parameter, so a path is never pasted into SQL.

Measured on beasted with a 100,000-row `events` table (200-byte payload per
row, 90,000 rows deleted, `tandem build -O1`): `compact` reduced the file
from 21,622,784 bytes to 2,174,976 bytes (19,447,808 bytes saved, 15.03 ms),
and `snapshot` wrote the same 2,174,976-byte compacted copy in 4.02 ms with
`integrity=ok`. Those are one machine's numbers for that table, not standing
figures.

## WAL recovery

`lib/db/recovery.tdm` scans a SQLite write-ahead log before a connection opens
it, so a crash-damaged log is either replayed with an exact frame count or
refused by a named error:

```tandem
import * as recovery from "../lib/db/recovery.tdm";

const report = recovery.scan("app.db");          // read-only frame scan
const opened = recovery.open("app.db", { durable: true });
opened.report.recoveredFrames;                   // frames SQLite will apply
opened.conn.close();
```

| door | answers |
| --- | --- |
| `scan(path)` | reads `path + "-wal"` (or `walPath(path)`) and answers a `WalReport` with `exists`, `bytes`, `pageSize`, `formatVersion`, `checkpointSeq`, `frames`, `commits`, `recoveredFrames`, `uncommittedFrames`, `partialBytes` and `truncated`; a missing log is an empty report |
| `open(path, options)` | scans first, opens the database through `bsqlite.open` with the same options, and answers `{ conn, report }`; a corrupt header or frame throws `WalError` before SQLite touches the database |
| `walPath(path)` | answers the sidecar log name `path + "-wal"` |
| `WalError` | `code` is `WAL_CORRUPT_HEADER`, `WAL_CORRUPT_FRAME` or a caller-facing refusal; frame errors also carry `frame`, `page` and `offset` |

The scanner follows SQLite's WAL format: the 32-byte header magic selects
little- or big-endian checksum words, the header checksum covers its first 24
bytes, every frame's 24-byte header is 4-byte page number, database size after
commit, two salts and a cumulative checksum over the frame header's first
eight bytes and the page payload. Salt and checksum must match the running
value; a complete frame that fails either check is refused as
`WAL_CORRUPT_FRAME`, naming the zero-based frame index, page number and byte
offset. Frames up to the last commit marker are the recovered frames; valid
frames after that marker are an uncommitted tail and are discarded by SQLite.
A partial frame at the end (a torn write) is reported through `truncated` and
`partialBytes` and is not corruption. The committed state is recovered by
SQLite when `open` completes, and `integrityCheck()` confirms it.

Measured on beasted with a 50,000-row `events` table left in the WAL (a
durable connection with `wal_autocheckpoint = 0`, all rows committed in one
transaction; 6,822,752-byte WAL, 1,656 frames of 4,096-byte pages, five fresh
copy opens, `tandem build -O1`): `recovery.open` took 469.82 ms median
(385.06, 393.20, 469.82, 474.81, 495.82 ms) including the full frame checksum
scan and SQLite's open. Those are one machine's numbers for that table, not
standing figures.

## Refusals

Every refusal is a thrown `DbError` (`sql.SqlError` from the value check)
naming the thing to fix, before any statement reaches the engine:

- an unknown filter operator, with the allowed names;
- a filter column, table, order or projection name that is not a bare
  identifier, with the name as written;
- an unknown aggregate function, naming `count, sum, min, max`; an aggregate
  missing its `fn` or `as`; `sum`, `min` or `max` with no column or with `*`;
  an empty `aggregates` or `groupBy` list;
- a `having` with no `groupBy` or `aggregates`, an empty `having`, or a
  `having` key that is not a grouped column or aggregate alias, naming the ones
  that exist;
- a result named twice, or an alias that is not a bare identifier;
- an order column that is not among a projected, grouped or joined query's
  columns, with the list of names that exist;
- a malformed join (not an object, a bad table name, a self-join, a missing
  `on`, a missing or bad `on.left`/`on.right`), an unknown join `type` (only
  `inner` and `left`), a join `filter` that is not an object or is empty, or a
  join with no named columns;
- an index name or column that is not a bare identifier, an index column list
  that is empty, not a list or names a column twice, or index options that are
  not an object or have a non-boolean `unique`;
- a qualified name whose table is not one of the query's two tables, or a name
  with more than one dot, or any dotted name in a query with no join;
- a value that is not a `sql.SqlValue`, naming the parameter position;
- an empty `patch`, an empty `values` object, an empty `columns` list, an empty
  `order` list or an empty `createMany` list;
- an empty `in` list, an empty array used as an equality list, an empty `or`
  list or an empty `where`;
- an `update` or `remove` with no `where`, or an empty `where`;
- an unknown connection driver, naming the driver;
- an operator object that is empty, `lt`/`lte`/`gt`/`gte`/`atLeast`/`atMost`/
  `like` given null, `in` given something that is not an array, `or` given
  something that is not a list, or `not` given something that is not an
  object;
- a `limit` or `offset` that is not a whole number of zero or more, or an
  order `desc` that is not a boolean;
- `createMany` rows that do not carry the first row's columns.

## Out of scope in the first cut

The implementation is deliberately one statement over one table with at most
one joined table:

- **one join per query, on one column pair with an optional `ON` filter**:
  `INNER` or `LEFT` only; no self-join, no `RIGHT`, `FULL` or `CROSS` join, no
  multiple joins and no table aliases.
- **no subqueries, CTEs, set operations, window functions, `DISTINCT` or
  `NULLS FIRST`/`NULLS LAST`**, and no aggregate function beyond `count`,
  `sum`, `min` and `max`. A `HAVING` uses only the closed filter shape over
  grouped columns and aggregate aliases; a query that needs more is written as
  SQL through `sql.Connection` and read by a person.
- **ordinary indexes only**: single-column, composite or unique B-tree indexes
  over table columns, created and dropped through the handle. No expression or
  partial indexes, no covering-index clause, no index hints, no `IF NOT EXISTS`
  and no concurrent builds; the planner stays the engine's own and `explain`
  exposes it.
- **statistics and auto-index are explicit**: `analyze` is the only writer of
  `db_stats` (a reserved table name), the statistics are row counts and
  distinct-value counts rather than histograms, and column statistics are
  introspected on SQLite (PostgreSQL records the row count). `autoIndex` covers
  equality predicates on base-table columns only, not join keys, ranges, `LIKE`
  or other operators.
- **no schema language and no migrations**: tables are created by `CREATE
  TABLE` through `conn.exec`; the handle only addresses a table that exists.
- **no relations, no lazy loading, no identity map**: `find` answers plain
  rows, not tracked objects.
- **no `RETURNING`, `ON CONFLICT` / upsert, `REPLACE` or `TRUNCATE`**. `create`
  answers the count; a caller that needs the generated key uses raw SQL or a
  follow-up `find` in the second cut.
- **no raw-fragment escape hatch, no `ORDER BY` expression, no `LIKE ESCAPE`
  and no type casts or database functions**. The operator table is the whole
  language.
- **no automatic transaction wrapping**: atomicity is the caller's
  `conn.transaction`, exactly as with raw statements.
- **not a driver**: this layer emits SQL for the two existing drivers and adds
  no protocol, socket or connection type.

The point of the layer is the small closed surface: a value is always bound,
a name is always validated, a keyword is always upper case, and a predicate
that cannot be expressed safely is refused rather than guessed at.
