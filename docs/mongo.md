# mongo — MongoDB over its own wire protocol

`lib/mongo/mongo.tdm` speaks the MongoDB wire protocol directly on a TCP
socket in tandem — no libmongoc, no C binding — with [`bson`](bson.md) as the
value layer. It sends `OP_MSG` commands and reads `OP_MSG` replies, so finds,
aggregations, inserts, updates, deletes, counts and server commands are all
ordinary BSON documents on the same door.

```tandem
import * as mongo from "../lib/mongo/mongo.tdm";

const db = mongo.connect({ host: "127.0.0.1", port: 27017, database: "app" });
db.ping();

db.insertOne("users", { name: "Ada", age: 36 });
db.updateOne("users", { name: "Ada" }, { "$set": { "age": 37 } });
const rows = db.find("users", {}, { sort: { "age": -1 }, limit: 10 }).toArray();
for (let i = 0; i < rows.length; i++) println(rows[i]["name"]);
db.deleteOne("users", { name: "Ada" });
db.close();
```

## Connecting and authentication

`connect(options)` answers a `MongoClient`. Options:

| option | default | meaning |
| --- | --- | --- |
| `host` | `"127.0.0.1"` | server address |
| `port` | `27017` | server port |
| `database` | `"test"` | the database commands run in |
| `timeout` | `30000` | milliseconds a socket read may wait |
| `user`, `password` | none | credentials for SCRAM-SHA-256 |
| `authSource` | `"admin"` | the database the user is defined in |

The handshake is a `hello` command on `admin`. When `user` is set, the driver
runs SCRAM-SHA-256 with `saslStart`/`saslContinue`, checks that the server's
nonce starts with its own, and verifies the server signature in the final
reply; a wrong password or a malformed server is a fatal `MongoError`.

```tandem
const secure = mongo.connect({
  host: "127.0.0.1", port: 27017, database: "app",
  user: "app", password: "…", authSource: "admin",
});
secure.ping();
secure.close();
```

## The surface

| door | answers |
| --- | --- |
| `client.command(db, spec)` | one command's reply document, `ok` checked |
| `client.ping()` | `true` when the server answers `{ ping: 1 }` |
| `client.hello()` | the handshake reply |
| `client.serverInfo()` | `{ buildInfo: 1 }` |
| `client.databaseName()` | the database the client is on |
| `client.find(collection, filter?, options?)` | a `MongoCursor` |
| `client.findOne(collection, filter?, options?)` | one document or `null` |
| `client.aggregate(collection, pipeline, batchSize?)` | a `MongoCursor` |
| `client.count(collection, filter?)` | matching documents |
| `client.insertOne(collection, doc)` | the document's `_id` (one is added if absent) |
| `client.insertMany(collection, docs)` | `{ insertedCount, ids }` |
| `client.updateOne / updateMany(collection, filter, update, upsert?)` | `{ matchedCount, modifiedCount, upsertedId }` |
| `client.replaceOne(collection, filter, replacement, upsert?)` | the same shape |
| `client.deleteOne / deleteMany(collection, filter)` | `{ deletedCount }` |
| `client.close()` / `isClosed()` | the connection's life |

`find` options are `projection`, `sort`, `limit`, `skip` and `batchSize`.

## Cursors stream

`find` and `aggregate` answer a `MongoCursor`: `next()` pulls from the batch
the server already sent and asks for another with `getMore` only when the
current one is used up, so a result larger than memory is a loop over `next`.
`toArray(max?)` collects, `id()` answers the server cursor id, `exhausted()`
whether the server has no more, and `close()` sends `killCursors` for a cursor
abandoned before its end.

```tandem
const cursor = db.find("events", {}, { batchSize: 100 });
for (;;) {
  const row = cursor.next();
  if (row === null) break;
  println(row["kind"]);
}
cursor.close();
```

A cursor id is a 64-bit integer and usually does not fit a double; the BSON
layer keeps it as a `bson.Long`, so `getMore` and `killCursors` carry back the
same eight bytes the server sent.

## Errors

A reply whose `ok` is not 1 raises `MongoError` with the server's `code` and
`codeName`, the command's name in `op`, the server's sentence in `message`,
and `fatal` when the connection is gone. A write command that reports
`writeErrors` (a duplicate `_id`, a validation rule) raises the same error with
the write error's code.

| code | when |
| --- | --- |
| the server's code, e.g. `11000`, `59`, `18` | a command, write or authentication was refused |
| `NETWORK` | the socket failed or the server closed the connection |
| `PROTOCOL` | a malformed or unexpected reply |
| `UNSUPPORTED` | `OP_COMPRESSED` reached a client that did not negotiate it |
| `CLOSED` | a call after `close()` |
| `CLIENT_ERROR` | a command with no name or a socket that refused the timeout |

## What the live proof covers

`tests/live/mongo.sh` starts `mongo:7` on the host network, builds
`tests/live/mongo.tdm`, and runs insert/find/update/replace/delete, a cursor
spanning several `getMore` batches, an aggregation pipeline, the server's own
duplicate-key (`11000`) and unknown-command (`59`) refusals, BSON marker types
round-tripped through the server, and a closed connection refusing later calls.
It then starts a second server with `--auth`, creates a user through the
localhost exception, and runs `tests/live/mongo_auth.tdm` for SCRAM-SHA-256
authentication and a refused wrong password.

The live script is not part of `make test` because it needs Docker and a Mongo
image. An unauthenticated local run is also easy:

```bash
docker run --rm --network host mongo:7 --bind_ip 127.0.0.1 --port 27017
```

## Not implemented

- No session/transaction commands, replica-set discovery or `mongos` routing;
  a client talks to the one address it was given.
- No compression negotiation (`OP_COMPRESSED` is refused explicitly).
- A request uses one kind-0 body section; kind-1 document sequences are parsed
  on replies but not sent.
- `Decimal128` keeps its raw bytes and does not render a decimal string.
- TLS is not spoken.
