#!/usr/bin/env bun
// Renders the 1200x630 Open Graph cards in public/media from scripts/og-card.html
// in headless Chromium, in the Cyanotype language (Field Cobalt, Anton, Plex Mono).
//
//   bun scripts/build-og.mjs
//
// CHROME_PATH and PLAYWRIGHT_CORE override the browser and playwright-core
// locations, as scripts/qa-audit.mjs does.

import { existsSync, mkdirSync, readFileSync } from 'node:fs';
import { join, resolve } from 'node:path';

const root = resolve(import.meta.dir, '..');
const repo = resolve(root, '..');
const fontsDir = join(repo, 'brand/design-system/fonts');
const outDir = join(root, 'public/media');
const template = readFileSync(join(import.meta.dir, 'og-card.html'), 'utf8');

const width = 1200;
const height = 630;

const VARIANTS = [
  {
    file: 'og-card.png',
    sheet: '01',
    eyebrow: 'A language that compiles to native code',
    title: 'Tandem',
    size: 188,
    subtitle: 'TypeScript-flavoured. One file, one binary, no VM.',
    foot: 'One file · One binary · No VM',
  },
  {
    file: 'og-docs.png',
    sheet: '06',
    eyebrow: 'Construction sheet · Documentation',
    title: 'Docs',
    size: 188,
    subtitle: 'Guides and reference for main, after Tandem 4.13.0.',
    foot: 'Guides · Language · Tooling · Library',
  },
  {
    file: 'og-language.png',
    sheet: '02',
    eyebrow: 'Construction sheet · Language',
    title: 'Language',
    size: 146,
    subtitle: 'Static types, strings, collections, classes, coroutines and async.',
    foot: 'Types · Collections · Coroutines · Async',
  },
  {
    file: 'og-benchmarks.png',
    sheet: '03',
    eyebrow: 'Construction sheet · Benchmarks',
    title: 'Benchmarks',
    size: 124,
    subtitle: '2 of 22 rows at or under 1.00x C. Geomean tandem/C 2.08x.',
    foot: '22 rows · Medians of 5 rounds · The honest table',
  },
  {
    file: 'og-install.png',
    sheet: '04',
    eyebrow: 'Construction sheet · Install',
    title: 'Install',
    size: 162,
    subtitle: 'One command on Linux x86-64, macOS arm64 and macOS x86_64.',
    foot: 'Linux x86-64 · macOS arm64 · macOS x86_64',
  },
  {
    file: 'og-releases.png',
    sheet: '07',
    eyebrow: 'Construction sheet · Releases',
    title: 'Releases',
    size: 146,
    subtitle: 'The latest release, every asset, the install commands and earlier releases.',
    foot: 'Linux x86-64 · macOS arm64 · macOS x86_64 · Rolling release',
  },
  {
    file: 'og-sponsors.png',
    sheet: '05',
    eyebrow: 'Construction sheet · Supporters',
    title: 'Sponsors',
    size: 146,
    subtitle: 'Sentry and OSS Club · Winter ’27 support Tandem.',
    foot: 'Sentry · OSS Club · MIT licence',
  },
];

const fontUri = (name) => `data:font/ttf;base64,${readFileSync(join(fontsDir, name)).toString('base64')}`;
const fonts = {
  anton: fontUri('Anton-Regular.ttf'),
  plex: fontUri('IBMPlexMono-Regular.ttf'),
  plexSemi: fontUri('IBMPlexMono-SemiBold.ttf'),
};

const escapeHtml = (value) =>
  String(value).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');

const renderCard = (variant) => {
  const values = {
    anton: fonts.anton,
    plex: fonts.plex,
    plexSemi: fonts.plexSemi,
    sheet: escapeHtml(variant.sheet),
    eyebrow: escapeHtml(variant.eyebrow),
    title: escapeHtml(variant.title),
    size: String(variant.size),
    subtitle: escapeHtml(variant.subtitle),
    foot: escapeHtml(variant.foot),
  };
  return template.replace(/\{\{(\w+)\}\}/g, (match, key) => (key in values ? values[key] : match));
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

mkdirSync(outDir, { recursive: true });
const { chromium } = await loadPlaywright();
const browser = await chromium.launch({
  executablePath: chromePath(),
  headless: true,
  args: ['--no-sandbox', '--disable-gpu', '--hide-scrollbars', '--font-render-hinting=none'],
});

try {
  for (const variant of VARIANTS) {
    const page = await browser.newPage({ viewport: { width, height }, deviceScaleFactor: 1 });
    await page.setContent(renderCard(variant), { waitUntil: 'load' });
    await page.evaluate(() => document.fonts.ready);
    const output = join(outDir, variant.file);
    await page.screenshot({ path: output, type: 'png', clip: { x: 0, y: 0, width, height } });
    console.log(`wrote ${variant.file}`);
    await page.close();
  }
} finally {
  await browser.close();
}
