const o = { z: 1, a: 2, m: 3 };
console.log("names=" + Object.getOwnPropertyNames(o).join(","));
console.log("keys=" + Object.keys(o).join(","));
console.log("same=" + (Object.getOwnPropertyNames(o).join(",") === Object.keys(o).join(",")));
console.log("empty=" + Object.getOwnPropertyNames({}).length);
