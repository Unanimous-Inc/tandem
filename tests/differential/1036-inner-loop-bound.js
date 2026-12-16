// The loops the bound proof has to cover, and the ones it has to refuse, in one
// line through Tandem and node. `tri`, `off` and `sq` are upper-triangle sweeps
// whose inner counter starts at `i + k` -- the shape the proof now reaches.
// `w` writes its counter in the body, `t` rebinds the array it is walking, `m`
// lets the inner loop write the array through, and `f` indexes from a float:
// each of those has to keep the ordinary checked path and still agree with node.
// `g` captures the counter in a closure.
const a = [1, 2, 3, 4, 5];
let tri = 0;
for (let i = 0; i < a.length; i++) {
  for (let j = i + 1; j < a.length; j++) tri += a[i] * a[j];
}
let off = 0;
for (let i = 0; i < a.length; i++) {
  for (let j = i + 2; j < a.length; j++) off += a[j];
}
let sq = 0;
for (let i = 0; i < a.length; i++) {
  for (let j = i + 1; j < a.length; j++) sq += a[i] === a[j] ? 0 : a[i] * a[i] - a[j];
}

const b = [10, 20, 30, 40];
let w = 0;
for (let i = 0; i < b.length; i++) {
  w += b[i];
  if (i === 1) i = i + 1;
}

let xs = [1, 2, 3, 4];
let t = 0;
for (let i = 0; i < xs.length; i++) {
  t += xs[i];
  if (i === 1) xs = [7, 8];
}

const c = [1, 2, 3, 4, 5, 6];
let f = 0;
for (let i = 0; i < c.length; i++) f += c[(i / 2) | 0];
let g = 0;
for (let i = 0; i < c.length; i++) {
  const h = () => i;
  g += h();
}

const d = [5, 6, 7, 8];
let m = 0;
for (let i = 0; i < d.length; i++) {
  for (let j = i + 1; j < d.length; j++) {
    m += d[j];
    d[j] = 0;
  }
}
console.log("tri=" + String(tri) + " off=" + String(off) + " sq=" + String(sq) +
        " w=" + String(w) + " t=" + String(t) + " f=" + String(f) +
        " g=" + String(g) + " m=" + String(m) + " d=" + d.join(","));
