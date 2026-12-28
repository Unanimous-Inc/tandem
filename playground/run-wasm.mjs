// Runs a compiled Tandem wasm module with the same WASI shim the page uses,
// for checking a build from the command line:
//
//   node playground/run-wasm.mjs /tmp/hello.wasm [program args...]

import { readFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { runWasm } from './wasi-shim.js';

const path = process.argv[2];
if (!path) {
  console.error('usage: node playground/run-wasm.mjs <module.wasm>');
  process.exit(2);
}
const bytes = await readFile(path);
const programArgs = process.argv.slice(3);
const W = process.stdout.write.bind(process.stdout);
const E = process.stderr.write.bind(process.stderr);
// The fetch bridge needs an origin for relative URLs; this is the same fixed
// response the playground server serves at /hello.
const hello = createServer(async (req, res) => {
  if (req.url === '/stream') {
    res.writeHead(200, { 'content-type': 'text/plain; charset=utf-8' });
    const piece = 'x'.repeat(16384);
    for (let i = 0; i < 8; i++) {
      res.write(piece);
      await new Promise((resolve) => setTimeout(resolve, 2));
    }
    res.end();
  } else if (req.url === '/hello') {
    res.writeHead(200, { 'content-type': 'text/plain; charset=utf-8' });
    res.end('hello from the playground');
  } else if (req.url === '/echo') {
    let body = '';
    for await (const chunk of req) body += chunk;
    res.writeHead(200, { 'content-type': 'text/plain; charset=utf-8' });
    res.end('echo:' + body);
  } else {
    res.writeHead(404, { 'content-type': 'text/plain; charset=utf-8' });
    res.end('not found');
  }
});
await new Promise((resolve) => hello.listen(0, '127.0.0.1', resolve));
const origin = `http://127.0.0.1:${hello.address().port}`;
let code = 1;
try {
  code = await runWasm(bytes, {
    origin,
    args: programArgs,
    onOutput(text, isError) {
      (isError ? E : W)(text);
    },
  });
} finally {
  hello.close();
}
process.exitCode = code;
