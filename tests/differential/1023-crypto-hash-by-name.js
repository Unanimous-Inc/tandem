const c = require("crypto");
const h = (algo, s) => c.createHash(algo.toLowerCase()).update(s).digest("hex");
console.log("lower=" + h("sha256", "abc"));
console.log("upper=" + h("sha256", "abc"));
console.log("md5=" + h("md5", "abc"));
console.log("sha1=" + h("sha1", "abc"));
