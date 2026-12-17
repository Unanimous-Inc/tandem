const g = Object.groupBy([1, 2, 3, 4, 5], (n) => (n % 2 === 0 ? "even" : "odd"));
console.log("keys=" + Object.keys(g).join(","));
console.log("odd=" + g.odd.join(","));
console.log("even=" + g.even.join(","));
const byIndex = Object.groupBy(["a", "b", "c", "d"], (x, i) => (i < 2 ? "front" : "back"));
console.log("front=" + byIndex.front.join(","));
console.log("back=" + byIndex.back.join(","));
console.log("empty=" + Object.keys(Object.groupBy([], (x) => x)).length);
