const target = { a: 1, b: 2 };
const out = Object.assign(target, { b: 3, c: 4 }, { c: 5, d: 6 });
console.log("same=" + (out === target));
console.log("keys=" + Object.keys(target).join(","));
console.log("b=" + target.b + " c=" + target.c + " d=" + target.d);
const inner = { n: 1 };
const copy = Object.assign({}, { inner: inner });
copy.inner.n = 2;
console.log("shared=" + inner.n);
