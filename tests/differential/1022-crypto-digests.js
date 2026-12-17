const c = require("crypto");
const h = (algo, s) => c.createHash(algo).update(s).digest("hex");
console.log("md5empty=" + h("md5", ""));
console.log("md5abc=" + h("md5", "abc"));
console.log("sha1abc=" + h("sha1", "abc"));
console.log("sha256empty=" + h("sha256", ""));
console.log("sha256abc=" + h("sha256", "abc"));
console.log("sha512abc=" + h("sha512", "abc"));
