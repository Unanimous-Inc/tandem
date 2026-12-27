// Tandem playground server: serves the page and compiles Tandem source to a
// wasm32-wasip1 module with the native `tandem wasm` command.
//
//   node playground/server.mjs [port]
//
// Env:
//   TANDEM_BIN              path to the compiler (default ./bin/tandem)
//   TANDEM_WASI_SYSROOT     wasi-libc sysroot (default ~/.local/opt/wasi/wasi-sysroot-35.0+m)
//   TANDEM_WASI_RESOURCE_DIR  clang resource dir with libclang_rt.builtins.a for wasm
//   PLAYGROUND_PORT         port when no argument is given (default 8787)

import { createServer } from 'node:http';
import { execFile } from 'node:child_process';
import { readFile, readdir, mkdtemp, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, dirname, extname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, '..');
const bin = process.env.TANDEM_BIN || join(root, 'bin', 'tandem');
const port = Number(process.argv[2] || process.env.PLAYGROUND_PORT || 8787);
const maxSource = 200 * 1024;

const mime = { '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8', '.css': 'text/css; charset=utf-8' };

async function examples() {
  const dir = join(here, 'examples');
  let names = [];
  try { names = (await readdir(dir)).filter((n) => n.endsWith('.tdm')).sort(); } catch {}
  const out = [];
  for (const name of names) out.push({ name, source: await readFile(join(dir, name), 'utf8') });
  return out;
}

function compile(source) {
  return new Promise((resolvePromise) => {
    const started = Date.now();
    const dirP = mkdtemp(join(tmpdir(), 'tandem-playground-'));
    dirP.then((dir) => {
      const src = join(dir, 'program.tdm');
      const out = join(dir, 'program.wasm');
      writeFile(src, source).then(() => {
        execFile(bin, ['wasm', src, '-o', out], {
          cwd: root,
          timeout: 30000,
          maxBuffer: 4 * 1024 * 1024,
          env: process.env,
        }, async (err, stdout, stderr) => {
          let result;
          try {
            if (err) {
              result = { ok: false, error: (stderr || stdout || String(err.message)).trim() };
            } else {
              const wasm = await readFile(out);
              result = { ok: true, wasm: wasm.toString('base64'), ms: Date.now() - started };
            }
          } catch (e) {
            result = { ok: false, error: String(e.message || e) };
          }
          await rm(dir, { recursive: true, force: true });
          resolvePromise(result);
        });
      }).catch((e) => resolvePromise({ ok: false, error: String(e.message || e) }));
    });
  });
}

const server = createServer(async (req, res) => {
  try {
    if (req.method === 'POST' && req.url === '/compile') {
      let body = '';
      for await (const chunk of req) {
        body += chunk;
        if (body.length > maxSource * 2) { res.writeHead(413); res.end('too large'); return; }
      }
      let source = '';
      try { source = JSON.parse(body).source || ''; } catch {}
      if (typeof source !== 'string' || source.length > maxSource) {
        res.writeHead(400, { 'content-type': 'application/json' });
        res.end(JSON.stringify({ ok: false, error: 'source is missing or too large' }));
        return;
      }
      const result = await compile(source);
      res.writeHead(200, { 'content-type': 'application/json' });
      res.end(JSON.stringify(result));
      return;
    }
    if (req.method === 'GET' && req.url === '/stream') {
      res.writeHead(200, { 'content-type': 'text/plain; charset=utf-8' });
      const piece = 'x'.repeat(16384);
      for (let i = 0; i < 8; i++) {
        res.write(piece);
        await new Promise((resolve) => setTimeout(resolve, 2));
      }
      res.end();
      return;
    }
    if (req.method === 'GET' && req.url === '/hello') {
      res.writeHead(200, { 'content-type': 'text/plain; charset=utf-8' });
      res.end('hello from the playground');
      return;
    }
    if (req.method === 'POST' && req.url === '/echo') {
      let echo = '';
      for await (const chunk of req) echo += chunk;
      res.writeHead(200, { 'content-type': 'text/plain; charset=utf-8' });
      res.end('echo:' + echo);
      return;
    }
    if (req.method === 'GET' && req.url === '/examples.json') {
      res.writeHead(200, { 'content-type': 'application/json' });
      res.end(JSON.stringify(await examples()));
      return;
    }
    const path = req.url === '/' ? '/index.html' : req.url.split('?')[0];
    if (path.includes('..')) { res.writeHead(400); res.end(); return; }
    const file = join(here, path);
    const body = await readFile(file);
    res.writeHead(200, { 'content-type': mime[extname(file)] || 'application/octet-stream' });
    res.end(body);
  } catch {
    res.writeHead(404, { 'content-type': 'text/plain' });
    res.end('not found');
  }
});

server.listen(port, '127.0.0.1', () => {
  console.log(`tandem playground: http://127.0.0.1:${port}`);
});
