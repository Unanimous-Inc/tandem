# kv file — a log-backed key-value store

`lib/kv/file.tdm` is the driver behind [`kv`](kv.md) that keeps its entries in
one append-only file. It is an ordinary file on a POSIX filesystem, written with
this language's `fs` doors, with no database library behind it.

```tandem
import * as kv from "../lib/kv/file.tdm";

const store = kv.open("notes.kv", { durable: true });
store.put("hello", "world");
assert(store.get("hello") === "world");
store.sync();
store.close();
```

The file is created when it does not exist; an existing file is replayed before
the first read. `recovered()` answers how many bytes of a torn tail were cut
back on open.

## The file format

The file starts with the seven bytes `TDMKV1\n`. Every `put` and `remove`
appends one frame:

| bytes | meaning |
| --- | --- |
| 4 | payload length, big-endian |
| 4 | CRC-32 of the payload, big-endian |
| 1 | operation: 1 for `put`, 2 for `remove` |
| 4 | key length in bytes, big-endian |
| N | the key, UTF-8 |
| rest | the value: a one-byte tag and its payload (`put` only) |

A value's tag is 0 for null, 1 for false, 2 for true, 3 for a number written in
its shortest round-tripping decimal form, 4 for a UTF-8 string and 5 for raw
bytes. A remove record is a tombstone and carries no value, so its payload ends
right after the key.

The file is the source of truth. While the store is open, values are held in a
map so a read is one lookup, and every value is copied on the way in and out.

## A torn tail is cut, not fatal

Opening replays records until one fails its check — a short length, a length
past the end of the file, a CRC that does not match, an unknown operation, or a
value tag whose payload is the wrong size. Recovery stops there and cuts the
file back to the last whole record, so a write interrupted by a crash costs the
torn record and nothing before it; every later `put` starts on a clean log.

A file that does not start with the magic header is refused with `KV_CORRUPT`
rather than silently replayed as something else.

## Durability and compaction

Without `durable`, a write reaches the operating system as soon as `put`
returns and reaches the disk on `sync()` or `close()`. `durable: true` calls
`fsync` after every record, so a write that returned survives a power loss.

An append-only log keeps every overwritten value and every tombstone forever
until it is rewritten. `compactEvery` (one mebibyte by default; 0 turns it off)
rewrites the log automatically once it crosses that size, and `compact()`
does the same on demand:

1. write only the live entries to `<path>.compact.tmp`;
2. `fsync` the temporary file;
3. `rename` it over the log, which is atomic within a filesystem.

`compactions()` answers how many rewrites have happened, `path()` the file's
name, and `recovered()` the torn bytes cut on open.

## Refusals

| code | when |
| --- | --- |
| `INVALID_KEY` | an empty key |
| `INVALID_VALUE` | `NaN`, an infinity, a byte array with an item that is not a whole 0..255 |
| `KV_CLOSED` | any call after `close()` |
| `KV_IO_ERROR` | the filesystem refused a read, write, sync, rename or open |
| `KV_CORRUPT` | the file exists but does not start with the `TDMKV1` header |

Every one is a `KvError` with the operation and key beside the code, and the
three storage codes are `fatal` because the store is what is wrong.
