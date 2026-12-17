const fs = require("fs");
const fsp = fs.promises;
(async () => {
  const dir = fs.mkdtempSync("/tmp/tandem-diff-acp-");
  const a = dir + "/a.txt";
  fs.writeFileSync(a, "payload");
  await fsp.rename(a, dir + "/b.txt");
  console.log("moved=" + fs.existsSync(a));
  console.log("text=" + fs.readFileSync(dir + "/b.txt", "utf8"));
  await fsp.copyFile(dir + "/b.txt", dir + "/c.txt");
  console.log("copied=" + fs.readFileSync(dir + "/c.txt", "utf8"));
  console.log("source=" + fs.existsSync(dir + "/b.txt"));
})();
