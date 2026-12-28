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

## How it compiles

The compilation is a pure function from the options to `{ sql, params }`,
separate from the connection so it can be tested without an engine. Those
functions are exported as `compileCreate`, `compileCreateMany`, `compileFind`,
`compileUpdate` and `compileRemove`, each taking the driver name, the table
name and the options and answering `{ sql, params }`:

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
   `DELETE`, `ASC`, `DESC`, `NULL`, `NOT`, `IN`, `LIKE`. No user text ever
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

## Refusals

Every refusal is a thrown `DbError` (`sql.SqlError` from the value check)
naming the thing to fix, before any statement reaches the engine:

- an unknown filter operator, with the allowed names;
- a filter column, table, order or projection name that is not a bare
  identifier, with the name as written;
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

The first implementation is deliberately one table and one statement:

- **no joins, subqueries, CTEs, set operations, aggregates, `GROUP BY`,
  `HAVING`, window functions or `DISTINCT`**. A query that needs one of those
  is written as SQL through `sql.Connection` and read by a person.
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
