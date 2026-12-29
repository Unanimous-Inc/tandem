// Builder shape: append N copies of "abcd", join once, then one rolling hash over chars.
const N = process.argv.length > 2 ? parseInt(process.argv[2], 10) : 10000000;
const parts = [];
for (let i = 0; i < N; i++) parts.push("abcd");
const joined = parts.join("");
let h = 0;
for (let i = 0; i < joined.length; i++) {
  h = (h * 131 + joined.charCodeAt(i)) % 4294967296;
}
console.log("string-parts n=" + N + " length=" + joined.length + " hash=" + h);
