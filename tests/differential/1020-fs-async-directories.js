const fs = require("fs");
const fsp = fs.promises;
(async () => {
  const dir = fs.mkdtempSync("/tmp/tandem-diff-adir-");
  await fsp.mkdir(dir + "/x/y", { recursive: true });
  console.log("dir=" + fs.statSync(dir + "/x/y").isDirectory());
  fs.writeFileSync(dir + "/x/y/a", "a");
  console.log("names=" + (await fsp.readdir(dir + "/x/y")).join(","));
  await fsp.rm(dir + "/x", { recursive: true });
  console.log("gone=" + fs.existsSync(dir + "/x"));
})();
