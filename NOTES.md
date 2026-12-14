# Handoff: `fs.scanLoad` / `fs.scanRelease` (branch `wip/fs-scan-load`)

Status: implementation complete and tested in isolation, but **the call is not
reaching the reader** — it is emitted as an *async* host method. This branch is a
work-in-progress branch, not a pull request. `tests/cases/404-fs-scan-load.tdm`
fails on this branch **by design**: it pins the symptom.

## Why this exists

On the grep benchmark over `/usr/include` (475 MB, 35,066 files) the whole tool
runs in 1,520 ms against ripgrep's 484 ms — 3.14x behind, down from 22x, after
the string and readdir layers landed. Of that 1,520 ms, about **740 ms is the
per-file read path**: `fs.readFile` allocates a fresh `Str` per file, which means
one `malloc`, one copy out of the kernel and one `free` for every file, plus a
full re-scan of the bytes to decide the ASCII flag.

The reader removes that: one buffer per process, grown by doubling from 64 KiB,
reused for every file, no per-file allocation.

## What is here

| Piece | Where |
| --- | --- |
| Reader itself: `scan_load_value`, `scan_release`, `M_FS_SCAN_LOAD*` cases | `runtime/fs.c` |
| Reused 64 KiB-doubling buffer, no per-file allocation | `runtime/fs.c` |
| Shared ASCII test so the reader does not re-walk the bytes twice | `runtime/core.c` (`tandem_str_bytes_are_ascii`, now exported) |
| Method ids `281`/`282` | `runtime/hostmethods.h` (`M_FS_SCAN_LOAD`, `M_FS_SCAN_RELEASE`) |
| Compiler-side method entries (`FAM_HOST`, `ret_string`) | `compiler/builtins.c`, the `fs_methods` table |
| Name table so the runtime can resolve the ids | `runtime/builtins.c`, the `fs_methods[]` name table |
| Host-method routing for the new ids | `runtime/tandem.h` (`method_is_host`) and `runtime/builtins.c` (`tandem_host_method` dispatcher) |
| Test pinning current behaviour | `tests/cases/404-fs-scan-load.tdm` |
| The benchmark tool that calls it | `tools/grep-scan.tdm` (`fs.scanLoad` in place of `fs.readFile`, `fs.scanRelease()` at the end) |

The reader handles, and the test covers: an empty file, a file with NUL bytes
(NUL counts toward length, and the reader does not treat the file as a C string),
a file larger than the current buffer (grows by doubling, content intact), buffer
reuse after growth, and a file that shrinks between reads.

## The symptom, precisely

```
let a = fs.scanLoad("/tmp/x.txt");
println(a);            // [promise]
```

- The call **compiles and resolves**: `Property 'scanLoad' does not exist on 'fs'`
  is gone, so `compiler/builtins.c`'s `fs_methods` entry is being found.
- It is **emitted as an async host method**: the value is a promise, and asking
  the runtime to do anything with it answers
  `Type error: fs expects a known async method`.
- `MethodInfo.family` for the entry says **`FAM_HOST`**, which is the family that
  selects the direct-call (`tandem_host_method`) path rather than the async one.

## The untraced question

**Where is the family read for a method id that falls outside the fs
*asynchronous* id bounds?** The compiler's own `MethodInfo` reports `FAM_HOST`,
yet codegen picks the async variant. Either a second id-indexed classification
exists (a table indexed by id whose new slots fall through to something that
looks asynchronous), or the lookup path taken for these ids never consults
`MethodInfo` at all and defaults to async for host methods with a string return.

## Files and ids to inspect next, in order

1. `compiler/builtins.c` around the `fs_methods` table and its terminator — is
   there an id-indexed `family_of(id)` style accessor next to the name-indexed
   table, and does it have room for ids 281/282?
2. `compiler/irgen.c`, the host-method call emitter: find every place the
   **async** host call is chosen (the sibling of the direct call), and check what
   predicate guards it. `MethodFamily family = info ? info->family : FAM_HOST;`
   is the direct path's line; its twin is the lead.
3. `compiler/analysis.c` / the type checker's `fs.*` member resolution — if
   unknown member names are given an async-shaped type, the emitter may never
   ask `MethodInfo` for these ids.
4. `runtime/fs.c` — the `M_FS_ASYNC_*` bounds and the guard that raises
   `"fs expects a known async method"`. Confirm 281/282 cannot reach it once the
   compiler emits a direct call; the error text is the runtime's, so the compiler
   is the half that is wrong.
5. Ids to have on hand: `M_FS_MIN..M_FS_MAX` (the synchronous fs range),
   `M_FS_ASYNC_MIN..M_FS_ASYNC_MAX` (the async fs range), and the new
   `M_FS_SCAN_LOAD = 281`, `M_FS_SCAN_RELEASE = 282`.

## Once it registers

Rebuild, run `./tests/run.sh --one tests/cases/404-fs-scan-load.tdm`, then
re-measure with `tools/grep-scan.tdm` against `rg -n --no-heading --sort path -F`
over `/usr/include` and confirm the output is still byte-identical (702 matches in
the reference run). The expected win is the read half of the scan phase; the walk
is already down to 86 ms.
