console.log("d1=" + Buffer.from("Zg==", "base64").toString());
console.log("d2=" + Buffer.from("Zm8=", "base64").toString());
console.log("d3=" + Buffer.from("Zm9v", "base64").toString());
console.log("uni=" + Buffer.from("aMOpbGxv", "base64").toString());
console.log("ws=" + Buffer.from("Zm9v\n", "base64").toString());
const texts = ["", "a", "ab", "abc", "abcd", "héllo😀"];
for (const t of texts) {
  const b = Buffer.from(t, "utf8");
  const round = Buffer.from(b.toString("base64"), "base64").toString("utf8");
  console.log("rt=" + (round === t));
}
