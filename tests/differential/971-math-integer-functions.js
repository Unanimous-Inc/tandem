const values = [-2.5, -1.5, -0.5, 0, 0.5, 1.5, 2.5, -1.2, 1.2, 3];
for (const v of values) {
  console.log(String(v) + " floor=" + String(Math.floor(v)) + " ceil=" + String(Math.ceil(v)) + " round=" + String(Math.round(v)) + " trunc=" + String(Math.trunc(v)) + " abs=" + String(Math.abs(v)) + " sign=" + String(Math.sign(v)));
}
console.log("imul=" + String(Math.imul(2147483647, 2)));
console.log("imul2=" + String(Math.imul(-3, 5)));
console.log("clz=" + String(Math.clz32(1)));
console.log("clz0=" + String(Math.clz32(0)));
console.log("fround=" + String(Math.fround(1.1)));
console.log("max=" + String(Math.max(1, 5, 3)));
console.log("min=" + String(Math.min(1, 5, 3)));
console.log("maxnan=" + String(Math.max(1, 0 / 0)));
console.log("pow=" + String(Math.pow(2, 10)));
console.log("powneg=" + String(Math.pow(2, -1)));
console.log("sqrt4=" + String(Math.sqrt(4)));
console.log("sqrt2=" + String(Math.sqrt(2)));
