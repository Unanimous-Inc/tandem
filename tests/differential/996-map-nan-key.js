const nan = 0 / 0;
const m = new Map();
m.set(nan, "a");
console.log("set=" + String(m.size));
console.log("get=" + String(m.get(nan)));
console.log("getnew=" + String(m.get(0 / 0)));
console.log("has=" + String(m.has(nan)));
m.set(0 / 0, "b");
console.log("again=" + String(m.size));
console.log("over=" + String(m.get(nan)));
console.log("deleted=" + String(m.delete(nan)));
console.log("afterdelete=" + String(m.size));
console.log("hasnot=" + String(m.has(nan)));

const s = new Set([nan, nan, 1]);
console.log("set-size=" + String(s.size));
console.log("set-has=" + String(s.has(nan)));
console.log("includes=" + String([nan].includes(nan)));
