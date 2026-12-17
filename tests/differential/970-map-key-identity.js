const m = new Map();
m.set("a", 1);
m.set(2, "two");
m.set(true, "yes");
console.log("size=" + String(m.size));
console.log("getstr=" + String(m.get("a")));
console.log("getnum=" + String(m.get(2)));
console.log("getbool=" + String(m.get(true)));
console.log("strnotnum=" + String(m.get("2")));
console.log("numnotbool=" + String(m.get(1)));
console.log("hasnum=" + String(m.has(2)));
console.log("hasother=" + String(m.has(3)));
m.set("a", 9);
console.log("overwrite=" + String(m.get("a")));
console.log("size2=" + String(m.size));
console.log("order=" + [...m.keys()].join(","));

m.delete("a");
m.set("a", 5);
console.log("readd=" + [...m.keys()].join(","));
console.log("afterdelete=" + [...m.values()].join(","));

const zero = new Map();
zero.set(0, "zero");
console.log("negzero=" + String(zero.get(-0)));
console.log("zeroandneg=" + String(zero.size));
