# Runtime in Tandem

Each file here is a Tandem source port of the C file with the same base name in
`runtime/`. A port is not wired into the runtime build: the C file stays the
default until the compiler can emit an object from Tandem source that carries
the runtime's C symbol names. What a port ships with is its differential:

- `runtime/tdm/<name>.tdm` implements the same operations as `runtime/<name>.c`
  in Tandem, without calling the C implementation it is replacing.
- `tests/runtime-port/<name>.tdm` drives both the port and the built-in C host
  object (the C twin) on the same pinned and generated inputs and fails on the
  first difference.
- `./tests/runtime-port.sh [name ...]` runs the differentials; the
  `runtime-port` group in `tests/tooling.sh` runs all of them.

A file is selectable only when its differential is clean. The switch lives in
the differential harness today; swapping the runtime build to the Tandem object
is the compiler-side half of the stage (documented in `docs/without-llvm.md`).

Ported so far: `path`, `md`, `csv`, `jsonwrite`, `lz4`, `core`, `objects`.
