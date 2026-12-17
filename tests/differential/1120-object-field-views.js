const o = { b: 1, a: 2, c: 3 };
console.log("keys=" + Object.keys(o).join(","));
console.log("values=" + Object.values(o).join(","));
console.log("entries=" + Object.entries(o).map((e) => e.join(":")).join(","));
console.log("empty=" + Object.keys({}).length);
const grown = { x: 1 };
grown.y = 2;
console.log("grown=" + Object.keys(grown).join(","));
