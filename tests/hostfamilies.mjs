// The host family register: every family the id enum declares is whole.
//
// Adding a host method is five edits, and adding a *family* is the same five
// places plus a sixth question nobody asked before this file: does the family
// answer anything at all? The surface register (tests/hostsurface.mjs) compares
// four descriptions of the *members*; it cannot see a family with no members in
// a table, and it says nothing about a family whose members nobody dispatches.
// This asks the family-shaped questions instead:
//
//   runtime/hostmethods.h   the enum: a family is `M_<FAM>_MIN` .. `M_<FAM>_MAX`
//   tests/hostids.txt       the id promise: every method macro has a number
//   runtime/builtins.c      the router (`if (id >= A && id <= B) return
//                           tandem_<name>_method(...)`) and the host switch
//                           (`case M_X:`), which between them answer every method
//   runtime/tandem.h        method_is_host: can a run-time-typed receiver bind
//                           this id at all
//   tests/hostids.c         in_family_range: must the analyser demand a literal
//                           name for this id
//   README.md, docs/*.md    what a user is told exists
//
// What is asserted, per family:
//
//   1. its bounds resolve and are ordered (an inverted pair is not a family)
//   2. its id range does not overlap another family's
//   3. every member has an id in tests/hostids.txt
//   4. every member is answered by a router range, a named router id or a switch
//      case -- a family that answers nothing is #525's shape
//   5. one dispatcher answers it, and that dispatcher's name comes from the
//      family's own name (net2 is answered by tandem_net_method, not by http's)
//   6. a family the router answers by range is in method_is_host and
//      in_family_range, because a rounted id that either list does not know
//      fails the bind guard or the literal-name guard
//   7. a family that owns a host object is named by some document
//
// Anything deliberately otherwise goes in tests/family-exempt.txt:
//
//     <site>:<FAMILY> <reason>
//
// with site one of enum, manifest, routing, mirror, docs. A line with no reason
// fails, and a line that no longer describes anything fails, for the same reason
// the surface register's exemptions do: an exemption is a claim, and a claim
// needs a sentence.
//
// Usage: node tests/hostfamilies.mjs [root]

import fs from 'node:fs';
import path from 'node:path';

const root = path.resolve(process.argv[2] || '.');
const read = (rel) => fs.readFileSync(path.join(root, rel), 'utf8');
const problems = [];

// ------------------------------------------------------------------ the enum

const hostmethods = read('runtime/hostmethods.h');

// The X-macro list is the declaration order and the ids, together.
const members = []; // {macro, id}
for (const m of hostmethods.matchAll(/^\s+X\((M_\w+),\s*(\d+)\)/gm)) {
  members.push({ macro: m[1], id: Number(m[2]) });
}
const idOf = new Map(members.map((m) => [m.macro, m.id]));

// A bound is often a `#define` alias rather than an X entry (`M_HOST4_MIN` is
// `M_DATE_PARSE`), so close the alias map over hostmethods.h before asking any
// range question. Reading a missing bound as -1 would turn a range into
// "everything up to its top".
const defines = new Map();
for (const m of hostmethods.matchAll(/^#define\s+(M_\w+)\s+(\S+)\s*$/gm)) {
  defines.set(m[1], m[2]);
}
const boundId = (macro, depth = 0) => {
  if (idOf.has(macro)) return idOf.get(macro);
  if (depth > 8 || !defines.has(macro)) return null;
  const target = defines.get(macro);
  if (/^\d+$/.test(target)) return Number(target);
  return boundId(target, depth + 1);
};

// Every name that has both a _MIN and a _MAX. Most are families; one is not --
// `M_MATH_MIN` and `M_MATH_MAX` are the methods `Math.min` and `Math.max`, and
// their ids are inverted as bounds. That is reported rather than skipped,
// because it is exactly the collision a family-shaped name invites.
const boundNames = new Set();
for (const macro of [...idOf.keys(), ...defines.keys()]) {
  const m = macro.match(/^M_(\w+)_(?:MIN|MAX)$/);
  if (m) boundNames.add(m[1]);
}
const families = new Map(); // FAM -> {min, max, lo, hi, members: [macro]}
const notFamilies = []; // {name, lo, hi, reason}
for (const name of [...boundNames].sort()) {
  const minMacro = `M_${name}_MIN`;
  const maxMacro = `M_${name}_MAX`;
  if (boundId(minMacro) === null || boundId(maxMacro) === null) continue;
  const lo = boundId(minMacro);
  const hi = boundId(maxMacro);
  if (lo > hi) {
    notFamilies.push({ name, lo, hi });
    continue;
  }
  const own = members
    .filter((m) => m.id >= lo && m.id <= hi && !/_(?:MIN|MAX)$/.test(m.macro))
    .map((m) => m.macro);
  families.set(name, { name, minMacro, maxMacro, lo, hi, members: own });
}

// ---------------------------------------------------------------- the router

const runtime = read('runtime/builtins.c');

// Each dispatch branch, with the condition read to its closing parenthesis (a
// condition that chains two ranges nests them) and the dispatcher it returns.
const branches = []; // {name, ranges: [[a,b]], named: [macro]}
for (const m of runtime.matchAll(/\bif\s*\(/g)) {
  const open = runtime.indexOf('(', m.index);
  let depth = 0;
  let close = -1;
  for (let i = open; i < runtime.length; i++) {
    if (runtime[i] === '(') depth++;
    else if (runtime[i] === ')' && --depth === 0) { close = i; break; }
  }
  if (close < 0) continue;
  const call = runtime.slice(close + 1, close + 400).match(/^\s*return\s+tandem_(\w+)_method\s*\(/);
  if (!call) continue;
  const condition = runtime.slice(open + 1, close);
  const ranges = [...condition.matchAll(/id\s*>=\s*(M_\w+)\s*&&\s*id\s*<=\s*(M_\w+)/g)]
    .map((r) => [r[1], r[2]]);
  const named = [...condition.matchAll(/id\s*==\s*(M_\w+)/g)].map((n) => n[1]);
  if (ranges.length || named.length) branches.push({ name: call[1], ranges, named });
}

// The ids a runtime module answers itself, one `case M_X:` label or `id == M_X`
// test at a time. A family's dispatcher is not always runtime/builtins.c:
// coroutines, regular expressions and promises each answer their own ids from
// their own switch (runtime/coro.c, runtime/regex.c, runtime/core.c), and a
// register that only read builtins.c would call those families unanswered.
// Sources and headers both: the dispatch tests live in runtime/builtins.c, but
// the class predicates that answer a family by range live in runtime/tandem.h.
const runtimeFiles = fs
  .readdirSync(path.join(root, 'runtime'))
  .filter((f) => f.endsWith('.c') || f.endsWith('.h'))
  .map((f) => path.join('runtime', f));
// The functions the router hands an id to. A `case M_X:` inside one of these
// answers nothing on its own: the branch that calls the function is what makes
// the case reachable, so a member whose only mention sits in a dispatcher body
// still needs the router to cover it.
const routerCallables = new Set();
// Every place a member macro is named as a decision, with the function it sits in,
// so the register can tell an independent answer from a dispatcher's own arm.
const caseSites = new Map();
const atSite = (macro, fn) => {
  if (!caseSites.has(macro)) caseSites.set(macro, new Set());
  caseSites.get(macro).add(fn);
};
const familyGuards = new Set(); // `method_is_promise` answers every id of a family
const guardForwards = new Set(); // a guard whose body hands the id to a dispatcher anyway
const runtimeText = runtimeFiles.map((f) => [f, read(f)]);
// The router is `tandem_host_method` in runtime/builtins.c; a call to a family
// dispatcher from anywhere else (core.c's guard dispatch, `tandem_arr_method`)
// is a caller that reached the dispatcher without the router.
const routerBody = (() => {
  const text = runtime;
  const def = /Value\s+tandem_host_method\s*\(/.exec(text);
  if (!def) return '';
  const at = def.index;
  const open = text.indexOf('{', text.indexOf(')', text.indexOf('(', at)));
  let depth = 0;
  for (let i = open; i < text.length; i++) {
    if (text[i] === '{') depth++;
    else if (text[i] === '}' && --depth === 0) return text.slice(open, i + 1);
  }
  return text.slice(open);
})();
for (const m of routerBody.matchAll(/return\s+tandem_(\w+)_method\s*\(/g)) {
  routerCallables.add(`tandem_${m[1]}_method`);
}
for (const [, text] of runtimeText) {
  const defs = [...text.matchAll(/^(?:static\s+)?[A-Za-z_][\w \t\*]*?\b(tandem_\w+|\w+)\s*\(/gm)]
    .map((m) => ({ at: m.index, name: m[1] }))
    .sort((a, b) => a.at - b.at);
  const enclosing = (at) => {
    let name = '<top>';
    for (const d of defs) {
      if (d.at > at) break;
      name = d.name;
    }
    return name;
  };
  const lineAt = (at) => text.slice(text.lastIndexOf('\n', at) + 1, text.indexOf('\n', at));
  for (const m of text.matchAll(/case\s+(M_\w+)\s*:/g)) atSite(m[1], enclosing(m.index));
  // A module answers an id with whatever local name holds it: `id == M_X` in the
  // host switch, `method == M_PROMISE_FINALLY` in core.c's promise dispatch. Any
  // equality test against a member macro is that macro being answered -- but a
  // `_Static_assert` compares a macro to a range bound, which answers nothing.
  for (const m of text.matchAll(/==\s*(M_\w+)\b/g)) {
    if (lineAt(m.index).includes('_Static_assert')) continue;
    atSite(m[1], enclosing(m.index));
  }
  // A whole family answered by a class predicate: `method_is_promise(method)`
  // routes every promise id, including the ones whose own arm is the fallback
  // (`then` is `!catch && !finally`, so no equality test names it).
  for (const m of text.matchAll(/bool\s+method_is_(\w+)\s*\(/g)) familyGuards.add(m[1]);
  // Some families are dispatched by the guard itself: `method_is_promise` hands
  // every promise id to `tandem_promise_then`, so `then` is answered by the
  // fallback argument and no `case` or `==` ever names it. A guard whose body
  // returns a dispatcher call answers its whole family; one that returns nothing
  // is the case the guarded-only message is for.
  const guardAt = /method_is_(\w+)\s*\(\s*method\s*\)/g;
  for (let g = guardAt.exec(text); g; g = guardAt.exec(text)) {
    const semi = text.indexOf(';', g.index);
    const win = text.slice(g.index, semi < 0 ? g.index + 400 : semi + 1);
    // `method_is_host` forwards into the router, which is the thing this register
    // audits: counting it as an answer would exempt every host family from the
    // question by definition.
    if (/return\s+tandem_host_method\s*\(/.test(win)) continue;
    if (/return\s+tandem_\w+\s*\(/.test(win)) guardForwards.add(g[1]);
  }
}

// Which router branch answers a given member, if any.
const routerAnswers = (macro) => {
  const hits = new Set();
  for (const b of branches) {
    if (b.named.includes(macro)) { hits.add(b.name); continue; }
    const id = idOf.get(macro);
    if (id === undefined) continue;
    const inRange = b.ranges.some(([a, b2]) => {
      const lo = boundId(a);
      const hi = boundId(b2);
      return lo !== null && hi !== null && id >= lo && id <= hi;
    });
    if (inRange) hits.add(b.name);
  }
  return [...hits];
};

// A member answered somewhere the router did not have to reach: a `case M_X:` or
// `id == M_X` in a function nothing routes to, or a class predicate that answers
// the family by range. A site inside a dispatcher the router calls is that
// dispatcher's own arm and proves nothing about reachability.
const ownSites = (macro) =>
  [...(caseSites.get(macro) ?? [])].filter((fn) => !routerCallables.has(fn));
const otherwiseAnswered = (macro) => ownSites(macro).length > 0;

// The dispatcher a family's mentions live in, when the router is the only way in.
const routerOf = (macro) => {
  const sites = [...(caseSites.get(macro) ?? [])].filter((fn) => routerCallables.has(fn));
  if (!sites.length) return null;
  return sites[0].replace(/^tandem_/, '').replace(/_method$/, '');
};

const answeredBy = (macro) => {
  const hits = routerAnswers(macro);
  if (otherwiseAnswered(macro)) hits.push('switch');
  return hits;
};

// The ranges the router dispatches by, as `MIN..MAX` macro pairs.
const routerRanges = new Set(
  branches.flatMap((b) => b.ranges.map(([a, b2]) => `${a}..${b2}`)),
);
const rangeList = (text) =>
  [...text.matchAll(/id\s*>=\s*(M_\w+)\s*&&\s*id\s*<=\s*(M_\w+)/g)].map((m) => `${m[1]}..${m[2]}`);

const tandemH = read('runtime/tandem.h');
const hostGuard = tandemH.slice(tandemH.indexOf('method_is_host'));
const mirrorHost = new Set(rangeList(hostGuard.slice(0, hostGuard.indexOf('method_is_regex'))));
const hostidsC = read('tests/hostids.c');
const mirrorFamily = new Set(
  rangeList(hostidsC.slice(hostidsC.indexOf('in_family_range'), hostidsC.indexOf('static char *slurp'))),
);

// --------------------------------------------------------------- the manifest

const manifest = new Map();
for (const line of read('tests/hostids.txt').split('\n')) {
  const p = line.trim().split(/\s+/);
  if (p.length >= 2 && /^\d+$/.test(p[1])) manifest.set(p[0], Number(p[1]));
}

// ----------------------------------------------------------------- the docs

const docFiles = ['SPEC.md', 'README.md', ...fs
  .readdirSync(path.join(root, 'docs'))
  .filter((f) => f.endsWith('.md'))
  .sort()
  .map((f) => path.join('docs', f))];
const allDocs = docFiles.map((f) => read(f)).join('\n');

// Which families own a host object, read from the compiler's own table list:
// `{"http", HOST_HTTP, HTTP_METHODS, ...}` names a family, and the member macros
// in that table say which id family it is. A family without a host object is
// reached through a value or a native class, and no document can name it as a
// namespace -- that is a fact about the compiler, not an exemption.
const hosted = new Set();
const compiler = read('compiler/builtins.c');
const tables = new Map();
for (const m of compiler.matchAll(/(?:static const MethodInfo|const MethodInfo)\s+(\w+)\[\]\s*=\s*\{([\s\S]*?)\n\};/g)) {
  tables.set(m[1], [...m[2].matchAll(/\{\s*"[^"]+"\s*,\s*(M_\w+)\s*,/g)].map((r) => r[1]));
}
const familyOf = (macro) => {
  const id = idOf.get(macro);
  if (id === undefined) return null;
  for (const f of families.values()) if (id >= f.lo && id <= f.hi) return f.name;
  return null;
};
const hostNames = new Map(); // FAM -> Set(host object name, which is the namespace docs use)
for (const m of compiler.matchAll(/\{\s*"([A-Za-z]+)"\s*,\s*HOST_\w+\s*,\s*(\w+)\s*,/g)) {
  const [, object, table] = m;
  for (const macro of tables.get(table) ?? []) {
    const f = familyOf(macro);
    if (!f) continue;
    hosted.add(f);
    if (!hostNames.has(f)) hostNames.set(f, new Set());
    hostNames.get(f).add(object);
  }
}
// A family is documented when a document writes one of its methods in the call
// form that claims it exists: `net.recvBytes(`, `fs2.scanLoad(`. A bare member
// name is not a claim about a family.
const documentedFamilies = new Set();
// The namespace a document writes is the *host object's* name (`fs2` methods are
// written `fs.`, `M_CRYPTO2`'s are written `crypto.`), so the object name is what
// is looked for, not the family's.
for (const [family, objects] of hostNames) {
  for (const object of objects) {
    // The call form, with or without a code span around it: a fenced block
    // writes `stream.reader(fd)`, a table writes `` `stream.reader(fd)` ``.
    const re = new RegExp(`(^|[^A-Za-z0-9_])${object}\\.[A-Za-z_][A-Za-z0-9_]*\\(`);
    if (re.test(allDocs)) { documentedFamilies.add(family); break; }
  }
}

// -------------------------------------------------------------- exemptions

const exemptPath = 'tests/family-exempt.txt';
const exempt = new Map(); // "site:FAMILY" -> reason
const exemptProblems = [];
if (fs.existsSync(path.join(root, exemptPath))) {
  for (const line of read(exemptPath).split('\n')) {
    if (!line.trim() || line.trim().startsWith('#')) continue;
    const m = line.trim().match(/^([a-z]+):([A-Z0-9_]+)\s+(.+)$/);
    if (!m) { exemptProblems.push(line.trim()); continue; }
    exempt.set(`${m[1]}:${m[2]}`, m[3].trim());
  }
}
const used = new Set();
const exempted = (site, family) => {
  const key = `${site}:${family}`;
  if (!exempt.has(key)) return false;
  used.add(key);
  return true;
};

// ---------------------------------------------------------------- verdicts

const short = (list, n = 6) =>
  list.slice(0, n).join(', ') + (list.length > n ? `, and ${list.length - n} more` : '');

// A family-shaped name whose bounds are inverted is not a family, and saying so
// is more useful than silently dropping it: a member named `M_X_MIN` shadows the
// bound a family would use.
for (const nf of notFamilies) {
  if (exempted('enum', nf.name)) continue;
  problems.push(
    `enum: M_${nf.name}_MIN is ${nf.lo} and M_${nf.name}_MAX is ${nf.hi}, so the pair is not a ` +
      `family's bounds -- a member has taken a bound's name. Rename the member, or add ` +
      `enum:${nf.name} to ${exemptPath} with the reason`,
  );
}

// 2. Overlapping id ranges: a family created inside another's ids.
const ordered = [...families.values()].sort((a, b) => a.lo - b.lo);
for (let i = 1; i < ordered.length; i++) {
  const prev = ordered[i - 1];
  const cur = ordered[i];
  if (cur.lo > prev.hi) continue;
  if (exempted('enum', cur.name)) continue;
  problems.push(
    `enum: M_${cur.name} [${cur.lo}..${cur.hi}] overlaps M_${prev.name} [${prev.lo}..${prev.hi}] -- ` +
      `one id would belong to two families. If the nesting is deliberate, add enum:${cur.name} to ` +
      `${exemptPath} with the reason`,
  );
}

for (const f of families.values()) {
  // 1. A family with no members declares nothing: its bounds hold no method.
  if (f.members.length === 0) {
    if (!exempted('enum', f.name)) {
      problems.push(
        `enum: M_${f.name} spans ${f.lo}..${f.hi} and declares no member -- a family nothing can call`,
      );
    }
    continue;
  }

  // 3. Every member has an id in the manifest.
  const unnumbered = f.members.filter((m) => !manifest.has(m));
  if (unnumbered.length && !exempted('manifest', f.name)) {
    problems.push(
      `manifest: M_${f.name} has ${unnumbered.length} member(s) with no id in tests/hostids.txt: ` +
        `${short(unnumbered)} -- the id promise does not cover them`,
    );
  }

  // 4 and 5. Every member is answered, by one dispatcher, and that dispatcher
  // is the family's own.
  const unanswered = []; // no dispatcher and no class guard
  const guardedOnly = []; // a class guard claims it, no dispatcher tests it
  const dispatchers = new Map(); // dispatcher -> count
  // The class predicate that answers a whole family is named after it:
  // `method_is_promise` for PROMISE, `method_is_host` for HOST. A family whose
  // guard exists is answered as a class, and a member of it that no dispatcher
  // tests is a hole rather than a silence -- the guard lets the call through to
  // a switch that has no arm for it.
  const guard = f.name.toLowerCase();
  const guardName = familyGuards.has(guard) ? guard : null;
  let viaRouter = null;
  for (const macro of f.members) {
    const routed = routerAnswers(macro);
    if (routed.length) {
      for (const h of routed) dispatchers.set(h, (dispatchers.get(h) ?? 0) + 1);
      continue;
    }
    // Not in the router. That is an answer only when nothing here needs the router
    // to get to it.
    if (otherwiseAnswered(macro)) {
      dispatchers.set('switch', (dispatchers.get('switch') ?? 0) + 1);
      continue;
    }
    viaRouter = viaRouter ?? routerOf(macro);
    if (guardName && guardForwards.has(guardName)) {
      dispatchers.set('guard', (dispatchers.get('guard') ?? 0) + 1);
      continue;
    }
    if (guardName) guardedOnly.push(macro);
    else unanswered.push(macro);
  }
  if (unanswered.length === f.members.length && !exempted('routing', f.name)) {
    problems.push(
      `routing: M_${f.name} answers nothing -- ${unanswered.length} member(s) and ` +
        `${viaRouter ? `the router's ${viaRouter} branch does not cover them` : 'no dispatcher'}: ` +
        `${short(unanswered)} -- the call would panic "unknown host method". Answer it, or add ` +
        `routing:${f.name} to ${exemptPath} with the reason`,
    );
  } else if (unanswered.length && !exempted('routing', f.name)) {
    problems.push(
      `routing: M_${f.name} is half answered -- ${unanswered.length} of ${f.members.length} member(s) ` +
        `${viaRouter ? `fall outside the router's ${viaRouter} branch` : 'have no dispatcher'}: ` +
        `${short(unanswered)}`,
    );
  }
  if (guardedOnly.length && !exempted('routing', f.name)) {
    problems.push(
      `routing: M_${f.name} is guarded but never dispatched -- ${guardedOnly.length} member(s) match ` +
        `method_is_${guard} and no case or test answers them: ${short(guardedOnly)} -- the guard lets ` +
        `the call through to a switch with no arm for it. Answer it, or add routing:${f.name} to ` +
        `${exemptPath} with the reason`,
    );
  }
  // `switch` and `guard` are not branch names, so they cannot be the wrong one.
  const byName = [...dispatchers.keys()].filter((d) => d !== 'switch' && d !== 'guard');
  const derived = f.name.toLowerCase().replace(/\d+$/, '');
  const strangers = byName.filter((d) => d !== derived && !f.name.toLowerCase().startsWith(d));
  if (byName.length > 0 && strangers.length === byName.length && !exempted('routing', f.name)) {
    problems.push(
      `router name: M_${f.name} is answered by ${strangers.join(', ')} and neither name comes from ` +
        `M_${f.name} -- a family that is dispatched under another family's name is how an id lands in ` +
        'the wrong switch',
    );
  }
  if (strangers.length > 1 && !exempted('routing', f.name)) {
    problems.push(
      `routing: M_${f.name} is answered by ${strangers.length} dispatchers (${strangers.join(', ')}) -- ` +
        'one family, one dispatcher',
    );
  }

  // 6. A family the router answers by range is in both hand-written mirrors.
  for (const [label, set] of [
    ['runtime/tandem.h method_is_host', mirrorHost],
    ['tests/hostids.c in_family_range', mirrorFamily],
  ]) {
    const key = `${f.minMacro}..${f.maxMacro}`;
    if (!routerRanges.has(key)) continue;
    if (set.has(key)) continue;
    if (exempted('mirror', f.name)) continue;
    problems.push(
      `mirror: ${label} lacks M_${f.name}'s range ${key}, and the router dispatches by it -- ` +
        `a M_${f.name} id would fail the guard it is routed through`,
    );
  }

  // 7. A family with a host object is named by a document.
  if (hosted.has(f.name) && !documentedFamilies.has(f.name) && !exempted('docs', f.name)) {
    problems.push(
      `docs: no document calls a method of M_${f.name}'s host object ` +
        `(${[...hostNames.get(f.name)].join(', ')}) -- a user cannot find what it holds`,
    );
  }
}

// --------------------------------------------------------------- exemptions

if (exemptProblems.length) {
  problems.push(
    `exemptions: ${exemptProblems.length} line(s) in ${exemptPath} do not read ` +
      `"<site>:<FAMILY> <reason>": ${short(exemptProblems, 4)}`,
  );
}
const stale = [...exempt.keys()].filter((k) => !used.has(k));
if (stale.length) {
  problems.push(
    `exemptions: ${stale.length} line(s) in ${exemptPath} no longer describe anything: ${short(stale, 8)} ` +
      '-- delete them',
  );
}

if (problems.length) {
  for (const p of problems) console.error(`hostfamilies: ${p}`);
  process.exit(1);
}

const answered = [...families.values()].filter((f) => f.members.some((m) => answeredBy(m).length));
const routed = [...families.values()].filter((f) => f.members.some((m) => answeredBy(m).includes(f.name.toLowerCase().replace(/\d+$/, ''))));
console.log(
  `hostfamilies: ${families.size} families, ${members.length} ids; ${answered.length} answer at least one ` +
    `member, ${routed.length} share a name with their dispatcher; ${exempt.size} exempt with a reason, ` +
    `${notFamilies.length} family-shaped name(s) that are not families`,
);
