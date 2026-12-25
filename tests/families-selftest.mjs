// The family register's own controls.
//
// tests/hostfamilies.mjs is a reader, and a reader is code under test: it has to
// be shown catching each break it claims to catch, by name. This makes a copy of
// every file the register reads, breaks it once per site, and requires the
// register to name the family and the site it is reporting.
//
//   node tests/families-selftest.mjs [root]
//
// Exit 0 when every control is caught, 1 with the uncaught ones listed. Seven
// controls: the copy unbroken, a family with no id in the manifest, a family no
// dispatcher answers, a family the router dispatches without either mirror
// knowing it, a family answered under another family's name, a family that owns
// a host object no document names, and a family-shaped pair of bounds with
// inverted ids.

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { execFileSync } from 'node:child_process';

const root = path.resolve(process.argv[2] || '.');
const copyFiles = [
  'SPEC.md',
  'README.md',
  'tests/hostids.txt',
  'tests/family-exempt.txt',
  'tests/hostids.c',
  'compiler/builtins.c',
  'runtime/builtins.c',
  'runtime/tandem.h',
  'runtime/hostmethods.h',
  ...fs.readdirSync(path.join(root, 'runtime')).filter((f) => f.endsWith('.c') || f.endsWith('.h')).map((f) => `runtime/${f}`),
  ...fs.readdirSync(path.join(root, 'docs')).filter((f) => f.endsWith('.md')).map((f) => `docs/${f}`),
];
const unique = [...new Set(copyFiles)];

const work = fs.mkdtempSync(path.join(os.tmpdir(), 'families-'));
const copy = () => {
  for (const rel of unique) {
    const to = path.join(work, rel);
    fs.mkdirSync(path.dirname(to), { recursive: true });
    fs.copyFileSync(path.join(root, rel), to);
  }
};
const edit = (rel, fn) => {
  const p = path.join(work, rel);
  fs.writeFileSync(p, fn(fs.readFileSync(p, 'utf8')));
};
const restore = (rel) => fs.copyFileSync(path.join(root, rel), path.join(work, rel));

// The register, run against the copy. It exits 1 on findings, and its findings are
// what a control reads.
const register = () => {
  try {
    return { code: 0, out: execFileSync(process.execPath, [path.join(root, 'tests/hostfamilies.mjs'), work], { encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe'] }) };
  } catch (e) {
    return { code: e.status ?? 1, out: `${e.stdout ?? ''}${e.stderr ?? ''}` };
  }
};

const controls = [];
const control = (name, expect, mutate, reset) => controls.push({ name, expect, mutate, reset });

// A fake family, declared the way a real one is: bound defines plus two members
// inserted into the X list, and nothing else changed. Its id slot (2100) is above
// every family in use, so it collides with nothing.
const addFamily = () => {
  edit('runtime/hostmethods.h', (s) =>
    s
      .replace(
        /^(\s+X\(M_TUI_RESTORE, 1313\))/m,
        '    X(M_FAKE2_ONE, 2100) \\\n    X(M_FAKE2_TWO, 2101) \\\n$1',
      )
      .concat('\n#define M_FAKE2_MIN 2100\n#define M_FAKE2_MAX 2199\n'),
  );
};
const dropFamily = () => restore('runtime/hostmethods.h');

control('families-copy', null, () => {});

control(
  'families-catches-unmanifested',
  /manifest: M_FAKE2 has 2 member\(s\) with no id in tests\/hostids\.txt: M_FAKE2_ONE, M_FAKE2_TWO/,
  addFamily,
  dropFamily,
);

control(
  'families-catches-unrouted',
  /routing: M_FAKE2 answers nothing/,
  addFamily,
  dropFamily,
);

control(
  'families-catches-mirror',
  /mirror: runtime\/tandem\.h method_is_host lacks M_FAKE2's range/,
  () => {
    addFamily();
    edit('tests/hostids.txt', (s) => `${s}\nM_FAKE2_ONE 2100\nM_FAKE2_TWO 2101\n`);
    edit('runtime/builtins.c', (s) =>
      s.replace(
        /(\n\s*if \(id >= M_DNS_MIN)/,
        '\n    if (id >= M_FAKE2_MIN && id <= M_FAKE2_MAX) return tandem_net_method(recv, id, argc, a);$1',
      ),
    );
  },
  () => {
    dropFamily();
    restore('tests/hostids.txt');
    restore('runtime/builtins.c');
  },
);

control(
  'families-catches-stranger-dispatcher',
  /router name: M_FAKE2 is answered by net/,
  () => {
    addFamily();
    edit('tests/hostids.txt', (s) => `${s}\nM_FAKE2_ONE 2100\nM_FAKE2_TWO 2101\n`);
    edit('runtime/builtins.c', (s) =>
      s.replace(
        /(\n\s*if \(id >= M_DNS_MIN)/,
        '\n    if (id >= M_FAKE2_MIN && id <= M_FAKE2_MAX) return tandem_net_method(recv, id, argc, a);$1',
      ),
    );
  },
  () => {
    dropFamily();
    restore('tests/hostids.txt');
    restore('runtime/builtins.c');
  },
);

control(
  'families-catches-undocumented',
  /docs: no document calls a method of M_STREAM's host object \(stream\)/,
  () => {
    for (const f of ['SPEC.md', 'README.md', ...fs.readdirSync(path.join(work, 'docs')).map((n) => `docs/${n}`)]) {
      const p = path.join(work, f);
      fs.writeFileSync(p, fs.readFileSync(p, 'utf8').replace(/(^|[^A-Za-z0-9_])stream\.[A-Za-z_][A-Za-z0-9_]*\(/g, '$1aStreamCall('));
    }
  },
  () => {
    restore('SPEC.md');
    restore('README.md');
    for (const f of fs.readdirSync(path.join(root, 'docs')).filter((n) => n.endsWith('.md'))) restore(`docs/${f}`);
  },
);

// A real family that loses its router arm: the reachability half, from the
// register's side. `M_NET2` is dispatched by a range in runtime/builtins.c, and
// removing that one arm must red it by name rather than by member.
control(
  'families-catches-lost-arm',
  /routing: M_NET2 answers nothing/,
  () => {
    // Empty the arm rather than delete the line: the branch is one of two
    // ranges chained by `||`, so deleting the line would leave a dangling
    // operator and the register would be reading a broken file, not a broken
    // route.
    edit('runtime/builtins.c', (s) =>
      s.replace(/id >= M_NET2_MIN && id <= M_NET2_MAX/, 'id >= M_NET2_MAX && id <= M_NET2_MIN'),
    );
  },
  () => restore('runtime/builtins.c'),
);

control(
  'families-catches-inverted-bounds',
  /enum: M_FAKE2_MIN is 2199 and M_FAKE2_MAX is 2100/,
  () => {
    edit('runtime/hostmethods.h', (s) => s.concat('\n#define M_FAKE2_MIN 2199\n#define M_FAKE2_MAX 2100\n'));
  },
  dropFamily,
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
