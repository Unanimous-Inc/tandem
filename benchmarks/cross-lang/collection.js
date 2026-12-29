// Collection pipeline: map, filter, map to strings, join.
const N = process.argv.length > 2 ? parseInt(process.argv[2], 10) : 1000000;
let s = 12345;
const xs = new Array(N);
for (let i = 0; i < N; i++) {
  s = (s * 16807) % 2147483647;
  xs[i] = s % 1000003;
}
const mapped = xs.map(x => x * 3 + 1);
const kept = mapped.filter(x => x % 7 === 0);
const parts = kept.map(x => String(x));
const joined = parts.join(",");
let sum = 0;
for (let i = 0; i < kept.length; i++) sum += kept[i];
let h = 0;
for (let i = 0; i < joined.length; i++) {
  h = (h * 131 + joined.charCodeAt(i)) % 4294967296;
}
console.log("collection n=" + N + " kept=" + kept.length + " sum=" + sum + " length=" + joined.length + " hash=" + h);
