// The receiver register's own controls.
//
// tests/receivers.mjs is a reader, and a reader is code under test: it has to be
// shown catching each break it claims to catch, by name. This makes a copy of
// every file the register reads, breaks it once per site, and requires the
// register to name the member and the site it is reporting.
//
//   node tests/receivers-selftest.mjs [root]
//
// Exit 0 when every control is caught, 1 with the uncaught ones listed. Five
// controls: the copy unbroken, a compiler name with no row in the runtime's
// table, a row whose id the family predicate does not route, an id nothing
// dispatches, and a row the runtime answers that no typed program can reach.
//
// The fourth control is the one this register found in the tree: `toSorted` was
// in the compiler's table, in the runtime's, routed, and answered -- every site
// but one -- and a call through a run-time-typed receiver still failed, because
// the predicate is what decides whether tandem_method_call is reached at all.

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { execFileSync } from 'node:child_process';

const root = path.resolve(process.argv[2] || '.');
const copyFiles = [
  'compiler/builtins.c',
  'runtime/builtins.c',
  'runtime/core.c',
  'runtime/tandem.h',
  'runtime/hostmethods.h',
];

const work = fs.mkdtempSync(path.join(os.tmpdir(), 'receivers-'));
const copy = () => {
  for (const rel of copyFiles) {
    const to = path.join(work, rel);
    fs.mkdirSync(path.dirname(to), { recursive: true });
    fs.copyFileSync(path.join(root, rel), to);
  }
};
const edit = (rel, fn) => {
  const p = path.join(work, rel);
  const before = fs.readFileSync(p, 'utf8');
  const after = fn(before);
  if (after === before) throw new Error(`receivers-selftest: the edit to ${rel} changed nothing`);
  fs.writeFileSync(p, after);
};
const restore = (rel) => fs.copyFileSync(path.join(root, rel), path.join(work, rel));

const register = () => {
  try {
    return {
      code: 0,
      out: execFileSync(process.execPath, [path.join(root, 'tests/receivers.mjs'), work], {
        encoding: 'utf8',
        stdio: ['ignore', 'pipe', 'pipe'],
      }),
    };
  } catch (e) {
    return { code: e.status ?? 1, out: `${e.stdout ?? ''}${e.stderr ?? ''}` };
  }
};

const controls = [];
const control = (name, expect, mutate, reset) => controls.push({ name, expect, mutate, reset });

control('receivers-copy', null, () => {});

// 1. A name the compiler's table has and the runtime's name table does not: the
//    shape that answered "array has no method 'toSorted'".
control(
  'receivers-catches-missing-row',
  /array#toSorted: the compiler's table has it and runtime\/core\.c arr_methods does not/,
  () =>
    edit('runtime/core.c', (s) =>
      s.replace('{"toSorted", M_ARR_TOSORTED},\n', ''),
    ),
  () => restore('runtime/core.c'),
);

// 2. A row whose id the family predicate does not route: in the table, and the
//    worse sentence -- "unknown method" -- when it is called.
control(
  'receivers-catches-unrouted',
  /array#toSorted: M_ARR_TOSORTED is \d+ and method_is_arr does not route it/,
  () =>
    edit('runtime/tandem.h', (s) =>
      s.replace(
        '(id >= M_ARR_TOSORTED && id <= M_ARR_TOLOCALESTRING)',
        '(id >= M_ARR_LASTINDEXOF && id <= M_ARR_TOREVERSED)',
      ),
    ),
  () => restore('runtime/tandem.h'),
);

// 3. An id in the table and routed, with no dispatcher arm: the call reaches the
//    array dispatcher and falls through its default.
control(
  'receivers-catches-undispatched',
  /array#with: nothing in runtime\/builtins\.c answers M_ARR_WITH/,
  () => edit('runtime/builtins.c', (s) => s.replace('case M_ARR_WITH:', 'case M_ARR_COPYWITHIN:')),
  () => restore('runtime/builtins.c'),
);

// 4. The reverse direction: a name the door answers and no typed program can
//    reach, which is how a table and its compiler grow apart.
control(
  'receivers-catches-compilerless-row',
  /array#toUppercase: runtime\/core\.c arr_methods answers a name the compiler's ARR_METHODS does not/,
  () =>
    edit('runtime/core.c', (s) =>
      s.replace('{"toReversed", M_ARR_TOREVERSED},', '{"toReversed", M_ARR_TOREVERSED}, {"toUppercase", M_ARR_TOREVERSED},'),
    ),
  () => restore('runtime/core.c'),
);

copy();
let failed = 0;
for (const c of controls) {
  c.mutate();
  const r = register();
  const caught = c.expect === null ? r.code === 0 : r.code !== 0 && c.expect.test(r.out);
  if (caught) {
    console.log(`ok    ${c.name}`);
  } else {
    failed++;
    console.log(`FAIL  ${c.name}`);
    console.log(`      ${c.expect === null ? 'the copy did not pass' : `expected ${c.expect}, got:`}`);
    for (const line of r.out.trim().split('\n').slice(0, 4)) console.log(`        ${line}`);
  }
  c.reset?.();
}

fs.rmSync(work, { recursive: true, force: true });
if (failed) {
  console.log(`\n${controls.length - failed}/${controls.length} controls caught the break`);
  process.exit(1);
}
console.log(`\n${controls.length}/${controls.length} controls caught the break`);
