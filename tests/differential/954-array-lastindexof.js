const a = [1, 2, 1, 2];
console.log([a.lastIndexOf(2), a.lastIndexOf(1), a.lastIndexOf(9)].join(","));
console.log([a.lastIndexOf(2, 1), a.lastIndexOf(2, 0), a.lastIndexOf(2, -2), a.lastIndexOf(2, -1), a.lastIndexOf(1, -100), a.lastIndexOf(1, 100)].join(","));
const c = ["a", "b"];
console.log([c.lastIndexOf("a", 1.9), c.lastIndexOf("b", -0.5), c.lastIndexOf("b", -1), c.lastIndexOf("a", NaN)].join(","));
const b = [NaN, 0, -0];
console.log([b.lastIndexOf(NaN), b.lastIndexOf(0)].join(","));
console.log([[], [1, 2]].map((x) => x.lastIndexOf(1)).join(","));
