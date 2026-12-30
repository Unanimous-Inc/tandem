# Runtime in Tandem

Each file here is a Tandem source port of the C file with the same base name in
`runtime/`. A full-file port can start as a differential-only module: the C
file stays the runtime's default until the port is clean and the compiler can
emit an object from Tandem source that carries the runtime's C symbol names.

## Dispatch modules (`fs`, `os`, `process`)

`fs.tdm`, `os.tdm` and `process.tdm` port the host-method dispatchers of
`runtime/fs.c`, `runtime/os.c` and `runtime/process.c` behind a switch:

- Each C dispatcher (`tandem_fs_method`, `tandem_os_method`,
  `tandem_process_method`) asks `tandem_tdm_try` in `runtime/dyn.c` before it
  runs its own switch. When `TANDEM_RUNTIME_TDM` names the module (`fs`, `os`,
  `process`, comma-separated) and `TANDEM_RUNTIME_TDM_DIR` holds its compiled
  `--shared` library as `<module>.so`, the Tandem `dispatch` function is called
  with `[id, argc, a0..a5]`. It answers `[true, value]` when it owns the call
  and `[false, undefined]` otherwise, so an operation outside the ported
  surface falls through to the C twin. With the variables unset, the C files
  are a complete runtime by themselves, as before.
- A module is built with `tandem build --shared runtime/tdm/fs.tdm -o <dir>/fs.so`.
- `tests/tdm-runtime.sh` builds all three, runs `tests/tdm-runtime.tdm` once on
  the C twin and once with the switch, and requires identical output and exit
  status. `TANDEM_RUNTIME_TDM_LOG=<file>` appends one `module id` line for every
  call the Tandem module owned; the suite reads that trace back, so equal
  output cannot hide a silent fallback to the C twin.

Ported now:

- `fs.tdm`: `readFile`, `writeFile`, `appendFile`, `exists`, `mkdir` (plain),
  `mkdtemp`, `rmdir` (plain), `rm` (single file or force on a missing path),
  `unlink`, `rename`, `copyFile` (text payload), `realpath`, `readlink`,
  `symlink`, `chmod` (numeric mode), `truncate`, `cwd`, `chdir`.
- `os.tdm`: `getpid`, `getppid`, `getuid`, `geteuid`, `getgid`, `getegid`,
  `getlogin`, `hostname`, `cwd`, `chdir`, `umask`, `kill`, `raise`, `getenv`,
  `setenv`, `unsetenv`, `tmpdir`.
- `process.tdm`: `cwd`, `chdir`, `kill`, `signalName`, `signalNumber`.

Everything else stays on its C twin until it can be expressed without the C
struct or byte-buffer FFI the language does not have yet (stat objects,
directory walks, spawn/wait, async forms). Binary payloads with a NUL byte also
stay on the C twin, because `cstr` refuses them.

## Full-file ports (`path`, `md`, `csv`, `jsonwrite`, `lz4`, `cbor`, `jsonstream`, ...)

The remaining `runtime/tdm/<name>.tdm` files follow the differential-only
convention:

- `runtime/tdm/<name>.tdm` implements the same operations as `runtime/<name>.c`
  in Tandem, without calling the C implementation it is replacing.
- `tests/runtime-port/<name>.tdm` drives both the port and the built-in C host
  object (the C twin) on the same pinned and generated inputs and fails on the
  first difference.
- `./tests/runtime-port.sh [name ...]` runs the differentials; the
  `runtime-port` group in `tests/tooling.sh` runs all of them.

A file is selectable only when its differential is clean. For the full-file
ports the switch lives in the differential harness today; swapping the runtime
build to the Tandem object is the compiler-side half of the stage (documented
in `docs/without-llvm.md`). The dispatch modules above select through
`TANDEM_RUNTIME_TDM`.

Ported so far: `fs`, `os`, `process` (dispatch modules), and `path`, `md`,
`csv`, `jsonwrite`, `lz4`, `cbor`, `jsonstream`, `core`, `objects` (full-file
differentials). The `core` and `objects` ports include the pointer-bearing
allocator, class, method-table, ObjMap and TMap headers through `buf.getPtr`
and `buf.setPtr`.
