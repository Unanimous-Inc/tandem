const fs = require("fs");
const fsp = fs.promises;
(async () => {
  const dir = fs.mkdtempSync("/tmp/tandem-diff-aio-");
  const f = dir + "/a.txt";
  console.log("wrote=" + (await fsp.writeFile(f, "one")));
  console.log("appended=" + (await fsp.appendFile(f, " two")));
  console.log("read=" + (await fsp.readFile(f, "utf8")));
  console.log("size=" + (await fsp.stat(f)).size);
})();
