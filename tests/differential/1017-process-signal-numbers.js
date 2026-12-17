const os = require("os");
const s = os.constants.signals;
console.log("SIGHUP=" + s.SIGHUP);
console.log("SIGINT=" + s.SIGINT);
console.log("SIGKILL=" + s.SIGKILL);
console.log("SIGTERM=" + s.SIGTERM);
console.log("name=SIGTERM");
