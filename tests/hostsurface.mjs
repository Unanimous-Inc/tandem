// The host surface register: the docs, the manifest and the router, asserted to
// describe the same methods.
//
// Four descriptions of one surface exist in this tree and nothing until now
// compared them:
//
//   compiler/builtins.c   the member name -> id table, and the host object that
//                         owns each table (this is what the compiler emits)
//   tests/hostids.txt     the ids, in declaration order, as a promise that no
//                         number moves
//   runtime/builtins.c    the router: which dispatcher answers an id
//   README.md, docs/*.md  what a user is told exists
//
// They can disagree in three ways, and each has cost a run somewhere:
//
//   - a member the docs name and the compiler does not have (a method a user
//     cannot call),
//   - a member the compiler has and the docs never mention (a method a user
//     cannot find),
//   - an id the router lands in some other family's dispatcher, or none (a
//     call that panics "unknown host method", which is the fifth edit).
//
// `tests/hostids.c --check` asserts the third from the id side, by asking
// whether each id is named somewhere. This asks it from the surface side, by
// asking whether the *family that declares* a method is the family that answers
// it, and it adds the two directions of the documentation question.
//
// Usage: node tests/hostsurface.mjs [root]
//
// Exemptions live in tests/surface-exempt.txt, one per line:
//
//     <name> <reason>
//
// and a line without a reason is itself a failure: an exemption is a claim that
// something is deliberate, and a claim needs a sentence.

import fs from 'node:fs';
import path from 'node:path';

const root = path.resolve(process.argv[2] || '.');
const read = (rel) => fs.readFileSync(path.join(root, rel), 'utf8');

// --------------------------------------------------------------- the manifest

const manifest = read('tests/hostids.txt')
  .split('\n')
  .map((line) => line.trim())
  .filter((line) => line && !line.startsWith('#'))
  .map((line) => {
    const [macro, id] = line.split(/\s+/);
    return { macro, id: Number(id) };
  });

// ------------------------------------------------- the compiler's own surface

const compiler = read('compiler/builtins.c');

// Which table declares which member, and with which id.
const tables = new Map();
for (const m of compiler.matchAll(/(?:static const MethodInfo|const MethodInfo)\s+(\w+)\[\]\s*=\s*\{([\s\S]*?)\n\};/g)) {
  const [, table, body] = m;
  const rows = [];
  for (const row of body.matchAll(/\{\s*"([^"]+)"\s*,\s*(M_\w+)\s*,/g)) {
    rows.push({ member: row[1], macro: row[2] });
  }
  tables.set(table, rows);
}

// Which host object owns which table. `{"http", HOST_HTTP, HTTP_METHODS, ...}`.
const families = new Map();
for (const m of compiler.matchAll(/\{\s*"([A-Za-z]+)"\s*,\s*(HOST_\w+)\s*,\s*(\w+)\s*,/g)) {
  const [, object, , table] = m;
  if (tables.has(table)) families.set(table, object);
}

// Every member the compiler can emit, with the family that owns it.
//
// A range bound is often a `#define` alias rather than an X-macro entry --
// `M_STREAM_MIN` is `1160`, and it is a define -- so the map is closed
// transitively over runtime/hostmethods.h's own aliases before any range is
// compared. Reading a missing alias as -1 turns a range into "everything up to
// its top", which reads as every method being routed to the wrong family.
const members = new Map(); // "family.member" -> {family, table, member, macro, id}
const hostmethodsH = read('runtime/hostmethods.h');
const idOf = new Map(manifest.map((e) => [e.macro, e.id]));
for (let pass = 0; pass < 4; pass++) {
  for (const m of hostmethodsH.matchAll(/^#define\s+(M_\w+)\s+(M_\w+|\d+)\s*$/gm)) {
    const [, alias, target] = m;
    if (idOf.has(alias)) continue;
    const value = /^\d+$/.test(target) ? Number(target) : idOf.get(target);
    if (value !== undefined) idOf.set(alias, value);
  }
}
for (const [table, rows] of tables) {
  const family = families.get(table);
  if (!family) continue;
  for (const row of rows) {
    if (!row.macro.startsWith('M_')) continue;
    const id = idOf.get(row.macro);
    members.set(`${family}.${row.member}`, {
      family, table, member: row.member, macro: row.macro,
      id: id === undefined ? null : id,
    });
  }
}

// ---------------------------------------------------------------- the router

const runtime = read('runtime/builtins.c');
// The dispatch chains, each an `if (…) return tandem_<family>_method(…)`. The
// condition is read from the `if` forward with its parentheses balanced, because
// a condition that chains two ranges nests them.
const router = []; // {branch, ranges: [[minMacro,maxMacro]], named: [macro]}
for (const m of runtime.matchAll(/\bif\s*\(/g)) {
  const open = runtime.indexOf('(', m.index);
  let depth = 0;
  let close = -1;
  for (let i = open; i < runtime.length; i++) {
    if (runtime[i] === '(') depth++;
    else if (runtime[i] === ')' && --depth === 0) { close = i; break; }
  }
  if (close < 0) continue;
  const after = runtime.slice(close + 1, close + 400);
  const call = after.match(/^\s*return\s+tandem_(\w+)_method\s*\(/);
  if (!call) continue;
  const condition = runtime.slice(open + 1, close);
  const ranges = [...condition.matchAll(/id\s*>=\s*(M_\w+)\s*&&\s*id\s*<=\s*(M_\w+)/g)]
    .map((r) => [r[1], r[2]]);
  const named = [...condition.matchAll(/id\s*==\s*(M_\w+)/g)].map((n) => n[1]);
  if (ranges.length || named.length) router.push({ branch: call[1], ranges, named });
}

// The ids the host switch handles itself, one `case` label at a time.
const inlineCases = new Set([...runtime.matchAll(/case\s+(M_\w+):/g)].map((m) => m[1]));

// The two hand-written mirror lists, compared against the router below.
const rangeList = (text) =>
  [...text.matchAll(/id\s*>=\s*(M_\w+)\s*&&\s*id\s*<=\s*(M_\w+)/g)].map((m) => `${m[1]}..${m[2]}`);

const methodIsHost = read('runtime/tandem.h');
const tandemH = methodIsHost.slice(methodIsHost.indexOf('method_is_host'));
const mirrorHost = new Set(rangeList(tandemH.slice(0, tandemH.indexOf('method_is_regex'))));
const hostidsC = read('tests/hostids.c');
const mirrorFamily = new Set(
  rangeList(hostidsC.slice(hostidsC.indexOf('in_family_range'), hostidsC.indexOf('static char *slurp'))),
);
const routerRanges = new Set(router.flatMap((r) => r.ranges.map(([a, b]) => `${a}..${b}`)));

// ------------------------------------------------------------------- the docs

const docFiles = ['SPEC.md', 'README.md', ...fs
  .readdirSync(path.join(root, 'docs'))
  .filter((f) => f.endsWith('.md'))
  .sort()
  .map((f) => path.join('docs', f))];
const docs = new Map(docFiles.map((f) => [f, read(f)]));
const allDocs = [...docs.values()].join('\n');

// Where a member is mentioned, by whole word, in any document.
const mentions = (name) => {
  const re = new RegExp(`(^|[^A-Za-z0-9_])${name.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')}([^A-Za-z0-9_]|$)`);
  for (const [file, text] of docs) if (re.test(text)) return file;
  return null;
};

// What the documents claim exists: `family.member` inside a code span or a
// fenced block. A bare `member` is not a claim about a family, so it is left to
// the other direction, which asks about names the compiler has.
const documented = new Map(); // "family.member" -> first file
const familyNames = new Set(families.values());
for (const [file, text] of docs) {
  // Only the call form is a claim about a method: `fs.readFile(…)` says a method
  // exists, while `fs.O_RDONLY` names a constant and `os.platform` a property,
  // and those belong to their own lists rather than to this one.
  for (const m of text.matchAll(/`([A-Za-z]+)\.([A-Za-z_][A-Za-z0-9_]*)\(/g)) {
    const [, family, member] = m;
    if (!familyNames.has(family)) continue;
    const key = `${family}.${member}`;
    if (!documented.has(key)) documented.set(key, file);
  }
}

// --------------------------------------------------------------- exemptions

const exemptPath = 'tests/surface-exempt.txt';
const exempt = new Map(); // name -> reason
const exemptProblems = [];
if (fs.existsSync(path.join(root, exemptPath))) {
  for (const line of read(exemptPath).split('\n')) {
    if (!line.trim() || line.trim().startsWith('#')) continue;
    const m = line.match(/^(\S+)\s+(.+)$/);
    if (!m) exemptProblems.push(line.trim());
    else exempt.set(m[1], m[2].trim());
  }
}

// ------------------------------------------------------------------- verdicts

const problems = [];
const used = new Set();
// A name is exempt when its own line is, when its family's line is (`fs.*`), or
// when a bare-member line is. Whichever matched is marked used, so a family-wide
// exemption that stops hiding anything is reported as stale too.
const exempted = (name, allowFamily = true) => {
  const family = allowFamily && name.includes('.') ? `${name.split('.')[0]}.*` : null;
  const bare = name.includes('.') ? name.split('.')[1] : name;
  for (const key of [name, family, bare]) {
    if (key && exempt.has(key)) {
      used.add(key);
      return true;
    }
  }
  return false;
};

// 1. Every member the compiler has is documented (or exempted with a reason).
const undocumented = [];
for (const [name, info] of members) {
  if (mentions(info.member)) continue;
  if (exempted(name)) continue;
  undocumented.push(name);
}
if (undocumented.length) {
  problems.push(
    `documented: ${undocumented.length} member(s) the compiler has and no document names: ` +
      undocumented.slice(0, 12).join(', ') +
      (undocumented.length > 12 ? `, and ${undocumented.length - 12} more` : '') +
      ' -- name it in README.md or docs/, or add it to ' + exemptPath + ' with a reason',
  );
}

// 2. Every member a document names exists in the compiler.
const absent = [];
for (const [name, file] of documented) {
  if (members.has(name)) continue;
  // A family-wide exemption covers names nobody wrote down; it never covers a
  // document claiming a method exists, because that claim is always specific.
  if (exempted(name, false)) continue;
  absent.push(`${name} (${file})`);
}
if (absent.length) {
  problems.push(
    `documented: ${absent.length} method(s) a document names and the compiler does not have: ` +
      absent.slice(0, 12).join(', ') +
      (absent.length > 12 ? `, and ${absent.length - 12} more` : ''),
  );
}

// 3. Every member's id is routed, by the family that declares it.
const misrouted = [];
const unrouted = [];
const uncovered = [];
for (const [name, info] of members) {
  if (info.id === null) {
    uncovered.push(`${name} (${info.macro} is not in ${exemptPath.replace('surface-exempt.txt', 'hostids.txt')})`);
    continue;
  }
  if (inlineCases.has(info.macro)) continue; // the host switch answers it itself
  const branch = router.find(
    (r) => r.named.includes(info.macro) ||
      r.ranges.some(([a, b]) => info.id >= (idOf.get(a) ?? -1) && info.id <= (idOf.get(b) ?? -1)),
  );
  if (!branch) {
    if (exempted(name)) continue;
    unrouted.push(name);
    continue;
  }
  const expected = info.family.toLowerCase();
  if (branch.branch !== expected && !exempted(name)) {
    misrouted.push(`${name} -> ${branch.branch} (declared by ${info.family})`);
  }
}
if (uncovered.length) {
  problems.push(
    `manifest: ${uncovered.length} member(s) whose id macro is not in tests/hostids.txt: ` +
      uncovered.slice(0, 8).join(', '),
  );
}
if (unrouted.length) {
  problems.push(
    `routing: ${unrouted.length} method(s) no dispatcher answers -- the host switch would panic ` +
      `"unknown host method": ${unrouted.slice(0, 12).join(', ')}`,
  );
}
if (misrouted.length) {
  problems.push(
    `routing: ${misrouted.length} method(s) answered by another family's dispatcher: ` +
      misrouted.slice(0, 12).join(', '),
  );
}

// 4. The two hand-written mirror lists agree with the router.
//
// `method_is_host` decides whether a run-time-typed receiver can bind an id at
// all, so every range the router dispatches by has to be in it. `in_family_range`
// decides whether the id guard demands a literal name in builtins.c, so it has to
// know every range-routed family too -- and it may not name a range the router
// does not dispatch, which is a stale entry the next family will inherit.
//
// The reverse direction is deliberately not asserted for `method_is_host`: it
// lists the families the host switch answers itself (crypto2, obj2, url2 and the
// rest), which are not router ranges at all.
for (const [label, set] of [
  ['runtime/tandem.h method_is_host', mirrorHost],
  ['tests/hostids.c in_family_range', mirrorFamily],
]) {
  const missing = [...routerRanges].filter((r) => !set.has(r));
  if (missing.length) {
    problems.push(
      `mirror: ${label} lacks a range the router dispatches by: ${missing.join(', ')} -- ` +
        'the id is routed and the list does not know it',
    );
  }
}
const staleMirror = [...mirrorFamily].filter((r) => !routerRanges.has(r));
if (staleMirror.length) {
  problems.push(
    `mirror: tests/hostids.c in_family_range names range(s) the router does not dispatch: ` +
      `${staleMirror.join(', ')}`,
  );
}

// 5. An exemption without a reason is not an exemption.
if (exemptProblems.length) {
  problems.push(
    `exemptions: ${exemptProblems.length} line(s) in ${exemptPath} name no reason: ` +
      exemptProblems.slice(0, 5).join(' | '),
  );
}
const stale = [...exempt.keys()].filter((k) => !used.has(k));
if (stale.length) {
  problems.push(
    `exemptions: ${stale.length} exemption(s) no longer describe anything (the name is documented ` +
      `or the method is gone): ${stale.join(', ')} -- delete the line`,
  );
}

if (problems.length) {
  for (const p of problems) console.error(`hostsurface: ${p}`);
  process.exit(1);
}

const docCount = [...members.keys()].filter((n) => mentions(members.get(n).member)).length;
console.log(
  `hostsurface: ${members.size} methods over ${families.size} host objects, ` +
    `${manifest.length} ids; ${docCount} documented, ${exempt.size} exempt with a reason, ` +
    `${routerRanges.size} routed ranges mirrored in both lists`,
);
