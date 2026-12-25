# bson — the binary document format MongoDB speaks

`lib/mongo/bson.tdm` encodes a Tandem document into BSON bytes and decodes
them back. It is the value layer under [`mongo`](mongo.md) and has no
dependency on a C library: the layout is small, and getting every length,
endianness and terminator right is the point.

```tandem
import * as bson from "../lib/mongo/bson.tdm";

const bytes = bson.encode({ hello: "world" });
const doc = bson.decode(bytes);
println(doc["hello"]);

const id = new bson.ObjectId("507f1f77bcf86cd799439011");
const born = new bson.DateTime(1577934245006);
const back = bson.decode(bson.encode({ "_id": id, "born": born }));
println(String(back["_id"]));
```

`encode` answers a `number[]` where each entry is one byte; `decode` takes the
same shape and refuses trailing or malformed bytes. `decodeFrom(bytes, at)`
answers `{ doc, next }` so a caller reading a larger wire buffer knows where the
next value starts.

## The two doors

| door | answers |
| --- | --- |
| `encode(doc)` | the BSON bytes of a document |
| `decode(bytes)` | the document, requiring the bytes to be exactly one document |
| `decodeFrom(bytes, at)` | `{ doc, next }` for one document starting at `at` |
| `tagOf(value)` | the BSON type tag a value is written as |

A document is a little-endian int32 total length, a sequence of elements, and a
final zero byte. An element is a one-byte type tag, a NUL-terminated key, and
the value in the layout that tag names.

## What a value becomes

| Tandem value | BSON type | tag |
| --- | --- | --- |
| `1.5`, `-0.0`, `NaN`, `Infinity` | double | `0x01` |
| string | UTF-8 string | `0x02` |
| plain object | document | `0x03` |
| array | array (a document keyed `"0"`, `"1"`, …) | `0x04` |
| `bson.Binary(bytes, subtype?)` | binary | `0x05` |
| `bson.Undefined()` | undefined | `0x06` |
| `bson.ObjectId(hex?)` | 12-byte ObjectId | `0x07` |
| boolean | boolean | `0x08` |
| `bson.DateTime(millis)` | UTC datetime | `0x09` |
| `null` | null | `0x0A` |
| `bson.Regex(pattern, options?)` | regular expression | `0x0B` |
| `bson.Code(text)` | JavaScript code | `0x0D` |
| `bson.Code(text, scope)` | code with scope | `0x0F` |
| whole number in int32 range | int32 | `0x10` |
| `bson.Timestamp(increment, time)` | timestamp | `0x11` |
| whole number outside int32 range, within 2^53 | int64 | `0x12` |
| `bson.Long(hi, lo)` | int64 | `0x12` |
| `bson.Decimal128(raw16)` | decimal128 | `0x13` |
| `bson.MinKey()` / `bson.MaxKey()` | min / max key | `0xFF` / `0x7F` |

A number chooses its BSON type by value: an integer in int32 range is an int32,
an integer outside it and within 2^53 is an int64, and everything else —
including `-0`, `NaN` and the infinities — is a double. `-0` keeps its sign,
and an int64 past 2^53 is not silently rounded: it decodes to a `bson.Long`
that carries the signed high word and unsigned low word (`toNumber()` gives
the nearest double), and re-encodes to the same eight bytes. That is what
keeps a server's 64-bit cursor id exact across `getMore`.

`Decimal128` carries its sixteen raw bytes and round-trips them exactly; it
does not render the decimal string. Code with scope carries its scope document
and round-trips through the `code` and `scope` fields. A type tag with no
marker here (the deprecated DBPointer, for one) is refused on decode.

## Refusals

Every malformed shape raises `BsonError` with `code = "BSON_ERROR"` rather than
guessing at the value: a length shorter than five or past the buffer, a missing
document terminator, a key or string without its NUL, a string with an invalid
length, an unknown type tag, a truncated payload, an array whose keys are not
`0..n-1`, trailing bytes after the document, a non-hex ObjectId, or a
Decimal128 that is not exactly sixteen bytes.
