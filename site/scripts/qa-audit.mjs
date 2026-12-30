#!/usr/bin/env bun
// Real-browser audit of the built site: routes x viewports for horizontal
// overflow, console errors, missing h1 and broken links, plus a keyboard-only
// smoke of the onboarding tour at desktop and mobile sizes.
//
//   bun run audit                         # audits ./dist on a local port
//   bun scripts/qa-audit.mjs --base http://127.0.0.1:4630
//   bun scripts/qa-audit.mjs --json out.json
//
// CHROME_PATH and PLAYWRIGHT_CORE override the browser and playwright-core
// locations. playwright and playwright-core are devDependencies of this package,
// so `bun install` provides the loader; the CI job installs Chromium with
// `bunx playwright install --with-deps chromium` and sets CHROME_PATH to it.

import { existsSync, readdirSync, readFileSync, statSync } from 'node:fs';
import { extname, join, normalize, relative, resolve, sep } from 'node:path';

const args = process.argv.slice(2);
const arg = (name, fallback) => {
  const at = args.indexOf(name);
  return at >= 0 && args[at + 1] ? args[at + 1] : fallback;
};
const jsonPath = arg('--json', '');
const root = resolve(import.meta.dir, '..');
const dist = join(root, 'dist');

const ROUTES = [
  '/',
  '/language',
  '/benchmarks',
  '/playground',
  '/docs',
  '/docs/start-here/introduction/',
  '/docs/start-here/install/',
  '/docs/start-here/first-program/',
  '/docs/start-here/cli/',
  '/docs/start-here/best-use-cases/',
  '/docs/language/coroutines-and-generators/',
  '/docs/language/standard-library/',
  '/docs/language/ffi/',
  '/docs/guides/toon/',
  '/docs/guides/db-tables/',
  '/docs/guides/networking/',
  '/docs/tooling/benchmarks/',
  '/docs/tooling/architecture/',
  '/install',
  '/releases',
  '/sponsors',
  '/__qa-missing__',
  '/AGENTS.md',
];
const MISSING_ROUTE = '/__qa-missing__';
const VIEWPORTS = [
  { name: '1440', width: 1440, height: 900 },
  { name: '1280', width: 1280, height: 800 },
  { name: '768', width: 768, height: 1024 },
  { name: '390', width: 390, height: 844, mobile: true },
];

const exists = (p) => {
  try {
    return statSync(p).isFile();
  } catch {
    return false;
  }
};

const resolveFile = (pathname) => {
  const clean = normalize(decodeURIComponent(pathname)).replace(/^(\.\.(\/|\\|$))+/, '');
  const direct = join(dist, clean);
  if (exists(direct)) return direct;
  if (exists(join(direct, 'index.html'))) return join(direct, 'index.html');
  const withSlash = join(dist, clean, 'index.html');
  if (exists(withSlash)) return withSlash;
  return null;
};

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.jpg': 'image/jpeg',
  '.jpeg': 'image/jpeg',
  '.webp': 'image/webp',
  '.mp4': 'video/mp4',
  '.webm': 'video/webm',
  '.woff2': 'font/woff2',
  '.txt': 'text/plain; charset=utf-8',
  '.md': 'text/markdown; charset=utf-8',
  '.sh': 'text/x-shellscript; charset=utf-8',
};

const startServer = () => {
  let fallback = null;
  try {
    fallback = readFileSync(join(dist, '404.html'));
  } catch {
    fallback = null;
  }
  return Bun.serve({
    port: 0,
    hostname: '127.0.0.1',
    idleTimeout: 120,
    fetch(request) {
      const url = new URL(request.url);
      const file = resolveFile(url.pathname);
      if (file) {
        const headers = { 'content-type': MIME[extname(file)] ?? 'application/octet-stream' };
        return new Response(Bun.file(file), { status: 200, headers });
      }
      return new Response(fallback ?? 'not found', {
        status: 404,
        headers: { 'content-type': 'text/html; charset=utf-8' },
      });
    },
  });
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
      if (candidate.startsWith('/') && !exists(candidate)) continue;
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
    if (exists(candidate)) return candidate;
  }
  return undefined;
};

const base = arg('--base', '');
const server = base ? null : startServer();
const baseUrl = (base || `http://127.0.0.1:${server.port}`).replace(/\/$/, '');

const { chromium } = await loadPlaywright();
const browser = await chromium.launch({
  executablePath: chromePath(),
  headless: true,
  args: ['--no-sandbox', '--disable-gpu', '--hide-scrollbars'],
});

const report = {
  base: baseUrl,
  startedAt: new Date().toISOString(),
  viewports: {},
  links: {},
  tour: {},
  failures: [],
};
const fail = (message) => {
  report.failures.push(message);
  console.error(`FAIL ${message}`);
};

// SEO audit: every built HTML page carries a title, a description, an absolute
// canonical URL, Open Graph and Twitter card tags, an og:image that is a real
// 1200x630 PNG in dist, and appears in the sitemap. robots.txt points at the
// sitemap, 404 is noindex, and the home and docs pages carry parseable JSON-LD.
const auditSeo = () => {
  const pages = [];
  const walk = (dir) => {
    for (const name of readdirSync(dir)) {
      const full = join(dir, name);
      if (statSync(full).isDirectory()) {
        if (name.startsWith('_')) continue;
        walk(full);
      } else if (name.endsWith('.html')) {
        pages.push(full);
      }
    }
  };
  if (existsSync(dist)) walk(dist);

  const routeOf = (file) => {
    const rel = relative(dist, file).split(sep).join('/');
    if (rel === 'index.html') return '/';
    if (rel === '404.html') return '/404/';
    return `/${rel.replace(/(^|\/)index\.html$/, '$1')}`;
  };
  const decode = (value) =>
    value
      .replace(/&amp;/g, '&')
      .replace(/&quot;/g, '"')
      .replace(/&#39;|&#x27;/g, "'")
      .replace(/&lt;/g, '<')
      .replace(/&gt;/g, '>');
  const meta = (html, key) => {
    for (const match of html.matchAll(/<meta\b[^>]*>/gi)) {
      const tag = match[0];
      if (!new RegExp(`(?:name|property)=["']${key}["']`, 'i').test(tag)) continue;
      const content = tag.match(/content="([^"]*)"/i);
      if (content) return decode(content[1]);
    }
    return '';
  };
  const canonicalOf = (html) => {
    for (const match of html.matchAll(/<link\b[^>]*>/gi)) {
      const tag = match[0];
      if (!/rel=["']canonical["']/i.test(tag)) continue;
      const href = tag.match(/href="([^"]*)"/i);
      if (href) return decode(href[1]);
    }
    return '';
  };
  const pngSize = (buffer) => {
    if (buffer.length < 24 || buffer.toString('ascii', 12, 16) !== 'IHDR') return null;
    return { width: buffer.readUInt32BE(16), height: buffer.readUInt32BE(20) };
  };
  const jsonLd = (html) => {
    const blocks = [];
    for (const match of html.matchAll(/<script\b[^>]*type="application\/ld\+json"[^>]*>([\s\S]*?)<\/script>/gi)) {
      try {
        blocks.push(JSON.parse(match[1].trim()));
      } catch {
        blocks.push(null);
      }
    }
    return blocks;
  };

  const sitemapFile = join(dist, 'sitemap.xml');
  const sitemapPaths = new Set();
  if (!existsSync(sitemapFile)) {
    fail('seo: dist/sitemap.xml is missing');
  } else {
    const xml = readFileSync(sitemapFile, 'utf8');
    for (const match of xml.matchAll(/<loc>([^<]+)<\/loc>/g)) {
      try {
        sitemapPaths.add(new URL(decode(match[1])).pathname);
      } catch {
        fail(`seo: sitemap has an invalid <loc> ${match[1]}`);
      }
    }
    if (!sitemapPaths.size) fail('seo: sitemap lists no URLs');
  }

  const robotsFile = join(dist, 'robots.txt');
  let robotsSitemap = '';
  if (!existsSync(robotsFile)) {
    fail('seo: dist/robots.txt is missing');
  } else {
    const robots = readFileSync(robotsFile, 'utf8');
    if (!/^Allow:\s*\/\s*$/m.test(robots)) fail('seo: robots.txt does not allow all crawlers');
    const sitemapLine = robots.match(/^Sitemap:\s*(\S+)\s*$/m);
    robotsSitemap = sitemapLine ? sitemapLine[1] : '';
    if (!robotsSitemap) fail('seo: robots.txt does not point at a sitemap');
  }

  const imageCache = new Map();
  const checkImage = (url) => {
    if (!url) return 'missing';
    let pathname;
    try {
      pathname = new URL(url).pathname;
    } catch {
      return `not absolute (${url})`;
    }
    if (imageCache.has(pathname)) return imageCache.get(pathname);
    const file = resolveFile(pathname);
    let verdict = '';
    if (!file) {
      verdict = `does not exist in dist (${pathname})`;
    } else {
      const size = pngSize(readFileSync(file));
      if (!size) verdict = `is not a PNG (${pathname})`;
      else if (size.width !== 1200 || size.height !== 630) verdict = `is ${size.width}x${size.height}, expected 1200x630 (${pathname})`;
    }
    imageCache.set(pathname, verdict);
    return verdict;
  };

  let siteOrigin = '';
  if (existsSync(sitemapFile)) {
    const first = readFileSync(sitemapFile, 'utf8').match(/<loc>([^<]+)<\/loc>/);
    if (first) {
      try {
        siteOrigin = new URL(decode(first[1])).origin;
      } catch {
        siteOrigin = '';
      }
    }
  }
  if (!siteOrigin) {
    const home = join(dist, 'index.html');
    const canonical = existsSync(home) ? canonicalOf(readFileSync(home, 'utf8')) : '';
    try {
      siteOrigin = canonical ? new URL(canonical).origin : '';
    } catch {
      siteOrigin = '';
    }
  }

  const pageRoutes = new Set();
  for (const file of pages.sort()) {
    const route = routeOf(file);
    pageRoutes.add(route);
    const html = readFileSync(file, 'utf8');
    const is404 = route === '/404/';
    const isDoc = route.startsWith('/docs/') && route !== '/docs/';

    const title = html.match(/<title>([\s\S]*?)<\/title>/i)?.[1].trim() ?? '';
    if (!title) fail(`seo ${route}: missing <title>`);
    const description = meta(html, 'description').trim();
    if (!description) fail(`seo ${route}: missing meta description`);

    const canonical = canonicalOf(html);
    if (!canonical) {
      fail(`seo ${route}: missing canonical link`);
    } else {
      try {
        const url = new URL(canonical);
        if (siteOrigin && url.origin !== siteOrigin) fail(`seo ${route}: canonical origin ${url.origin}, expected ${siteOrigin}`);
        if (url.pathname !== route) fail(`seo ${route}: canonical path ${url.pathname}, expected ${route}`);
      } catch {
        fail(`seo ${route}: canonical is not an absolute URL (${canonical})`);
      }
    }

    for (const key of ['og:title', 'og:description', 'og:url', 'og:type']) {
      if (!meta(html, key)) fail(`seo ${route}: missing ${key}`);
    }
    if (meta(html, 'og:title') && meta(html, 'og:title') !== title) fail(`seo ${route}: og:title differs from <title>`);
    if (meta(html, 'og:url') !== canonical) fail(`seo ${route}: og:url is ${meta(html, 'og:url') || 'missing'}, expected ${canonical}`);
    const ogType = meta(html, 'og:type');
    if (isDoc && ogType !== 'article') fail(`seo ${route}: og:type is ${ogType || 'missing'}, expected article`);

    const image = meta(html, 'og:image');
    const imageProblem = checkImage(image);
    if (imageProblem) fail(`seo ${route}: og:image ${imageProblem}`);
    if (meta(html, 'og:image:width') !== '1200' || meta(html, 'og:image:height') !== '630') {
      fail(`seo ${route}: og:image:width/height must be 1200x630`);
    }
    if (!meta(html, 'og:image:alt')) fail(`seo ${route}: missing og:image:alt`);

    if (meta(html, 'twitter:card') !== 'summary_large_image') fail(`seo ${route}: twitter:card is not summary_large_image`);
    if (meta(html, 'twitter:image') !== image) fail(`seo ${route}: twitter:image differs from og:image`);

    const robots = meta(html, 'robots');
    if (is404) {
      if (!/\bnoindex\b/.test(robots)) fail('seo /404/: missing robots noindex');
    } else {
      if (/\bnoindex\b/.test(robots)) fail(`seo ${route}: is noindex`);
      if (sitemapPaths.size && !sitemapPaths.has(route)) fail(`seo ${route}: missing from sitemap.xml`);
    }

    const blocks = jsonLd(html);
    if (blocks.some((block) => block === null)) fail(`seo ${route}: JSON-LD block does not parse`);
    const types = blocks.filter(Boolean).map((block) => block['@type']);
    if (route === '/') {
      for (const type of ['WebSite', 'SoftwareApplication']) {
        if (!types.includes(type)) fail(`seo ${route}: missing ${type} JSON-LD`);
      }
      const app = blocks.find((block) => block && block['@type'] === 'SoftwareApplication');
      if (app) {
        for (const key of ['name', 'description', 'url', 'license', 'operatingSystem']) {
          if (!app[key]) fail(`seo ${route}: SoftwareApplication JSON-LD is missing ${key}`);
        }
      }
    }
    if (isDoc) {
      for (const type of ['TechArticle', 'BreadcrumbList']) {
        if (!types.includes(type)) fail(`seo ${route}: missing ${type} JSON-LD`);
      }
      const article = blocks.find((block) => block && block['@type'] === 'TechArticle');
      if (article) {
        if (article.url !== canonical) fail(`seo ${route}: TechArticle url differs from canonical`);
        if (!article.headline || !article.description) fail(`seo ${route}: TechArticle JSON-LD is missing headline or description`);
      }
      const crumbs = blocks.find((block) => block && block['@type'] === 'BreadcrumbList');
      if (crumbs && (!Array.isArray(crumbs.itemListElement) || crumbs.itemListElement.length < 2)) {
        fail(`seo ${route}: BreadcrumbList has fewer than two items`);
      }
    }
  }

  for (const path of sitemapPaths) {
    if (!pageRoutes.has(path)) fail(`seo sitemap: ${path} has no built page`);
  }
  if (robotsSitemap) {
    let sitemapPath = '';
    try {
      sitemapPath = new URL(robotsSitemap).pathname;
    } catch {
      sitemapPath = '';
    }
    if (sitemapPath !== '/sitemap.xml') fail(`seo robots.txt: Sitemap points at ${robotsSitemap}, expected /sitemap.xml`);
    if (siteOrigin && !robotsSitemap.startsWith(`${siteOrigin}/`)) fail(`seo robots.txt: Sitemap origin differs from ${siteOrigin}`);
  }

  report.seo = {
    pages: pages.length,
    sitemapUrls: sitemapPaths.size,
    robotsSitemap,
  };
  return report.seo;
};

auditSeo();

const pageAudit = async (page, route, viewport) => {
  const errors = [];
  const onConsole = (msg) => {
    if (msg.type() !== 'error') return;
    // The expected 404 document load logs a resource error in Chromium; page
    // status and the link crawl cover real missing resources.
    if (msg.text().startsWith('Failed to load resource')) return;
    errors.push(`console: ${msg.text()}`);
  };
  const onPageError = (err) => errors.push(`pageerror: ${err.message}`);
  page.on('console', onConsole);
  page.on('pageerror', onPageError);
  let status = 0;
  try {
    const response = await page.goto(`${baseUrl}${route}`, { waitUntil: 'domcontentloaded', timeout: 45000 });
    status = response ? response.status() : 0;
    await page.waitForTimeout(route === MISSING_ROUTE ? 700 : 500);
  } catch (error) {
    errors.push(`navigation: ${error.message}`);
  }
  const isDoc = !route.endsWith('.md');
  const info = await page.evaluate(
    ({ isDoc, mobile }) => {
      const vw = window.innerWidth;
      const overflow = Math.max(0, document.documentElement.scrollWidth - vw);
      let offenders = [];
      if (overflow > 1) {
        const seen = new Map();
        for (const el of document.querySelectorAll('body *')) {
          const style = getComputedStyle(el);
          if (style.display === 'none' || style.visibility === 'hidden' || style.position === 'fixed') continue;
          const rect = el.getBoundingClientRect();
          if (rect.width === 0 || rect.height === 0) continue;
          const right = rect.right + window.scrollX;
          const left = rect.left + window.scrollX;
          const rightOver = right - document.documentElement.clientWidth;
          const leftOver = -left;
          const over = Math.max(rightOver, leftOver);
          if (over > 2) {
            const key = `${el.tagName.toLowerCase()}.${String(el.className || '').split(/\s+/).slice(0, 2).join('.')}`;
            if (!seen.has(key) || seen.get(key) < over) {
              seen.set(key, Math.round(over));
            }
          }
        }
        offenders = [...seen.entries()]
          .sort((a, b) => b[1] - a[1])
          .slice(0, 6)
          .map(([el, over]) => `${el} +${over}px`);
      }
      const h1s = [...document.querySelectorAll('h1')].map((el) => el.textContent.trim().replace(/\s+/g, ' ').slice(0, 70));
      const links = [...document.querySelectorAll('a[href]')].map((a) => a.getAttribute('href') || '');
      const missingHash = [];
      for (const href of links) {
        if (!href.startsWith('#') || href.length < 2) continue;
        const id = decodeURIComponent(href.slice(1));
        if (!document.getElementById(id)) missingHash.push(href);
      }
      // Text on cobalt: the field surface must carry readable copy (WCAG AA).
      const parseColor = (c) => {
        const m = c.match(/rgba?\(([^)]+)\)/);
        if (!m) return null;
        const p = m[1].split(',').map(Number);
        return { r: p[0], g: p[1], b: p[2], a: p.length > 3 ? p[3] : 1 };
      };
      const luminance = ({ r, g, b }) => {
        const f = (v) => {
          v /= 255;
          return v <= 0.04045 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * f(r) + 0.7152 * f(g) + 0.0722 * f(b);
      };
      const blend = (fg, bg) => ({
        r: fg.r * fg.a + bg.r * (1 - fg.a),
        g: fg.g * fg.a + bg.g * (1 - fg.a),
        b: fg.b * fg.a + bg.b * (1 - fg.a),
        a: 1,
      });
      const effectiveBg = (el) => {
        let bg = { r: 7, g: 10, b: 15, a: 1 };
        let n = el;
        const stack = [];
        while (n && n !== document.documentElement) {
          const c = parseColor(getComputedStyle(n).backgroundColor);
          if (c && c.a > 0) stack.push(c);
          n = n.parentElement;
        }
        stack.reverse();
        for (const c of stack) bg = blend(c, bg);
        return bg;
      };
      const cobaltContrast = [];
      if (isDoc) {
        const seen = new Set();
        const walker = document.createTreeWalker(document.body, NodeFilter.SHOW_TEXT);
        let node;
        while ((node = walker.nextNode())) {
          const text = node.textContent.trim();
          if (text.length < 2) continue;
          const el = node.parentElement;
          if (!el || seen.has(el)) continue;
          seen.add(el);
          const style = getComputedStyle(el);
          if (style.display === 'none' || style.visibility === 'hidden' || Number(style.opacity) < 0.5) continue;
          const rect = el.getBoundingClientRect();
          if (rect.width === 0 || rect.height === 0) continue;
          const bg = effectiveBg(el);
          const onCobalt = bg.b > 170 && bg.r < 110 && bg.b > bg.r * 2.5;
          if (!onCobalt) continue;
          const fg = parseColor(style.color);
          if (!fg) continue;
          const a = luminance(blend(fg, bg));
          const b = luminance(bg);
          const ratio = (Math.max(a, b) + 0.05) / (Math.min(a, b) + 0.05);
          const size = parseFloat(style.fontSize);
          const weight = parseInt(style.fontWeight) || 400;
          const need = size >= 24 || (size >= 18.66 && weight >= 700) ? 3 : 4.5;
          if (ratio < need) {
            cobaltContrast.push(`${text.slice(0, 24)} ${ratio.toFixed(2)}:1 < ${need}:1`);
          }
        }
      }
      let smallTargets = [];
      if (mobile) {
        const seen = new Map();
        const nodes = document.querySelectorAll(
          'a[href], button, [role="button"], input:not([type="hidden"]), select, summary, .cy-copy',
        );
        for (const el of nodes) {
          const style = getComputedStyle(el);
          if (style.display === 'none' || style.visibility === 'hidden' || style.opacity === '0') continue;
          if (el.closest('[hidden]')) continue;
          // Inline links inside running prose keep the WCAG 2.5.8 inline exception.
          if (
            el.tagName === 'A' &&
            style.display === 'inline' &&
            !el.closest('nav') &&
            el.closest('p, li, .cy-prose, .cy-callout')
          ) {
            continue;
          }
          const rect = el.getBoundingClientRect();
          if (rect.width === 0 || rect.height === 0) continue;
          if (rect.width < 40 || rect.height < 40) {
            const label = (el.getAttribute('aria-label') || el.textContent || el.tagName).trim().replace(/\s+/g, ' ').slice(0, 36);
            const key = `${label} (${Math.round(rect.width)}x${Math.round(rect.height)})`;
            seen.set(key, (seen.get(key) || 0) + 1);
          }
        }
        smallTargets = [...seen.entries()].map(([k, n]) => (n > 1 ? `${k} x${n}` : k)).slice(0, 20);
      }
      return {
        title: document.title,
        overflow,
        offenders,
        h1s,
        links,
        missingHash,
        smallTargets,
        cobaltContrast: cobaltContrast.slice(0, 5),
        tourVisible: (() => {
          const tour = document.querySelector('[data-onboarding]');
          return !!tour && !tour.hidden && !document.documentElement.classList.contains('tour-pending');
        })(),
      };
    },
    { isDoc, mobile: !!viewport.mobile },
  );
  page.off('console', onConsole);
  page.off('pageerror', onPageError);
  const expected = route === MISSING_ROUTE ? 404 : 200;
  const entry = {
    status,
    title: info.title,
    overflow: info.overflow,
    offenders: info.offenders,
    h1Count: info.h1s.length,
    h1: info.h1s[0] || '',
    errors,
    missingHash: info.missingHash,
    smallTargets: info.smallTargets,
    cobaltContrast: info.cobaltContrast,
  };
  if (status !== expected) fail(`${viewport.name} ${route}: status ${status}, expected ${expected}`);
  if (errors.length) fail(`${viewport.name} ${route}: ${errors.length} console error(s): ${errors[0]}`);
  if (info.overflow > 1) fail(`${viewport.name} ${route}: horizontal overflow ${info.overflow}px (${info.offenders.join(', ')})`);
  if (isDoc && info.h1s.length === 0) fail(`${viewport.name} ${route}: missing h1`);
  if (isDoc && info.h1s.length > 1) fail(`${viewport.name} ${route}: ${info.h1s.length} h1 elements`);
  if (info.missingHash.length) fail(`${viewport.name} ${route}: broken anchors ${info.missingHash.join(', ')}`);
  if (info.smallTargets.length) fail(`${viewport.name} ${route}: tap targets under 40px: ${info.smallTargets.slice(0, 5).join('; ')}`);
  if (info.cobaltContrast.length) fail(`${viewport.name} ${route}: text on cobalt below AA: ${info.cobaltContrast.slice(0, 3).join('; ')}`);
  if (info.tourVisible && route !== '/' ) fail(`${viewport.name} ${route}: onboarding tour opened`);
  return { entry, links: info.links };
};

const internalHrefs = new Map();

const auditViewport = async (viewport) => {
  const context = await browser.newContext({
    viewport: { width: viewport.width, height: viewport.height },
    isMobile: !!viewport.mobile,
    hasTouch: !!viewport.mobile,
    deviceScaleFactor: 1,
  });
  await context.addInitScript(() => {
    try {
      localStorage.setItem('tandem-tour', 'done');
    } catch {
      /* ignore */
    }
  });
  const page = await context.newPage();
  const entries = {};
  for (const route of ROUTES) {
    const { entry, links } = await pageAudit(page, route, viewport);
    if (process.env.QA_AUDIT_VERBOSE) console.log(`${viewport.name} ${route} ${entry.status} ${entry.h1Count}h1`);
    entries[route] = entry;
    for (const href of links) {
      if (!href.startsWith('/') || href.startsWith('//')) continue;
      const clean = href.split('#')[0].split('?')[0];
      if (!clean) continue;
      if (!internalHrefs.has(clean)) internalHrefs.set(clean, new Set());
      internalHrefs.get(clean).add(`${viewport.name} ${route}`);
    }
  }
  await context.close();
  return { viewport, entries };
};

// The four viewport walks are independent, so run them together: the audit
// stays quick on a loaded machine without dropping any check.
for (const { viewport, entries } of await Promise.all(VIEWPORTS.map(auditViewport))) {
  report.viewports[viewport.name] = entries;
}

// Every internal link target must resolve on the server we are auditing.
for (const href of [...internalHrefs.keys()].sort()) {
  const response = await fetch(`${baseUrl}${href}`, { redirect: 'manual' });
  response.body?.cancel?.().catch(() => {});
  report.links[href] = response.status;
  if (response.status >= 400) {
    fail(`broken internal link ${href} (${response.status}) from ${[...internalHrefs.get(href)].slice(0, 3).join(', ')}`);
  }
}

// Keyboard-only onboarding tour smoke: ArrowRight/ArrowLeft on the choices,
// Enter to pick Python, real key presses to type, Backspace, Enter through the
// rest of the beats, focus to the hero, localStorage once, ?tour=1 replays.
const tourSmoke = async (viewport) => {
  const result = { steps: [], ok: true };
  const step = (name, ok, detail = '') => {
    result.steps.push({ name, ok: !!ok, detail });
    if (!ok) {
      result.ok = false;
      fail(`tour ${viewport.name}: ${name}${detail ? ` (${detail})` : ''}`);
    }
  };
  const context = await browser.newContext({
    viewport: { width: viewport.width, height: viewport.height },
    isMobile: !!viewport.mobile,
    hasTouch: !!viewport.mobile,
    permissions: ['clipboard-read', 'clipboard-write'],
  });
  const page = await context.newPage();
  const errors = [];
  page.on('console', (msg) => {
    if (msg.type() === 'error') errors.push(msg.text());
  });
  page.on('pageerror', (err) => errors.push(err.message));

  await page.goto(`${baseUrl}/?tour=1`, { waitUntil: 'load' });
  await page.waitForSelector('[data-onboarding].is-open', { timeout: 10000 });
  await page.waitForTimeout(250);
  step('opens on ?tour=1', await page.locator('[data-onboarding]').isVisible());
  step(
    'sound defaults off',
    (await page.locator('[data-tour-sound]').getAttribute('aria-pressed')) === 'false' &&
      (await page.locator('[data-tour-sound]').textContent()) === 'Sound off',
  );
  step('count starts 01 / 04', (await page.locator('[data-tour-count]').textContent()) === '01 / 04');
  step('focus lands on first choice', await page.evaluate(() => document.activeElement?.dataset?.choice === 'python'));
  step('no horizontal overflow at 390', !viewport.mobile || (await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth + 1)));
  if (viewport.mobile) {
    const tiny = await page.evaluate(() => {
      const out = [];
      for (const el of document.querySelectorAll('[data-onboarding] button, [data-onboarding] a[href]')) {
        const style = getComputedStyle(el);
        if (style.display === 'none' || style.visibility === 'hidden') continue;
        const rect = el.getBoundingClientRect();
        if (rect.width === 0 || rect.height === 0) continue;
        if (rect.width < 40 || rect.height < 40) {
          out.push(`${(el.textContent || el.getAttribute('aria-label') || '').trim().slice(0, 20)} ${Math.round(rect.width)}x${Math.round(rect.height)}`);
        }
      }
      return out;
    });
    step('tour controls >= 40px', tiny.length === 0, tiny.join('; '));
  }

  await page.keyboard.press('ArrowRight');
  step('ArrowRight moves to Rust', await page.evaluate(() => document.activeElement?.dataset?.choice === 'rust'));
  await page.keyboard.press('ArrowLeft');
  step('ArrowLeft returns to Python', await page.evaluate(() => document.activeElement?.dataset?.choice === 'python'));

  // The focus trap keeps Tab inside the tour.
  for (let i = 0; i < 12; i++) await page.keyboard.press('Tab');
  step('Tab stays inside the tour', await page.evaluate(() => !!document.activeElement?.closest('[data-onboarding]')));
  await page.locator('[data-choice="python"]').focus();
  await page.keyboard.press('Enter');
  await page.waitForFunction(() => document.querySelector('[data-onboarding]')?.dataset.step === '2', undefined, { timeout: 3000 });
  step('Enter picks Python (step 02)', (await page.locator('[data-onboarding]').getAttribute('data-step')) === '2');
  const codeFocused = await page
    .waitForFunction(() => document.activeElement?.hasAttribute('data-tour-code'), undefined, { timeout: 2500 })
    .then(() => true)
    .catch(() => false);
  step('focus moves to the code pane', codeFocused);

  await page.keyboard.type('abc', { delay: 20 });
  await page.waitForTimeout(100);
  step('typing three keys counts 3', (await page.locator('[data-tour-chars]').textContent()) === '3');
  await page.keyboard.press('Backspace');
  await page.waitForTimeout(100);
  step('Backspace deletes one', (await page.locator('[data-tour-chars]').textContent()) === '2');
  await page.keyboard.type('import sys', { delay: 10 });
  await page.waitForTimeout(120);
  step('import counter lights up', (await page.locator('[data-chip="imports"]').textContent()) === '1');
  step('note names the import', (await page.locator('[data-tour-note]').textContent()).includes('import'));

  await page.locator('[data-tour-stop]').focus();
  await page.keyboard.press('Enter');
  await page.waitForFunction(() => document.querySelector('[data-onboarding]')?.dataset.step === '3', undefined, { timeout: 3000 });
  step('Enter on "That\'s enough" reaches the question', (await page.locator('[data-onboarding]').getAttribute('data-step')) === '3');
  const yesFocused = await page
    .waitForFunction(() => document.activeElement?.dataset?.tourAnswer === 'yes', undefined, { timeout: 2500 })
    .then(() => true)
    .catch(() => false);
  step('Yes button focused', yesFocused);
  if (yesFocused) await page.keyboard.press('Enter');
  else await page.locator('[data-tour-answer="yes"]').click();
  await page.waitForFunction(() => document.querySelector('[data-onboarding]')?.dataset.step === '4', undefined, { timeout: 3000 });
  step('answer reaches step 04', (await page.locator('[data-onboarding]').getAttribute('data-step')) === '4');
  step('Tandem code rendered', (await page.locator('[data-tour-tandem]').textContent()).includes('counts.set'));
  const outputPlayed = await page
    .waitForFunction(() => (document.querySelector('[data-tour-output]')?.textContent || '').includes('the 6'), undefined, { timeout: 12000 })
    .then(() => true)
    .catch(() => false);
  step('real output plays', outputPlayed);
  const enterFocused = await page
    .waitForFunction(() => document.activeElement?.hasAttribute('data-tour-enter'), undefined, { timeout: 2500 })
    .then(() => true)
    .catch(() => false);
  step('Enter Tandem focus', enterFocused);
  if (enterFocused) await page.keyboard.press('Enter');
  else await page.locator('[data-tour-enter]').click();
  const closed = await page
    .waitForFunction(() => document.querySelector('[data-onboarding]')?.hidden === true, undefined, { timeout: 4000 })
    .then(() => true)
    .catch(() => false);
  step('tour closes and hides', closed);
  step('localStorage marks it done', (await page.evaluate(() => localStorage.getItem('tandem-tour'))) === 'done');
  const heroFocused = await page
    .waitForFunction(() => document.activeElement?.hasAttribute('data-hero-title'), undefined, { timeout: 2500 })
    .then(() => true)
    .catch(() => false);
  step('focus moves to the hero title', heroFocused);

  await page.goto(`${baseUrl}/`, { waitUntil: 'load' });
  await page.waitForTimeout(500);
  step('second visit has no tour', await page.locator('[data-onboarding]').isHidden());
  await page.goto(`${baseUrl}/?tour=1`, { waitUntil: 'load' });
  await page.waitForSelector('[data-onboarding].is-open', { timeout: 10000 });
  step('?tour=1 replays', await page.locator('[data-onboarding]').isVisible());
  await page.keyboard.press('Escape');
  const skipped = await page
    .waitForFunction(() => document.querySelector('[data-onboarding]')?.hidden === true, undefined, { timeout: 4000 })
    .then(() => true)
    .catch(() => false);
  step('Escape skips the tour', skipped);
  step('no console errors during tour', errors.length === 0, errors[0] || '');

  await context.close();
  return result;
};

for (const viewport of [VIEWPORTS[0], VIEWPORTS[3]]) {
  if (process.env.QA_AUDIT_VERBOSE) console.log(`tour ${viewport.name}`);
  try {
    report.tour[viewport.name] = await tourSmoke(viewport);
  } catch (error) {
    report.tour[viewport.name] = { ok: false, steps: [], error: String(error?.message || error) };
    fail(`tour ${viewport.name}: crashed (${error?.message || error})`);
  }
}

// The playground runs a program in a worker on the page and prints stdout and
// the exit status. No request may leave the page to execute it.
const playgroundSmoke = async () => {
  const result = { steps: [], ok: true };
  const step = (name, ok, detail = '') => {
    result.steps.push({ name, ok: !!ok, detail });
    if (!ok) {
      result.ok = false;
      fail(`playground: ${name}${detail ? ` (${detail})` : ''}`);
    }
  };
  const context = await browser.newContext({ viewport: { width: 1440, height: 900 } });
  const page = await context.newPage();
  const errors = [];
  page.on('console', (msg) => {
    if (msg.type() === 'error') errors.push(msg.text());
  });
  page.on('pageerror', (err) => errors.push(err.message));
  try {
    await page.goto(`${baseUrl}/playground/`, { waitUntil: 'networkidle', timeout: 45000 });
    await page.locator('[data-pg-source]').fill('println("sum:", 2 + 3);\n');
    const duringRun = [];
    const onRequest = (request) => duringRun.push(request.url());
    page.on('request', onRequest);
    await page.locator('[data-pg-run]').click();
    await page.waitForFunction(() => document.querySelector('[data-pg-exit]')?.textContent === '0', undefined, { timeout: 6000 });
    step('prints stdout', (await page.locator('[data-pg-stdout]').textContent()) === 'sum: 5\n', await page.locator('[data-pg-stdout]').textContent());
    step('exit status is 0', (await page.locator('[data-pg-exit]').textContent()) === '0');
    step('no request to run code', duringRun.length === 0, duringRun.join(', '));

    await page.locator('[data-pg-source]').fill('throw new Error("boom");\n');
    await page.locator('[data-pg-run]').click();
    await page.waitForFunction(() => document.querySelector('[data-pg-exit]')?.textContent === '1', undefined, { timeout: 6000 });
    step('error sets exit status 1', (await page.locator('[data-pg-exit]').textContent()) === '1');
    step('error goes to stderr', (await page.locator('[data-pg-stderr]').textContent()).includes('Error: boom'));
    step('no request to run failing code', duringRun.length === 0, duringRun.join(', '));
    page.off('request', onRequest);
    step('no console errors', errors.length === 0, errors[0] || '');
  } catch (error) {
    result.ok = false;
    result.error = String(error?.message || error);
    fail(`playground: crashed (${error?.message || error})`);
    result.steps.push({ name: 'crash', ok: false, detail: String(error?.message || error) });
  }
  await context.close();
  return result;
};

try {
  report.playground = await playgroundSmoke();
} catch (error) {
  report.playground = { ok: false, steps: [], error: String(error?.message || error) };
  fail(`playground: crashed (${error?.message || error})`);
}

report.finishedAt = new Date().toISOString();
report.ok = report.failures.length === 0;
await browser.close();
server?.stop(true);

if (jsonPath) {
  const { writeFileSync } = await import('node:fs');
  writeFileSync(jsonPath, JSON.stringify(report, null, 2));
}
console.log(
  `${report.ok ? 'PASS' : 'FAIL'}: ${ROUTES.length} routes x ${VIEWPORTS.length} viewports, ${Object.keys(report.links).length} internal links, SEO on ${report.seo?.pages ?? 0} pages and ${report.seo?.sitemapUrls ?? 0} sitemap URLs, tour keyboard smoke at 1440 and 390. ${report.failures.length} failure(s).`,
);
process.exit(report.ok ? 0 : 1);
