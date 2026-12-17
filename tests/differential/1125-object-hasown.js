const o = { a: 1, b: null };
console.log("a=" + Object.hasOwn(o, "a"));
console.log("b=" + Object.hasOwn(o, "b"));
console.log("c=" + Object.hasOwn(o, "c"));
console.log("empty=" + Object.hasOwn({}, "a"));
console.log("length=" + Object.hasOwn(o, "length"));
