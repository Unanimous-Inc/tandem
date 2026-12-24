# kv — one interface, several stores

`lib/kv/kv.tdm` is the shape a program talks to a key-value store through.
The drivers — [`file`](kvfile.md) for the log-backed store in
`lib/kv/file.tdm`, and whatever is written next — implement it, and a function
that takes a `kv.Store` does not know which one it holds.

```tandem
import * as kv from "../lib/kv/kv.tdm";
import { open } from "../lib/kv/file.tdm";

const store: kv.Store = open("app.kv");
store.put("user:1", "Ada");
store.put("blob", [0, 1, 254, 255]);

println(store.get("user:1"));
println(store.has("missing"));
store.remove("user:1");
store.close();
```

## The three rules the interface exists to keep

**A value comes back as itself.** A string is text, a number is a number, a
boolean stays boolean, a byte array is its bytes, and a stored null is null.
Nothing on the path stringifies a value, and `put` copies what it is handed and
`get` copies what it answers, so a caller cannot write into the store through an
array it still holds.

**A missing key is not a stored null.** `get` answers null for both, because a
key-value lookup has no third answer; `has` is the door that tells them apart,
and `entries` and `scan` carry the value with the key.

**A refusal carries its code.** A `KvError` holds the driver's own code
(`INVALID_KEY`, `INVALID_VALUE`, `KV_CLOSED`, `KV_IO_ERROR`, `KV_CORRUPT`), the
driver's name, the operation that failed, the key it was about, and whether the
store itself is what is wrong.

## The surface

| door | answers |
| --- | --- |
| `store.driver()` | the driver's own name |
| `store.get(key)` | the value, or null when there is no entry |
| `store.has(key)` | whether an entry exists, including one holding null |
| `store.put(key, value)` | store a number, string, boolean, null or byte array |
| `store.remove(key)` | true when there was an entry to remove |
| `store.keys(prefix, limit)` | the matching keys, sorted, bounded by `limit` |
| `store.entries(prefix, limit)` | the same selection with values attached |
| `store.scan(prefix, body)` | every matching entry, one at a time |
| `store.count(prefix)` | how many keys start with `prefix` |
| `store.clear()` | remove every entry |
| `store.sync()` | force what was written to durable storage |
| `store.close()` / `isClosed()` | the store's life |

`prefix` is a string prefix, not a glob: `"user:"` selects `user:1` and
`user:10` and leaves `us:1` alone. An empty prefix selects every key. A `limit`
of 0 or less means no limit; a positive one stops after that many keys, so a
result set larger than a caller wants is a sliced list rather than an
allocation.

`put` accepts numbers that are finite (`NaN` and the infinities are refused),
strings, booleans, null, and arrays where every item is a whole number from 0
to 255. The key is a non-empty string. Both checks throw `KvError` naming the
key and the operation.

## Writing a driver

A driver exports a class implementing `Store` and one `open(...)` function that
builds it. Two helpers are here so drivers agree:

- `checkKey(key, driver, op)` — refuses an empty key with `INVALID_KEY`.
- `checkValue(value, key, driver)` — checks the value shapes once at `put`,
  refusing `NaN`, an infinity and a byte array that is not whole bytes with
  `INVALID_VALUE`.
- `copyValue(value)` — the copy `put`, `get` and `entries` hand across the
  boundary.
- `hasPrefix(key, prefix)` — the one spelling of the prefix rule every driver
  answers with.

A driver that has storage of its own may add doors the interface does not
require; [`file`](kvfile.md) adds `path`, `compact`, `recovered` and
`compactions`.
