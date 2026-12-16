const d = new Date(1700000000000);
const cd = structuredClone(d);
console.log("date=" + (cd instanceof Date) + " " + cd.getTime() + " same=" + (cd === d));
const m = new Map();
m.set("k", { x: 1 });
const cm = structuredClone(m);
console.log("map=" + (cm instanceof Map) + " get=" + cm.get("k").x + " same=" + (cm.get("k") === m.get("k")));
const st = new Set();
st.add(2);
const cst = structuredClone(st);
console.log("set=" + (cst instanceof Set) + " has2=" + cst.has(2));
class Point {
  a = 1;
  m() { return 7; }
}
const p = new Point();
const cp = structuredClone(p);
console.log("inst a=" + cp.a + " m=" + typeof cp.m);
const cyc = { n: "r" };
cyc.self = cyc;
const cc = structuredClone(cyc);
console.log("cycle=" + (cc.self === cc) + " " + cc.self.n);
const u = { a: undefined, b: [1, undefined] };
const cu = structuredClone(u);
console.log("undef keys=" + Object.keys(cu).length + " arr=" + cu.b.length);
try {
  const f = () => 1;
  structuredClone({ f });
  console.log("fn=no throw");
} catch (e) {
  console.log("fn=" + e.name);
}
const deep = { list: [{ v: 1 }, { v: 2 }] };
const cdeep = structuredClone(deep);
console.log("deep=" + cdeep.list.length + " " + cdeep.list[1].v + " same=" + (cdeep.list === deep.list));
