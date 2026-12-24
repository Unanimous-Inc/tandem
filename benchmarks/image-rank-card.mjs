// The same rank card as benchmarks/image-rank-card.tdm, drawn by @napi-rs/canvas
// (Skia) on the same box, so the drawing layer has a reference to be measured
// against rather than a claim.
//
//   node benchmarks/image-rank-card.mjs [reps] [out.png]
//
// The dependency is not vendored: install it wherever you like and point
// NAPI_CANVAS at it, or have it resolvable from this directory.
//   npm i @napi-rs/canvas
//   NAPI_CANVAS=/path/to/node_modules/@napi-rs/canvas node benchmarks/image-rank-card.mjs

import { createRequire } from "node:module";
import { writeFileSync } from "node:fs";

const require = createRequire(import.meta.url);
const canvasPath = process.env.NAPI_CANVAS || "@napi-rs/canvas";
const { createCanvas, GlobalFonts, loadImage } = require(canvasPath);

const FONT = "DejaVu Sans";

function makeCard() {
  const W = 1200;
  const H = 630;
  const c = createCanvas(W, H);
  const g = c.getContext("2d");

  const bg = g.createLinearGradient(0, 0, 0, H);
  bg.addColorStop(0, "rgb(12,17,32)");
  bg.addColorStop(1, "rgb(26,42,74)");
  g.fillStyle = bg;
  g.fillRect(0, 0, W, H);

  const top = g.createLinearGradient(0, 0, W, 0);
  top.addColorStop(0, "rgb(250,204,21)");
  top.addColorStop(1, "rgb(217,119,6)");
  g.fillStyle = top;
  g.fillRect(0, 0, W, 6);

  g.strokeStyle = "rgba(255,255,255,0.07)";
  g.lineWidth = 2;
  g.beginPath();
  g.roundRect(24, 24, W - 48, H - 48, 28);
  g.stroke();

  g.fillStyle = "rgb(148,163,184)";
  g.textAlign = "left";
  g.font = `20px "${FONT}"`;
  g.fillText("TANDEM RANK", 80, 104);

  g.textAlign = "right";
  g.fillText("GLOBAL RANK", W - 80, 104);

  g.fillStyle = "rgb(248,250,252)";
  g.textAlign = "left";
  g.font = `88px "${FONT}"`;
  g.fillText("Level 42", 80, 240);

  g.fillStyle = "rgb(148,163,184)";
  g.font = `28px "${FONT}"`;
  g.fillText("Diamond League - Season 3", 80, 300);

  g.fillStyle = "rgb(250,204,21)";
  g.textAlign = "right";
  g.font = `80px "${FONT}"`;
  g.fillText("#1,204", W - 80, 240);

  g.fillStyle = "rgb(30,41,59)";
  g.beginPath();
  g.roundRect(80, 400, 1040, 18, 9);
  g.fill();

  const bar = g.createLinearGradient(80, 0, 724, 0);
  bar.addColorStop(0, "rgb(250,204,21)");
  bar.addColorStop(1, "rgb(234,88,12)");
  g.fillStyle = bar;
  g.beginPath();
  g.roundRect(80, 400, 644, 18, 9);
  g.fill();

  g.fillStyle = "rgb(241,245,249)";
  g.textAlign = "left";
  g.font = `24px "${FONT}"`;
  g.fillText("XP 62,400 / 100,000", 80, 470);

  g.fillStyle = "rgb(250,204,21)";
  g.textAlign = "right";
  g.fillText("62%", W - 80, 470);

  return c;
}

function makeSource() {
  const c = createCanvas(1024, 1024);
  const g = c.getContext("2d");
  const bg = g.createLinearGradient(0, 0, 1024, 1024);
  bg.addColorStop(0, "rgb(34,211,238)");
  bg.addColorStop(1, "rgb(30,64,175)");
  g.fillStyle = bg;
  g.fillRect(0, 0, 1024, 1024);
  g.fillStyle = "rgb(250,204,21)";
  g.beginPath();
  g.arc(512, 512, 300, 0, Math.PI * 2);
  g.closePath();
  g.fill();
  return c.toBuffer("image/png");
}

const reps = process.argv[2] !== undefined ? Number(process.argv[2]) : 3;
const out = process.argv[3];

GlobalFonts.loadFontsFromDir("/usr/share/fonts");
const sourcePng = makeSource();

let bytes = 0;
let jpegBytes = 0;
const start = Date.now();
for (let i = 0; i < reps; i++) {
  const card = makeCard();
  const png = card.toBuffer("image/png");
  const decoded = await loadImage(sourcePng);
  const small = createCanvas(320, 320);
  small.getContext("2d").drawImage(decoded, 0, 0, 320, 320);
  const jpeg = small.toBuffer("image/jpeg", 85);
  bytes = png.length;
  jpegBytes = jpeg.length;
}
const elapsed = Date.now() - start;

console.log(`rank card 1200x630 png ${bytes} bytes, 320x320 jpeg ${jpegBytes} bytes`);
console.log(`elapsed: ${elapsed} ms (${(elapsed / reps).toFixed(2)} ms per iteration)`);

if (out) {
  const png = makeCard().toBuffer("image/png");
  writeFileSync(out, png);
  console.log(`saved ${png.length} bytes to ${out}`);
}
