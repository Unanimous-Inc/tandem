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
replacer?, space?)` and `JSON.parse(text, reviver?)`, plus the streaming
reader `JSON.reader` / `push` / `next` / `end` / `done` / `close` /
`position` and its writer twin `JSON.writer` / `push` / `end` (with `close`)
described in [json-stream](json-stream.md). Use it at a JavaScript
boundary; inside Tandem, reach for TOON first.

| host | methods | what it reads |
| --- | --- | --- |
| `TOON` | `parse`, `stringify` | the JSON data model in TOON text (preferred default) |
| `JSON` | `parse`, `stringify`, `reader`, `push`, `next`, `end`, `done`, `close`, `position`, `writer` | the JSON data model in JSON text, and the streaming reader and writer over it |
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
content CRC-32C. Each block is parsed with a price-driven optimal LZ parse
over the shared token grammar and stored (kind 1) when the coded form would
not be smaller.

`crush.extractTo(blob, dir)` streams an archive out to a directory: it walks
each file's block list, decodes one block at a time into a temporary file, and
renames that file into place only after its size and every block CRC-32C check
out. A refused extract unlinks the temporary file, so a half-written file is
never left under a stored name; absolute paths and `.` or `..` components are
refused.

`crush.compressFile(inPath, outPath, name?)` is the writer's streaming path: it
reads the input in 256 KiB blocks, hands each block to the same builder
`crush.compress` uses, writes its record as it is finished, and keeps only the
block metadata and the index in memory, so the ceiling is one block plus the
index, not the file. The name defaults to the input's basename, the answer is
the bytes written, and an error unlinks the output so no partial archive is
left behind. The archive is byte-identical to the in-memory writer's.

`crush.extractFiles(archivePath, dir)` is the reader's streaming path: it opens
the archive on disk, reads its header, trailer and index, then reads each block
record by its offset in the index as it decodes it, writing one entry at a time
into a temporary file and renaming only once the entry and the content
checksum check out. It takes the same safety rules as `crush.extractTo` (no
absolute paths, no `.` or `..`, no half-written file under a stored name) and
answers the number of files written. The CLI wrapper's second subcommand is
`crush-stream unpack <archive.cr> <dir>`.

`crush.readRange(archivePath, offset, length)` is random access: it walks the
single-file archive's block list using the index's record lengths, decodes
only the blocks whose byte range intersects `[offset, offset + length)`, and
copies the requested slice out. It answers a string, clamps the range at the
end of the file (an offset at the end answers empty), refuses a multi-file
archive by name, and checks every decoded block's CRC-32C — the whole-content
checksum is not checked because the blocks outside the range are never read.
The CLI wrapper's third subcommand is `crush-stream range <archive.cr>
<offset> <length> <out>`.

### Streaming writer memory

Measured on beasted (Intel i7-7600U, Linux, 27 December 2026) with
`bench/crush/stream_memory.py --tandem bin/tandem --size 33554432`: a
33,554,432-byte LCG binary input (128 blocks of 256 KiB), one child per path,
peak RSS from `wait4`'s `ru_maxrss`, load around 4. The two paths wrote the
same archive (8,518,235 vs 8,518,240 bytes; the five bytes are the stored
names when `compress` defaults to `data` and the stream defaults to
`input.bin`).

| path | input | blocks | peak RSS | time | archive bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| `crush.compress(fs.readFileSync(...))` | 33,554,432 | 128 | 73,160 KiB | 35.18 s | 8,518,235 |
| `crush.compressFile(...)` | 33,554,432 | 128 | 17,000 KiB | 28.76 s | 8,518,240 |

The whole-file path pays for the input string, the archive buffer and the
output copy; the streaming path stays at one block plus its per-block
metadata and the index, so the ceiling does not grow with the file.
`tools/crush-stream.tdm` is the matching CLI wrapper over the same call, and
a streamed archive passes the reference CLI's `crush t` and `crush x`.

### Streaming reader memory

Measured the same way with `bench/crush/extract_memory.py --tandem bin/tandem
--size 33554432`: a 33,554,432-byte fixed-seed random input written by
`crush.compressFile` to a full-size archive (33,557,316 bytes, 128 blocks of
256 KiB), then extracted once by each path, peak RSS from `wait4`'s
`ru_maxrss`, load around 6.

| path | archive | blocks | peak RSS | time | extracted |
| --- | ---: | ---: | ---: | ---: | ---: |
| `crush.extractTo(fs.readFileSync(...), dir)` | 33,557,316 | 128 | 73,096 KiB | 0.33 s | 33,554,432 |
| `crush.extractFiles(path, dir)` | 33,557,316 | 128 | 16,584 KiB | 0.32 s | 33,554,432 |

The whole-archive path holds the archive string plus a 256 KiB block and the
output copy of it; the streaming path never holds the archive or a whole
file, only the header, index and the one block record it is decoding. The
fixture generator runs in a child process so the measured child is not forked
from a parent already carrying the bytes.

### Ranged-read bytes and memory

Measured with `bench/crush/range_memory.py --size 33554432`: a 33,554,432-byte
fixed-seed random input written by `crush.compressFile` to a 33,557,316-byte
archive (128 blocks of 256 KiB). Peak RSS is `wait4`'s `ru_maxrss`; bytes read
are the `read()` returns whose descriptor was the archive itself, taken from
`strace -yy`. One child per path, load around 6.

| path | archive | blocks | bytes read | peak RSS | time | bytes out |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `crush.extractFiles(path, dir)` | 33,557,316 | 128 | 33,567,180 | 16,608 KiB | 0.305 s | 33,554,432 |
| `crush.readRange(path, 16777216, 4096)` | 33,557,316 | 128 | 276,104 | 16,736 KiB | 0.015 s | 4,096 |

The whole-file extract reads the archive once; the 4 KiB range reads the
header, trailer and index plus the single 256 KiB block record that covers the
offset — 276,104 bytes, no other block decoded. The generator runs in a child
so the measured child is not forked from a parent carrying the bytes.

### Streaming JSON writer memory

Measured on beasted (Intel i7-7600U, Linux, 29 December 2026) with
`bench/json/stream_memory.py --tandem bin/tandem --size 104857600`, both
paths producing ~104.9 MB of JSON into `/dev/null`, peak RSS from `wait4`'s
`ru_maxrss`. The `JSON.writer` path formats one event at a time and writes
each chunk as it is produced; the `JSON.stringify` path builds the whole row
array and the whole output string first.

| path | output bytes | peak RSS | time |
| --- | ---: | ---: | ---: |
| `JSON.writer` | 104,884,187 | 41,100 KiB | 0.29 s |
| `JSON.stringify` | 104,888,767 | 283,956 KiB | 0.39 s |

The writer holds only the runtime, its fixed depth stack and one event's
scratch chunk, so its memory stays flat as the stream grows; `JSON.stringify`
pays for the value tree and the complete output string. The benchmark is
`bench/json/stream_memory.py` (`--build-only`/`--run-only` keep its compile
step outside the measured run).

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
engine that wins is recorded in the block's kind. A cheap printable gate
offers a block to the BWT engine only when a 4096-point sample is at least
95% text.

## crush on a fixed corpus

Measured on beasted (Intel i7-7600U, Linux, under varying load) on
27 December 2026:

- `mixed.bin`, 4,194,303 bytes: 2 MiB of pseudo-random words from a 50-word
  list, 1 MiB of LCG binary integers, and 1 MiB of sparse zero runs with
  short random tails (fixed seed 1234).
- `repo.tar`, 18,944,000 bytes: `git archive --format=tar HEAD` of the tandem
  repository at c16831dd.

Single-threaded runs (`crush -j 1`). Runtime times are `Date.now()` around
`crush.compress` / `crush.decompress` in a Tandem program (median of 15 paired
rounds). CLI, gzip and zstd times are the wall clock of one process including
read/write; gzip -d and zstd -d write to `/dev/null`. Times are ms.
`bench/crush/run.sh` regenerates the corpus and prints the numbers.

| corpus | tool | archive bytes | ratio | compress | decompress |
| --- | --- | ---: | ---: | ---: | ---: |
| mixed.bin | gzip -6 | 1,581,143 | 0.377 | 336 | 21 |
| mixed.bin | zstd -3 | 1,622,270 | 0.387 | 36 | 22 |
| mixed.bin | crush CLI | 1,495,569 | 0.357 | 15,557 | 457 |
| mixed.bin | crush runtime | 1,484,230 | 0.354 | 7,251 | 178 |
| repo.tar | gzip -6 | 9,627,569 | 0.508 | 1,196 | 123 |
| repo.tar | zstd -3 | 9,529,292 | 0.503 | 271 | 62 |
| repo.tar | crush CLI | 9,013,518 | 0.476 | 73,895 | 1,613 |
| repo.tar | crush runtime | 9,273,603 | 0.489 | 20,905 | 658 |

crush sits near gzip on ratio and is much slower; the BWT attempt on every
block was the biggest avoidable cost. In 15 paired, alternating rounds of the
same corpus, the printable gate took repo.tar compression from a 24.7 s
median to 20.9 s (paired median delta -5.3 s, range -14.1 s to +2.4 s) while
the archive grew 0.16% (8,910,397 to 8,924,673 code points); mixed.bin was
unchanged within the noise (paired median delta -0.46 s, range -2.4 s to
+2.6 s) because its text half still takes the BWT path.
