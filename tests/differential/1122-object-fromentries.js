const o = Object.fromEntries([["a", 1], ["b", 2]]);
console.log("keys=" + Object.keys(o).join(","));
console.log("a=" + o.a + " b=" + o.b);
const dup = Object.fromEntries([["k", 1], ["k", 2]]);
console.log("dup=" + dup.k + " len=" + Object.keys(dup).length);
const source = { x: 10, y: 20 };
const back = Object.fromEntries(Object.entries(source));
console.log("back=" + Object.keys(back).join(",") + " x=" + back.x);
console.log("empty=" + Object.keys(Object.fromEntries([])).length);
