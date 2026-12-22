// The receiver register: the language's own values, described once by the
// compiler and once by the runtime, asserted to describe the same surface.
//
// A call on a typed receiver is compiled to a direct call and never consults any
// of this. A call on a receiver whose type the checker cannot name -- a value
// that arrived as `any`, an element of a heterogeneous array, a field read out
// of JSON -- is bound by name at run time, and three descriptions have to agree
// before it answers:
//
//   runtime/core.c      the name table: which id a member name is
//   runtime/tandem.h    the family predicate: which ids tandem_method_call
//                       routes into that dispatcher at all
//   runtime/builtins.c  the dispatcher: an arm for the id
//
// A name in none of them is "Type error: array has no method 'toSorted'"; a name
// in the table but not in the predicate is the worse "Type error: unknown
// method", which says nothing about the name the program wrote. Both have
// happened: this register's first run named twelve (2025-12-22, six array
// methods, valueOf on the two primitives, the three Array statics, and the two
// names that were in the table and missing from the routing lists), and the
// comment above `method_is_str` records `toLocaleString` being added the same
// way before that.
//
// The fourth direction is checked too: a row the runtime answers and the
// compiler has never heard of is a name no typed program can reach, and the next
// person to write its typed arm would put the two descriptions further apart.
//
// Usage: node tests/receivers.mjs [root]
//
// What a name may be missing for is listed in EXEMPT below, with a reason and
// the id it is about. A name that is exempt and has since landed fails, so the
// list shrinks and never goes stale.

import fs from 'node:fs';
import path from 'node:path';

const root = path.resolve(process.argv[2] || '.');
const read = (rel) => fs.readFileSync(path.join(root, rel), 'utf8');

// A name in the compiler's table that the run-time door deliberately does not
// answer, and why. Every entry costs a sentence.
const EXEMPT = new Map([
  // Nothing here today. An entry is `<family>:<name>` -> reason.
]);

// The four families a value can be, and the Array object, which is the one host
// object in this register: it is the language's own collection and its members
// are the last five names a program reaches for through a value it did not type.
const FAMILIES = [
  { family: 'string', compiler: 'STR_METHODS', table: 'str_methods', predicate: 'method_is_str' },
  { family: 'array', compiler: 'ARR_METHODS', table: 'arr_methods', predicate: 'method_is_arr' },
  { family: 'number', compiler: 'NUM_METHODS', table: 'num_methods', predicate: 'method_is_num' },
  { family: 'boolean', compiler: 'BOOL_METHODS', table: 'bool_methods', predicate: 'method_is_bool' },
  { family: 'Array', compiler: 'ARRAY_STATIC_METHODS', table: 'array_static_methods', predicate: 'method_is_host' },
];

// ---------------------------------------------------------------------- ids

// runtime/hostmethods.h is an X-macro list plus defines that alias ranges to
// their first and last ids. An alias can disagree with the number it restates,
// which is why the tree uses aliases; here they are closed transitively so that
// `id >= M_ARR_MIN` and `id >= M_ARR_PUSH` are the same number.
const ids = new Map();
const aliasOf = new Map();
for (const line of read('runtime/hostmethods.h').split('\n')) {
  const x = line.match(/^\s*X\(\s*(M_\w+)\s*,\s*(\d+)\s*\)/);
  if (x) {
    ids.set(x[1], Number(x[2]));
    continue;
  }
  // A bound written as another macro and a bound written as a plain number are
  // both resolutions to an id; M_NET_MIN is 108 and M_ARR_MIN is M_ARR_PUSH.
  const d = line.match(/^\s*#define\s+(M_\w+)\s+(M_\w+)\s*$/);
  if (d) aliasOf.set(d[1], d[2]);
  const n = line.match(/^\s*#define\s+(M_\w+)\s+(\d+)\s*$/);
  if (n) ids.set(n[1], Number(n[2]));
}
function idOf(macro, where) {
  let name = macro;
  for (let hops = 0; hops < 8 && !ids.has(name); hops++) {
    if (!aliasOf.has(name)) throw new Error(`${where}: no id for ${macro}`);
    name = aliasOf.get(name);
  }
  if (!ids.has(name)) throw new Error(`${where}: no id for ${macro}`);
  return ids.get(name);
}

// ------------------------------------------------------- what the compiler has

function compilerTable(name) {
  const source = read('compiler/builtins.c');
  const m = source.match(new RegExp(`MethodInfo\\s+${name}\\[\\]\\s*=\\s*\\{([\\s\\S]*?)\\n\\};`));
  if (!m) throw new Error(`compiler/builtins.c: no table ${name}`);
  const rows = [];
  for (const row of m[1].matchAll(/\{\s*"([^"]+)"\s*,\s*(M_\w+)\s*,/g)) {
    rows.push({ name: row[1], macro: row[2] });
  }
  if (!rows.length) throw new Error(`compiler/builtins.c: ${name} is empty`);
  return rows;
}

// -------------------------------------------------------- what the runtime has

function runtimeTable(name) {
  const source = read('runtime/core.c');
  const m = source.match(new RegExp(`MethodName\\s+${name}\\[\\]\\s*=\\s*\\{([\\s\\S]*?)\\n\\};`));
  if (!m) throw new Error(`runtime/core.c: no table ${name}`);
  const rows = [];
  for (const row of m[1].matchAll(/\{\s*"([^"]+)"\s*,\s*(M_\w+)\s*\}/g)) {
    rows.push({ name: row[1], macro: row[2] });
  }
  if (!rows.length) throw new Error(`runtime/core.c: ${name} is empty`);
  return rows;
}

// The ids a family predicate accepts. Every term has to be one of the two
// shapes the tree uses, so a predicate written some third way fails loudly here
// rather than being read as "accepts nothing" and blamed on the members.
function predicateIds(name) {
  const header = read('runtime/tandem.h');
  const at = header.indexOf(`static inline bool ${name}(int id)`);
  if (at < 0) throw new Error(`runtime/tandem.h: no ${name}`);
  const open = header.indexOf('{', at);
  const close = header.indexOf('\n}', open);
  const body = header.slice(open + 1, close);
  const accepted = new Set();
  for (const raw of body.split('||')) {
    const term = raw
      .replace(/\/\/[^\n]*/g, '')
      .replace(/\n/g, ' ')
      .replace(/\breturn\b/g, ' ')
      .replace(/;/g, ' ')
      .trim();
    if (!term) continue;
    const range = term.match(/^\(?\s*id\s*>=\s*(M_\w+)\s*&&\s*id\s*<=\s*(M_\w+)\s*\)?$/);
    if (range) {
      const lo = idOf(range[1], name);
      const hi = idOf(range[2], name);
      for (let i = lo; i <= hi; i++) accepted.add(i);
      continue;
    }
    const single = term.match(/^\(?\s*id\s*==\s*(M_\w+)\s*\)?$/);
    if (single) {
      accepted.add(idOf(single[1], name));
      continue;
    }
    throw new Error(`runtime/tandem.h: ${name} has a term this register cannot read: ${term}`);
  }
  if (!accepted.size) throw new Error(`runtime/tandem.h: ${name} accepts nothing`);
  return accepted;
}

// The ids a dispatcher answers: a `case M_X:` or an `id == M_X` anywhere in the
// router. Coarse on purpose -- it is the arm's existence, not its body, that a
// call through the door needs, and runtime/builtins.c is the one file that
// answers these ids.
const router = read('runtime/builtins.c');
const dispatched = new Set();
for (const m of router.matchAll(/case\s+(M_\w+)\s*:/g)) dispatched.add(m[1]);
for (const m of router.matchAll(/id\s*==\s*(M_\w+)/g)) dispatched.add(m[1]);
const answersId = (macro) => dispatched.has(macro);

// ---------------------------------------------------------------- the checks

const problems = [];
const used = new Set();

for (const f of FAMILIES) {
  const compiler = compilerTable(f.compiler);
  const runtime = runtimeTable(f.table);
  const runtimeNames = new Map(runtime.map((r) => [r.name, r]));
  const routed = predicateIds(f.predicate);

  for (const row of compiler) {
    const key = `${f.family}:${row.name}`;
    if (EXEMPT.has(key)) {
      used.add(key);
      continue;
    }

    const door = runtimeNames.get(row.name);
    if (!door) {
      problems.push(
        `${f.family}#${row.name}: the compiler's table has it and runtime/core.c ${f.table} does not, ` +
          `so a call through a run-time-typed receiver stops as "has no method '${row.name}'"`,
      );
      continue;
    }
    if (door.macro !== row.macro) {
      problems.push(
        `${f.family}#${row.name}: the compiler names ${row.macro} and the runtime's table names ` +
          `${door.macro}; the two answers would differ`,
      );
    }
    const id = idOf(door.macro, key);
    if (!routed.has(id)) {
      problems.push(
        `${f.family}#${row.name}: ${door.macro} is ${id} and ${f.predicate} does not route it, so the ` +
          `call stops as "unknown method" -- the sentence that does not name the member`,
      );
    }
    if (!answersId(door.macro)) {
      problems.push(
        `${f.family}#${row.name}: nothing in runtime/builtins.c answers ${door.macro}, so the routed ` +
          `call falls through to the dispatcher's own default`,
      );
    }
  }

  // The reverse direction: a name the door answers and no typed program can
  // reach. It is not a crash, it is the beginning of a drift, and the register
  // is the cheapest place to stop it.
  const compilerNames = new Set(compiler.map((r) => r.name));
  for (const row of runtime) {
    if (compilerNames.has(row.name)) continue;
    problems.push(
      `${f.family}#${row.name}: runtime/core.c ${f.table} answers a name the compiler's ${f.compiler} ` +
        `does not carry, so no typed program can reach the member that was written for it`,
    );
  }
}

for (const key of EXEMPT.keys()) {
  if (!used.has(key)) {
    problems.push(`exemptions: ${key} is exempt and no longer describes anything -- delete the line`);
  }
}

if (problems.length) {
  for (const p of problems) console.error(`receivers: ${p}`);
  const n = problems.length;
  console.error(
    `receivers: ${n} problem(s) -- a name in the compiler's table, the runtime's table, the family ` +
      `predicate and the dispatcher is four descriptions of one surface, and they have to agree`,
  );
  process.exit(1);
}

const counts = FAMILIES.map((f) => `${f.family} ${compilerTable(f.compiler).length}`);
console.log(
  `receivers: ${counts.join(', ')} -- every name in the compiler's table is in the runtime's, ` +
    `routed by its family predicate and answered by a dispatcher arm; ` +
    `${EXEMPT.size} exempt with a reason`,
);
