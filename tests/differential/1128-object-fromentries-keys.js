const o = Object.fromEntries([[1, "one"], ["1", "again"]]);
console.log("keys=" + Object.keys(o).join(","));
console.log("v=" + o["1"]);
const t = Object.fromEntries([[true, "yes"]]);
console.log("boolKey=" + t["true"]);
