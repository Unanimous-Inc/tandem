# formats — documents, compression and TOON

The runtime carries the document formats a Tandem program reaches for, plus
the compression codecs they travel in. They are ordinary host objects: call a
method, get a value back, walk it the way the program walks JSON.

## TOON is the preferred default

**For Tandem developers, TOON is the preferred default document format.**
Token-Oriented Object Notation carries the JSON data model in a line-oriented,
indentation-based text that declares each array's length and field list once,
quotes only what has to be quoted, and reads as cleanly for a model as for a
person. Use `TOON.stringify` and `TOON.parse` for prompts, configs, fixtures and
anything an LLM reads or writes.

```tandem
const text = TOON.stringify({
  users: [
    { id: 1, name: "Ada", role: "admin" },
    { id: 2, name: "Bob", role: "user" },
  ],
});
println(text);

const doc = TOON.parse(text);
assert(doc.users[1].name === "Bob", "round trip");
```

The codec targets TOON specification 4.4. `TOON.stringify(value, options?)`
answers the canonical text and `TOON.parse(text, options?)` answers the value
model; both are strict: malformed headers, count or width mismatches, duplicate
keys, bad escapes and indentation faults throw a `toon:` error.

| option | where | values |
| --- | --- | --- |
| `indent` | stringify, parse | spaces per level, 1 to 16 (default 2) |
| `delimiter` | stringify | `","` (default), `"\t"` or `"\|"` |

The forms the encoder selects from the value's shape:

| shape | text |
| --- | --- |
| object | `key: value` lines; nested objects indent one level |
| uniform array of objects | tabular: `key[N]{f1,f2}:` then one row per object |
| uniform nested objects | nested field groups: `key[N]{f1,g{a,b}}:` |
| object of uniform objects | keyed tabular: `key[N:]{f1,f2}:` then `entry: c1,c2` rows |
| primitive array | inline: `key[N]: v1,v2` |
| anything else | list form: `key[N]:` then `- item` lines |

Quoted strings escape `\\`, `\"`, `\n`, `\r`, `\t` and other controls as
`\u00xx`; keys match `[A-Za-z_][A-Za-z0-9_.]*` or are quoted. Numbers are the
canonical decimal form (`-0` becomes `0`, `1e6` becomes `1000000`), booleans
and null are lowercase. Host values outside the data model normalize to `null`;
an out-of-range numeric token decodes to the nearest IEEE double, which is the
runtime's documented numeric domain.

## JSON and the rest of the family

`JSON` remains the ECMAScript-shaped host object: `JSON.stringify(value,
replacer?, space?)` and `JSON.parse(text, reviver?)`. Use it at a JavaScript
boundary; inside Tandem, reach for TOON first.

| host | methods | what it reads |
| --- | --- | --- |
| `TOON` | `parse`, `stringify` | the JSON data model in TOON text (preferred default) |
| `JSON` | `parse`, `stringify` | the JSON data model in JSON text |
| `csv` | `parse`, `stringify` | RFC 4180 records, as rows or objects |
| `toml` | `parse` | tables, dotted keys, arrays, inline tables |
| `yaml` | `parse` | the block subset documents are written in |
| `cbor` | `encode`, `decode` | the value model as one CBOR item |
| `msgpack` | `encode`, `decode` | the value model in MessagePack wire bytes |
| `proto` | `encode`, `decode` | protocol buffers driven by a schema object |
| `md` | `toHtml` | Markdown blocks and inline forms |

Compression and archives sit beside them: `gzip`, `zlib`, `tar`, `zip`, `lz4`,
`snappy`, `zstd`, `xz` and `crush`. `crush.compress(data, name?)` writes a `.cr`
container v1 holding one file (the name defaults to `data`) and
`crush.decompress(blob)` reads it back, checking the header, index, block and
content CRC-32C; a block coded with the BWT engine is refused by name. Each
block is parsed with a price-driven optimal LZ parse over the shared token
grammar and stored (kind 1) when the coded form would not be smaller.

`crush.extractTo(blob, dir)` streams an archive out to a directory: it walks
each file's block list, decodes one block at a time into a temporary file, and
renames that file into place only after its size and every block CRC-32C check
out. A refused extract unlinks the temporary file, so a half-written file is
never left under a stored name; absolute paths and `.` or `..` components are
refused.

Kind 3 (BWT) is read and written: a block is cut into pieces of at most 1 MiB,
each piece suffix-sorted, move-to-front coded, zero runs written as RUNA/RUNB
in bijective base 2, and coded with a four-context rANS (258 symbols, scale
4096). The reference `ref/rust-reference` branch needed four repairs before its
own BWT round trip worked: the suffix array's first-symbol ordering, an
inverse that knows the sentinel at the primary row (so a data byte 0 is not
confused with it), a 258-symbol table (RUN_B is 257, not 256), and reading the
rANS state big-endian after the stream reversal. With those repairs the CLI's
`--engine bwt` archives decode here, and an archive this runtime writes with a
kind-3 block passes the CLI's `crush t` and extracts the same bytes.

`crush.compressDir(path)` archives a whole directory: it walks the tree
(symlinks are stored as symlink entries, never followed), sorts the file table
by extension then path so two runs give the same order, and deduplicates
identical blocks across files. The index carries each entry's kind — files,
directories, symlinks — with its mode and mtime. `crush.list(blob)` answers
those entries without decoding a block (`path`, `kind`, `size`, `mode`,
`mtime`, and `target` for a symlink) and `crush.extract(blob)` decodes every
file, checks each block and the whole content against the trailer, and answers
`path`, `kind`, `data` (`target` for a symlink). `crush.decompress` stays the
one-file call: a multi-file archive is refused by name. The crush CLI lists,
tests and extracts what these write, and a CLI archive of a tree reads here.
The compressor tries stored, LZ and BWT per block and keeps the smallest; the
engine that wins is recorded in the block's kind.
