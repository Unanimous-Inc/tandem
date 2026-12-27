#!/usr/bin/env bun
// Scroll-performance bench for the home page's merge section (FIG. 03: four
// language cards, one line each, merging into the Tandem card).
//
// Drives a fixed 20 px-per-frame scroll (about 1200 px/s at 60 fps) through
// the 300vh merge section in headless Chromium and prints the frame-time
// percentiles beside the machine's 1-minute load average, because a shared
// laptop shows its neighbours in the numbers.
//
//   bun scripts/merge-scroll-bench.mjs --base http://127.0.0.1:4630
//   bun scripts/merge-scroll-bench.mjs --before http://127.0.0.1:4631 \
//       --after http://127.0.0.1:4632 --rounds 4
//
// CHROME_PATH and PLAYWRIGHT_CORE override the browser and playwright-core
// locations, as in scripts/qa-audit.mjs.

import { existsSync, readFileSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';

const args = process.argv.slice(2);
const arg = (name, fallback) => {
  const at = args.indexOf(name);
  return at >= 0 && args[at + 1] ? args[at + 1] : fallback;
};
const root = resolve(import.meta.dir, '..');
const rounds = Math.max(1, Number(arg('--rounds', '3')));
const jsonPath = arg('--json', '');
const targets = [];
const before = arg('--before', '');
const after = arg('--after', '');
const base = arg('--base', 'http://127.0.0.1:4630');
if (before) targets.push({ label: 'before', url: before });
if (after) targets.push({ label: 'after', url: after });
if (!targets.length) targets.push({ label: 'site', url: base });

const load = () => {
  try {
    return readFileSync('/proc/loadavg', 'utf8').trim().split(' ').slice(0, 3).join(' ');
  } catch {
    return 'n/a';
  }
};

const loadPlaywright = async () => {
  const candidates = [
    process.env.PLAYWRIGHT_CORE,
    join(root, 'node_modules/playwright-core/index.mjs'),
    '/home/arti/.bun/install/global/node_modules/playwright-core/index.mjs',
    'playwright-core',
  ].filter(Boolean);
  for (const candidate of candidates) {
    try {
      if (candidate.startsWith('/') && !existsSync(candidate)) continue;
      return await import(candidate);
    } catch {
      /* try the next candidate */
    }
  }
  throw new Error('playwright-core not found; set PLAYWRIGHT_CORE or install it');
};

const chromePath = () => {
  if (process.env.CHROME_PATH) return process.env.CHROME_PATH;
  for (const candidate of [
    '/usr/lib/ardia/chrome',
    '/usr/bin/chromium',
    '/usr/bin/chromium-browser',
    '/usr/bin/google-chrome',
  ]) {
    if (existsSync(candidate)) return candidate;
  }
  return undefined;
};

const { chromium } = await loadPlaywright();
const browser = await chromium.launch({
  executablePath: chromePath(),
  headless: true,
  args: ['--no-sandbox'],
});

const rows = [];
for (let round = 1; round <= rounds; round++) {
  for (const target of targets) {
    const context = await browser.newContext({ viewport: { width: 1440, height: 900 }, deviceScaleFactor: 1 });
    await context.addInitScript(() => {
      try {
        localStorage.setItem('tandem-tour', 'done');
      } catch {
        /* storage can be unavailable */
      }
    });
    const page = await context.newPage();
    await page.goto(target.url, { waitUntil: 'load' });
    await page.waitForTimeout(1500);
    const loadAtStart = load();
    const stats = await page.evaluate(async () => {
      const section = document.querySelector('.site-merge');
      if (!section) throw new Error('no .site-merge on the page');
      const start = section.getBoundingClientRect().top + window.scrollY;
      const travel = section.offsetHeight - window.innerHeight;
      window.scrollTo(0, start - 320);
      await new Promise((resolve) => requestAnimationFrame(() => requestAnimationFrame(resolve)));
      const deltas = [];
      let last = 0;
      let y = window.scrollY;
      await new Promise((resolve) => {
        const tick = (time) => {
          if (last) deltas.push(time - last);
          last = time;
          y += 20;
          window.scrollTo(0, y);
          if (deltas.length < 180) requestAnimationFrame(tick);
          else resolve();
        };
        requestAnimationFrame(tick);
      });
      const inSection = deltas.slice(16, 16 + Math.round(travel / 20));
      const sorted = [...inSection].sort((a, b) => a - b);
      const sum = inSection.reduce((a, b) => a + b, 0);
      return {
        frames: inSection.length,
        avgMs: +(sum / inSection.length).toFixed(2),
        medianMs: +sorted[Math.floor(sorted.length / 2)].toFixed(2),
        p95Ms: +sorted[Math.floor(sorted.length * 0.95)].toFixed(2),
        fps: +(1000 / (sum / inSection.length)).toFixed(1),
        over20: sorted.filter((v) => v > 20).length,
      };
    });
    const row = { round, ...target, load: loadAtStart, ...stats };
    rows.push(row);
    console.log(
      `round ${round} ${target.label.padEnd(6)} ${String(row.fps).padStart(5)} fps  avg ${String(row.avgMs).padStart(6)} ms  p95 ${String(row.p95Ms).padStart(6)} ms  >20ms ${String(row.over20).padStart(2)}/${row.frames}  load ${row.load}`,
    );
    await context.close();
  }
}

const median = (list, key) => {
  const sorted = list.map((row) => row[key]).sort((a, b) => a - b);
  return sorted[Math.floor(sorted.length / 2)];
};
const summary = {};
for (const target of targets) {
  const list = rows.filter((row) => row.label === target.label);
  summary[target.label] = {
    url: target.url,
    rounds: list.length,
    fps: median(list, 'fps'),
    avgMs: median(list, 'avgMs'),
    medianMs: median(list, 'medianMs'),
    p95Ms: median(list, 'p95Ms'),
    over20: median(list, 'over20'),
    load: list[Math.floor(list.length / 2)].load,
  };
  console.log(`median ${target.label.padEnd(6)} ${summary[target.label].fps} fps, avg ${summary[target.label].avgMs} ms, p95 ${summary[target.label].p95Ms} ms, load ${summary[target.label].load}`);
}
if (jsonPath) writeFileSync(jsonPath, JSON.stringify({ summary, rounds: rows }, null, 2));
await browser.close();
