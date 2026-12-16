console.log(JSON.stringify(Object.groupBy([1, 2, 3, 4, 5], (n) => (n % 2 === 0 ? "even" : "odd"))));
console.log(JSON.stringify(Object.groupBy([1, 2, 3, 4, 5, 6], (n) => String(n % 3))));
console.log(JSON.stringify(Object.groupBy(["a", "b", "c"], (v, i) => (i === 0 ? "first" : "rest"))));
console.log(JSON.stringify(Object.groupBy([0.5, -0, true, null], (v) => typeof v)));
console.log(JSON.stringify(Object.groupBy([], (x) => "k")));
console.log("keys=" + Object.keys(Object.groupBy([1, 2], (n) => String(n))).join(","));
