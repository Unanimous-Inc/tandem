#!/usr/bin/env bun
// Unit checks for the browser Tandem runner behind /playground.
//
//   bun scripts/test-playground.mjs
//
// The two fixtures in tests/playground/ have expected output recorded from the
// native compiler (`bin/tandem run`), so a drift in the interpreter shows up as
// a diff instead of a remembered expectation. Set TANDEM_BIN to also run the
// fixtures through the native compiler.

import { existsSync, readFileSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { runTandem } from '../src/lib/tandem/run.js';
import { examples } from '../src/lib/tandem/examples.js';

const here = dirname(fileURLToPath(import.meta.url));
const site = resolve(here, '..');
const failures = [];
const fail = (message) => {
  failures.push(message);
  console.error(`FAIL ${message}`);
};
const ok = (name) => console.log(`ok   ${name}`);

const expectEqual = (name, actual, expected) => {
  if (actual !== expected) {
    fail(`${name}\n  expected: ${JSON.stringify(expected)}\n  actual:   ${JSON.stringify(actual)}`);
    return false;
  }
  ok(name);
  return true;
};

// Examples shown in the editor.
const expectedExamples = {
  hello: { stdout: 'Hello, Tandem — from your browser!\n', stderr: '', exitCode: 0 },
  core: {
    stdout: [
      'numbers: 14 3.5 9',
      'strings: 6 TANDEM T',
      'array: 6 4 3-1-4-1-5-9',
      'map: 36 true 2',
      'class: 3 4 5',
      'caught: something failed',
      'fib(20): 6765',
      '',
    ].join('\n'),
    stderr: '',
    exitCode: 0,
  },
  collections: {
    stdout: [
      'squares: 1, 4, 9, 16, 25',
      'even: 4, 16',
      'sum: 15',
      'counter: 11 12 13',
      'odd total: 25',
      'cell 1',
      'cell 2',
      '',
    ].join('\n'),
    stderr: '',
    exitCode: 0,
  },
  classes: {
    stdout: [
      '[rect]: 12! shapes: 1',
      '[box] true',
      'caught NotFound /etc/motd',
      'NotFound: no such file: /etc/motd',
      'always runs',
      '',
    ].join('\n'),
    stderr: '',
    exitCode: 0,
  },
  toon: {
    stdout: [
      '[2]{sku,qty,price}:',
      '  A1,2,9.99',
      '  B2,1,14.5',
      'row 1: B2 1 14.5',
      'json: [{"sku":"A1","qty":2,"price":9.99},{"sku":"B2","qty":1,"price":14.5}]',
      '',
    ].join('\n'),
    stderr: '',
    exitCode: 0,
  },
  errors: { stdout: 'about to fail\n', stderr: 'Error: boom\n', exitCode: 1 },
};

for (const example of examples) {
  const expected = expectedExamples[example.id];
  if (!expected) {
    fail(`example ${example.id}: no expected output recorded`);
    continue;
  }
  const result = runTandem(example.source);
  expectEqual(`example ${example.id}: stdout`, result.stdout, expected.stdout);
  expectEqual(`example ${example.id}: stderr`, result.stderr, expected.stderr);
  expectEqual(`example ${example.id}: exit code`, result.exitCode, expected.exitCode);
}

// Differential fixtures: expected output is the native compiler's.
for (const fixture of ['language-core', 'language-advanced']) {
  const source = readFileSync(join(site, 'tests/playground', `${fixture}.tdm`), 'utf8');
  const expected = readFileSync(join(site, 'tests/playground', `${fixture}.out`), 'utf8');
  const result = runTandem(source);
  expectEqual(`fixture ${fixture}: stdout matches native`, result.stdout, expected);
  expectEqual(`fixture ${fixture}: exit code`, result.exitCode, 0);
  if (result.stderr) fail(`fixture ${fixture}: unexpected stderr ${JSON.stringify(result.stderr)}`);
  if (process.env.TANDEM_BIN && existsSync(process.env.TANDEM_BIN)) {
    const native = spawnSync(process.env.TANDEM_BIN, ['run', join(site, 'tests/playground', `${fixture}.tdm`)], {
      encoding: 'utf8',
      timeout: 120000,
    });
    expectEqual(`fixture ${fixture}: native stdout matches the recorded file`, native.stdout, expected);
  }
}

// Unsupported surfaces report plainly instead of pretending to work.
{
  const result = runTandem('import { x } from "./y.tdm";\nprintln(x);');
  expectEqual('import is refused with an exit code', result.exitCode, 1);
  expectEqual('import refusal message', result.stderr, 'RuntimeError: module imports are not available in the browser playground\n');
}
{
  const result = runTandem('async fn f(): f64 { return 1; }\nprintln(await f());');
  expectEqual('async/await is refused', result.exitCode, 1);
  expectEqual('async refusal message', result.stderr, 'RuntimeError: async/await is not supported in the browser playground\n');
}
{
  const result = runTandem('const x = ;');
  expectEqual('syntax error exit code', result.exitCode, 1);
  if (!result.stderr.startsWith('SyntaxError:')) fail(`syntax error message: ${JSON.stringify(result.stderr)}`);
  else ok('syntax error message');
}
{
  const result = runTandem('while (true) {}', { maxSteps: 50000 });
  expectEqual('runaway loop stops with an error', result.exitCode, 1);
  if (!result.stderr.includes('execution limit reached')) fail(`runaway loop message: ${JSON.stringify(result.stderr)}`);
  else ok('runaway loop message');
}
{
  const chunks = [];
  const result = runTandem('println("a");\nprintln("b");', {
    onOutput(text, stream) {
      chunks.push([stream, text]);
    },
  });
  expectEqual('streamed output matches stdout', chunks.map(([, t]) => t).join(''), result.stdout);
  expectEqual('streamed output stream name', chunks[0]?.[0], 'stdout');
}

if (failures.length) {
  console.error(`\nFAIL: ${failures.length} playground check(s) failed.`);
  process.exit(1);
}
console.log('\nPASS: playground examples, differential fixtures and refusal checks.');
