const c = require("crypto");
console.log("one=" + c.pbkdf2Sync("passwd", "salt", 1, 32, "sha256").toString("hex"));
console.log("many=" + c.pbkdf2Sync("passwd", "salt", 4096, 32, "sha256").toString("hex"));
console.log("short=" + c.pbkdf2Sync("passwd", "salt", 1, 16, "sha256").toString("hex"));
