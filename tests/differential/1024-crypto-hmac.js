const c = require("crypto");
const mac = (algo, key, msg) => c.createHmac(algo, key).update(msg).digest("hex");
console.log("sha256=" + mac("sha256", "Jefe", "what do ya want for nothing?"));
console.log("sha512len=" + mac("sha512", "Jefe", "what do ya want for nothing?").length);
