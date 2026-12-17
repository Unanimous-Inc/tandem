const out = Object.assign({}, { a: 1, b: 2 }, { b: 3 }, { c: 4, a: 5 });
console.log("keys=" + Object.keys(out).join(","));
console.log("a=" + out.a + " b=" + out.b + " c=" + out.c);
const t = { a: 1 };
Object.assign(t, { a: 2 });
console.log("t=" + t.a);
