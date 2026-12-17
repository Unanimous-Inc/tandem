const fs = require("fs");
const start = process.cwd();
console.log("started=" + (typeof start === "string" && start.length > 0));
process.chdir("/tmp");
console.log("inTmp=" + (process.cwd() === fs.realpathSync("/tmp")));
process.chdir("/");
console.log("root=" + (process.cwd() === "/"));
process.chdir(start);
console.log("restored=" + (process.cwd() === start));
