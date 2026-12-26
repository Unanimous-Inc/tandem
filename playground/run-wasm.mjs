// Runs a compiled Tandem wasm module with the same WASI shim the page uses,
// for checking a build from the command line:
//
//   node playground/run-wasm.mjs /tmp/hello.wasm

import { readFile } from 'node:fs/promises';
import { runWasm } from './wasi-shim.js';

const path = process.argv[2];
if (!path) {
  console.error('usage: node playground/run-wasm.mjs <module.wasm>');
  process.exit(2);
}
const bytes = await readFile(path);
const W = process.stdout.write.bind(process.stdout);
const E = process.stderr.write.bind(process.stderr);
const code = await runWasm(bytes, {
  onOutput(text, isError) {
    (isError ? E : W)(text);
  },
});
process.exitCode = code;
