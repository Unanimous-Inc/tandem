console.log("sum=" + [1, 2, 3, 4].reduce((a, b) => a + b));
console.log("init=" + [1, 2, 3].reduce((a, b) => a + b, 10));
const none = [];
console.log("empty-init=" + none.reduce((a, b) => a + b, 7));
console.log("single=" + [5].reduce((a, b) => a + b));
console.log("acc-type=" + [1, 2, 3].reduce((a, v) => a + String(v), ""));
console.log("right=" + ["a", "b", "c"].reduceRight((a, b) => a + b));
console.log("right-init=" + [1, 2, 3].reduceRight((a, b) => a - b, 0));
console.log("right-single=" + [9].reduceRight((a, b) => a - b));
