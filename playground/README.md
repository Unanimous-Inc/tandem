# Tandem playground (wasm32)

A standalone page that compiles a Tandem program to a wasm32-wasip1 module and
runs it in the browser. The architecture and scope are in
[`docs/wasm-playground.md`](../docs/wasm-playground.md).

Quick start:

```sh
# once: wasi-sysroot 35 + wasm32 compiler-rt builtins (see docs/wasm-playground.md)
make -j2 CC=clang-23
export TANDEM_WASI_SYSROOT=$HOME/.local/opt/wasi/wasi-sysroot-35.0+m
export TANDEM_WASI_RESOURCE_DIR=$HOME/.local/opt/wasi/clang-res
node playground/server.mjs 8787
# open http://127.0.0.1:8787
```

The server exposes `POST /compile` (`{ "source": "..." }` → `{ ok, wasm, ms }`)
and serves the static page, the WASI shim and the examples. The website's
browser-only `/playground` page (see `site/`) runs its own interpreter in a
Web Worker and needs no compile endpoint. It never runs the
compiled program; compilation happens with `bin/tandem wasm`.

Files:

- `index.html` — editor, example picker and output pane
- `wasi-shim.js` — the `wasi_snapshot_preview1` imports the browser provides
- `server.mjs` — static server + `/compile` endpoint
- `examples/` — starter programs (language core, TOON, async, `05-memory.tdm`
  for the collected heap, `06-fetch.tdm` for the host fetch bridge and
  `07-stream.tdm` for a chunked streamed response; no filesystem or sockets)

`run-wasm.mjs` accepts program arguments after the module path, which the
benchmark script `benchmarks/bench-wasm.sh` uses.

The same build is checked by `tests/tooling.sh wasm` (compiles
`tests/tooling/fixtures/wasm-toon.tdm`, runs it through `run-wasm.mjs` and
expects `toon ok`; `wasm-async.tdm` runs a generator and an awaited promise
through the JSPI flow scheduler and expects `async ok`; `wasm-core.tdm` builds
a `#![no_std]` module with no runtime or arena and checks that it imports no
`tandem` host module; `wasm-alloc.tdm` proves the alloc tier wasm subset),
and `tests/tooling.sh wasm-audit` checks that every host dispatch symbol has a
wasm source or stub. The playground compiler also honours
`--tier core|alloc|std` on `tandem wasm`. Coroutines need a JS engine with WebAssembly JSPI
(Node 26 here; a browser with JSPI enabled) — the shim refuses with a plain
message when it is absent.
