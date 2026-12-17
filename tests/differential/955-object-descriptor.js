console.log(JSON.stringify(Object.getOwnPropertyDescriptor({ a: 1, b: 2 }, "a")));
console.log(String(Object.getOwnPropertyDescriptor({ a: 1 }, "z")));
console.log(String(Object.getOwnPropertyDescriptor([1], "5")));
const arr = [10, 20];
console.log(JSON.stringify(Object.getOwnPropertyDescriptor(arr, "1")));
console.log(JSON.stringify(Object.getOwnPropertyDescriptor(arr, "length")));
console.log(JSON.stringify(Object.getOwnPropertyDescriptor("ab", "1")));
console.log(JSON.stringify(Object.getOwnPropertyDescriptor("ab", "length")));
class Point { constructor() { this.x = 5; } }
console.log(JSON.stringify(Object.getOwnPropertyDescriptor(new Point(), "x")));
console.log(JSON.stringify(Object.keys(Object.getOwnPropertyDescriptor({ k: "v" }, "k"))));
