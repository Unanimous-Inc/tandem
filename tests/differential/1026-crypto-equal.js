const c = require("crypto");
const eq = (a, b) => a.length === b.length && c.timingSafeEqual(Buffer.from(a), Buffer.from(b));
console.log("same=" + eq("abc", "abc"));
console.log("diff=" + eq("abc", "abd"));
console.log("len=" + eq("a", "abc"));
console.log("empty=" + eq("", ""));
