// A small WASI preview1 host for the Tandem playground.
//
// The compiled module is a wasm32-wasip1 command: it imports
// wasi_snapshot_preview1 and exports `_start`. The playground has no real
// filesystem, network or processes, so this shim answers only what libc needs
// to start, print, read the clock and exit, plus the host fetch bridge over
// JSPI. Filesystem calls are not wired up in v1 and return ENOSYS.

const ERRNO_SUCCESS = 0;
const ERRNO_BADF = 8;
const ERRNO_NOSYS = 52;
const ERRNO_ESPIPE = 70;

export class WasmExit extends Error {
  constructor(code) {
    super(`exit ${code}`);
    this.code = code;
  }
}

function memory(instance) {
  return new DataView(instance.exports.memory.buffer);
}

function writeBytes(instance, ptr, bytes) {
  new Uint8Array(instance.exports.memory.buffer, ptr, bytes.length).set(bytes);
}

async function load(wasmBytes) {
  if (typeof WebAssembly.Suspending !== 'function' ||
      typeof WebAssembly.promising !== 'function') {
    throw new Error('this wasm module needs WebAssembly JSPI (stack switching): ' +
      'run it in Node 26 or a browser with JSPI enabled');
  }
  const state = { instance: null, flows: new Map(), started: new Set(), flowError: null, origin: 'http://127.0.0.1', args: ['tandem'] };
  const streams = new Map();
  let nextStream = 1;
  state.fail = (e) => { if (!state.flowError) state.flowError = e; };

  // Coroutine flows. Every coroutine (and the scheduler, key 0) is a separate
  // promising wasm invocation. A switch suspends the current flow and resumes
  // the target by resolving the flow it suspended on earlier, or by starting
  // its tandem_wasm_coro_start export the first time.
  const resumeFlow = (key) => {
    if (state.flowError) return;
    const pending = state.flows.get(key);
    if (pending) {
      state.flows.delete(key);
      pending();
      return;
    }
    if (key === 0 || state.started.has(key)) return;
    state.started.add(key);
    const start = WebAssembly.promising(state.instance.exports.tandem_wasm_coro_start);
    start(key).catch((e) => {
      state.fail(e);
      state.rejectMain(e);
    });
  };
  state.rejectMain = () => {};
  const decoder = new TextDecoder();
  const encoder = new TextEncoder();
  const bytesAt = (ptr, len) =>
    new Uint8Array(state.instance.exports.memory.buffer, ptr, len);
  const tandem = {
    tandem_wasm_switch: new WebAssembly.Suspending((from, to) => new Promise((resolve) => {
      state.flows.set(from, resolve);
      resumeFlow(to);
    })),
    tandem_wasm_sleep: new WebAssembly.Suspending(
      (ms) => new Promise((resolve) => setTimeout(resolve, ms))),
    // The only network the wasm build has: a fixed-response fetch bridge.
    // Relative URLs resolve against the page origin (or run-wasm's local
    // server); failures come back as an error string the Tandem side raises.
    tandem_wasm_fetch: new WebAssembly.Suspending(async (methodPtr, methodLen, urlPtr, urlLen, bodyPtr, bodyLen) => {
      const method = decoder.decode(bytesAt(methodPtr, methodLen));
      const rawUrl = decoder.decode(bytesAt(urlPtr, urlLen));
      const body = bodyLen > 0 ? decoder.decode(bytesAt(bodyPtr, bodyLen)) : undefined;
      let status = 0;
      let statusText = '';
      let text = '';
      let error = '';
      try {
        const url = new URL(rawUrl, state.origin).toString();
        const res = await fetch(url, { method, body });
        status = res.status;
        statusText = res.statusText || '';
        text = await res.text();
      } catch (e) {
        error = (e && e.message) ? e.message : String(e);
      }
      const bodyBytes = encoder.encode(text);
      const errBytes = encoder.encode(error);
      const textBytes = encoder.encode(statusText);
      const total = 16 + bodyBytes.length + errBytes.length + textBytes.length;
      const ptr = state.instance.exports.tandem_wasm_fetch_alloc(total);
      if (!ptr) return 0;
      const view = memory(state.instance);
      view.setInt32(ptr, status, true);
      view.setInt32(ptr + 4, bodyBytes.length, true);
      view.setInt32(ptr + 8, errBytes.length, true);
      view.setInt32(ptr + 12, textBytes.length, true);
      const out = new Uint8Array(state.instance.exports.memory.buffer, ptr + 16, total - 16);
      out.set(bodyBytes, 0);
      out.set(errBytes, bodyBytes.length);
      out.set(textBytes, bodyBytes.length + errBytes.length);
      return ptr;
    }),
    // Streaming fetch: open keeps the response reader in the host and returns
    // [status, handle, errLen, textLen, err..., text...]. next pulls one chunk
    // through a suspending import, decoding UTF-8 across chunk boundaries, and
    // returns [done, chunkLen, errLen, chunk..., err...]. close cancels it.
    tandem_wasm_fetch_open: new WebAssembly.Suspending(async (methodPtr, methodLen, urlPtr, urlLen, bodyPtr, bodyLen) => {
      const method = decoder.decode(bytesAt(methodPtr, methodLen));
      const rawUrl = decoder.decode(bytesAt(urlPtr, urlLen));
      const body = bodyLen > 0 ? decoder.decode(bytesAt(bodyPtr, bodyLen)) : undefined;
      let status = 0;
      let statusText = '';
      let error = '';
      let handle = 0;
      try {
        const url = new URL(rawUrl, state.origin).toString();
        const res = await fetch(url, { method, body });
        status = res.status;
        statusText = res.statusText || '';
        handle = nextStream++;
        streams.set(handle, {
          reader: res.body ? res.body.getReader() : null,
          decoder: new TextDecoder(),
        });
      } catch (e) {
        error = (e && e.message) ? e.message : String(e);
      }
      const errBytes = encoder.encode(error);
      const textBytes = encoder.encode(statusText);
      const total = 16 + errBytes.length + textBytes.length;
      const ptr = state.instance.exports.tandem_wasm_fetch_alloc(total);
      if (!ptr) return 0;
      const view = memory(state.instance);
      view.setInt32(ptr, status, true);
      view.setInt32(ptr + 4, handle, true);
      view.setInt32(ptr + 8, errBytes.length, true);
      view.setInt32(ptr + 12, textBytes.length, true);
      const out = new Uint8Array(state.instance.exports.memory.buffer, ptr + 16, total - 16);
      out.set(errBytes, 0);
      out.set(textBytes, errBytes.length);
      return ptr;
    }),
    tandem_wasm_fetch_next: new WebAssembly.Suspending(async (handle) => {
      const s = streams.get(handle);
      let done = 1;
      let error = '';
      let bytes = new Uint8Array(0);
      if (s) {
        try {
          if (s.reader) {
            const r = await s.reader.read();
            if (r.done) {
              const tail = s.decoder.decode();
              if (tail) bytes = encoder.encode(tail);
              done = 1;
            } else {
              const piece = r.value instanceof Uint8Array ? r.value : new Uint8Array(r.value);
              const text = s.decoder.decode(piece, { stream: true });
              bytes = encoder.encode(text);
              done = 0;
              if (bytes.length === 0) {
                // A partial UTF-8 character can decode to nothing; pull again
                // in the host rather than reporting an empty chunk as done.
                const more = await s.reader.read();
                if (more.done) {
                  const rest = s.decoder.decode();
                  bytes = encoder.encode(rest);
                  done = 1;
                } else {
                  const p2 = more.value instanceof Uint8Array ? more.value : new Uint8Array(more.value);
                  bytes = encoder.encode(s.decoder.decode(p2, { stream: true }));
                }
              }
            }
          } else {
            done = 1;
          }
        } catch (e) {
          error = (e && e.message) ? e.message : String(e);
          done = 1;
        }
      } else {
        error = 'stream is closed';
      }
      if (done) streams.delete(handle);
      const errBytes = encoder.encode(error);
      const total = 12 + bytes.length + errBytes.length;
      const ptr = state.instance.exports.tandem_wasm_fetch_alloc(total);
      if (!ptr) return 0;
      const view = memory(state.instance);
      view.setInt32(ptr, done ? 1 : 0, true);
      view.setInt32(ptr + 4, bytes.length, true);
      view.setInt32(ptr + 8, errBytes.length, true);
      const out = new Uint8Array(state.instance.exports.memory.buffer, ptr + 12, total - 12);
      out.set(bytes, 0);
      out.set(errBytes, bytes.length);
      return ptr;
    }),
    tandem_wasm_fetch_close: (handle) => {
      const s = streams.get(handle);
      if (s) {
        streams.delete(handle);
        if (s.reader) s.reader.cancel().catch(() => {});
      }
    },
  };

  const impl = {
      fd_write(fd, iovsPtr, iovsLen, nwrittenPtr) {
        const view = memory(state.instance);
        let written = 0;
        const chunks = [];
        for (let i = 0; i < iovsLen; i++) {
          const buf = view.getUint32(iovsPtr + i * 8, true);
          const len = view.getUint32(iovsPtr + i * 8 + 4, true);
          chunks.push(new Uint8Array(state.instance.exports.memory.buffer, buf, len));
          written += len;
        }
        const all = new Uint8Array(written);
        let at = 0;
        for (const c of chunks) {
          all.set(c, at);
          at += c.length;
        }
        if (fd === 1 || fd === 2) state.onOutput(new TextDecoder().decode(all), fd === 2);
        view.setUint32(nwrittenPtr, written, true);
        return ERRNO_SUCCESS;
      },
      fd_read(fd, iovsPtr, iovsLen, nreadPtr) {
        memory(state.instance).setUint32(nreadPtr, 0, true);
        return ERRNO_SUCCESS;
      },
      fd_close() {
        return ERRNO_SUCCESS;
      },
      fd_seek() {
        return ERRNO_ESPIPE;
      },
      fd_fdstat_get(fd, buf) {
        const view = memory(state.instance);
        for (let i = 0; i < 24; i++) view.setUint8(buf + i, 0);
        // filetype 2 = character device, so isatty() sees a terminal.
        if (fd <= 2) view.setUint8(buf, 2);
        view.setBigUint64(buf + 8, 0xffffffffffffffffn, true);
        view.setBigUint64(buf + 16, 0xffffffffffffffffn, true);
        return ERRNO_SUCCESS;
      },
      fd_fdstat_set_flags() {
        return ERRNO_SUCCESS;
      },
      fd_sync() {
        return ERRNO_SUCCESS;
      },
      args_sizes_get(argcPtr, bufSizePtr) {
        const view = memory(state.instance);
        const enc = new TextEncoder();
        let bytes = 0;
        for (const a of state.args) bytes += enc.encode(a).length + 1;
        view.setUint32(argcPtr, state.args.length, true);
        view.setUint32(bufSizePtr, bytes, true);
        return ERRNO_SUCCESS;
      },
      args_get(argvPtr, bufPtr) {
        const view = memory(state.instance);
        const enc = new TextEncoder();
        let at = bufPtr;
        for (let i = 0; i < state.args.length; i++) {
          const b = enc.encode(state.args[i]);
          view.setUint32(argvPtr + i * 4, at, true);
          writeBytes(state.instance, at, b);
          at += b.length;
          writeBytes(state.instance, at, new Uint8Array([0]));
          at += 1;
        }
        return ERRNO_SUCCESS;
      },
      environ_sizes_get(countPtr, bufSizePtr) {
        const view = memory(state.instance);
        view.setUint32(countPtr, 0, true);
        view.setUint32(bufSizePtr, 0, true);
        return ERRNO_SUCCESS;
      },
      environ_get() {
        return ERRNO_SUCCESS;
      },
      clock_time_get(id, precision, outPtr) {
        const view = memory(state.instance);
        const ns = BigInt(Date.now()) * 1000000n;
        view.setBigUint64(outPtr, ns, true);
        return ERRNO_SUCCESS;
      },
      random_get(bufPtr, len) {
        const bytes = new Uint8Array(state.instance.exports.memory.buffer, bufPtr, len);
        crypto.getRandomValues(bytes);
        return ERRNO_SUCCESS;
      },
      sched_yield() {
        return ERRNO_SUCCESS;
      },
      poll_oneoff() {
        return ERRNO_NOSYS;
      },
      proc_exit(code) {
        throw new WasmExit(code);
      },
      fd_prestat_get() {
        return ERRNO_BADF;
      },
  };
  // Anything the shim does not implement (filesystem and network calls) is
  // still imported by libc; answer ENOSYS instead of failing to instantiate.
  const wasi = new Proxy(impl, {
    get(target, name) {
      return name in target ? target[name] : () => ERRNO_NOSYS;
    },
  });
  const imports = { wasi_snapshot_preview1: wasi, tandem };

  const { instance } = await WebAssembly.instantiate(wasmBytes, imports);
  state.instance = instance;
  return state;
}

export async function runWasm(wasmBytes, { onOutput = () => {}, origin, args } = {}) {
  const state = await load(wasmBytes);
  state.onOutput = onOutput;
  if (args && args.length) state.args = ['tandem', ...args];
  if (origin) state.origin = origin;
  else if (typeof globalThis.location !== 'undefined' && globalThis.location.origin)
    state.origin = globalThis.location.origin;
  let exitCode = 0;
  let rejectMain;
  const failed = new Promise((_, reject) => { rejectMain = reject; });
  state.rejectMain = rejectMain;
  try {
    const start = WebAssembly.promising(state.instance.exports._start);
    await Promise.race([start(), failed]);
    if (state.flowError) throw state.flowError;
  } catch (e) {
    const error = state.flowError || e;
    if (error instanceof WasmExit) exitCode = error.code;
    else throw error;
  }
  return exitCode;
}
