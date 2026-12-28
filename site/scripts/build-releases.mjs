#!/usr/bin/env bun
// Fetches Tandem's GitHub releases at build time and writes
// src/data/releases.json for the /releases page.
//
//   bun scripts/build-releases.mjs
//
// The GitHub REST API is read unauthenticated; GITHUB_TOKEN (or GH_TOKEN) is
// used when present so a rate-limited build can still fetch. If the network or
// the API fails, the committed src/data/releases.fallback.json is written out
// instead, so the build always succeeds and the page shows the latest known
// release.
//
// TANDEM_RELEASES_API overrides the endpoint and TANDEM_RELEASES_TIMEOUT_MS the
// request timeout (default 8000 ms); both exist for testing the fallback path.

import { readFileSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';

const root = resolve(import.meta.dir, '..');
const outFile = join(root, 'src/data/releases.json');
const fallbackFile = join(root, 'src/data/releases.fallback.json');
const repo = 'Unanimous-Inc/tandem';
const apiUrl =
  process.env.TANDEM_RELEASES_API || 'https://api.github.com/repos/Unanimous-Inc/tandem/releases?per_page=20';
const timeoutMs = Number(process.env.TANDEM_RELEASES_TIMEOUT_MS || 8000);
const token = process.env.GITHUB_TOKEN || process.env.GH_TOKEN || '';

const ASSET_GROUPS = [
  { test: /^tandem-.+-linux-x86_64\.tar\.gz$/, platform: 'Linux x86-64', kind: 'Archive', rank: 10 },
  { test: /^tandem-.+-x86_64\.AppImage$/, platform: 'Linux x86-64', kind: 'AppImage', rank: 20 },
  { test: /^tandem_.+_amd64\.deb$/, platform: 'Linux x86-64', kind: 'Debian package', rank: 30 },
  { test: /^tandem-.+-macos-arm64\.tar\.gz$/, platform: 'macOS Apple silicon', kind: 'Archive', rank: 40 },
  { test: /^tandem-.+-macos-x86_64\.tar\.gz$/, platform: 'macOS Intel', kind: 'Archive', rank: 50 },
  { test: /^install\.sh$/, platform: 'Linux, macOS', kind: 'Installer script', rank: 60 },
  { test: /^install-macos\.command$/, platform: 'macOS', kind: 'Double-click installer', rank: 70 },
  { test: /^SHA256SUMS$/, platform: 'All assets', kind: 'Checksums', rank: 80 },
];

const describeAsset = (name) => {
  for (const group of ASSET_GROUPS) {
    if (group.test.test(name)) return { platform: group.platform, kind: group.kind, rank: group.rank };
  }
  return { platform: 'Other', kind: 'File', rank: 900 };
};

const normalizeAsset = (raw) => {
  const name = String(raw?.name || '').trim();
  const url = raw?.browser_download_url || raw?.url || '';
  if (!name || !url) return null;
  const { platform, kind, rank } = describeAsset(name);
  return {
    name,
    size: typeof raw.size === 'number' ? raw.size : null,
    url,
    platform,
    kind,
    rank,
  };
};

const normalizeRelease = (raw, { withAssets }) => {
  const tag = String(raw?.tag_name || raw?.tag || '').trim();
  const publishedAt = raw?.published_at || raw?.publishedAt || '';
  const url = raw?.html_url || raw?.url || `https://github.com/${repo}/releases/tag/${tag}`;
  const release = {
    tag,
    version: tag.replace(/^v/, ''),
    name: String(raw?.name || tag),
    publishedAt,
    url,
    prerelease: Boolean(raw?.prerelease ?? raw?.isPrerelease),
  };
  if (withAssets) {
    const assets = Array.isArray(raw?.assets) ? raw.assets.map(normalizeAsset).filter(Boolean) : [];
    assets.sort((a, b) => a.rank - b.rank || a.name.localeCompare(b.name));
    release.assets = assets.map(({ rank, ...asset }) => asset);
  }
  return release;
};

const buildData = (rawReleases, source, syncedAt) => {
  const releases = rawReleases
    .map((raw) => normalizeRelease(raw, { withAssets: true }))
    .filter((release) => release.tag && release.publishedAt)
    .sort((a, b) => b.publishedAt.localeCompare(a.publishedAt));
  const latest = releases.find((release) => !release.prerelease) || releases[0];
  if (!latest) throw new Error('no releases found');
  return {
    source,
    repo,
    syncedAt,
    latest,
    earlier: releases
      .filter((release) => release.tag !== latest.tag)
      .map(({ assets, ...release }) => release),
  };
};

const fetchReleases = async () => {
  const headers = {
    accept: 'application/vnd.github+json',
    'user-agent': 'tandem-site-build',
    'x-github-api-version': '2022-11-28',
  };
  if (token) headers.authorization = `Bearer ${token}`;
  const response = await fetch(apiUrl, { headers, signal: AbortSignal.timeout(timeoutMs) });
  if (!response.ok) throw new Error(`GitHub API answered ${response.status}`);
  const body = await response.json();
  if (!Array.isArray(body) || body.length === 0) throw new Error('GitHub API returned no releases');
  return body;
};

const readFallback = () => {
  const fallback = JSON.parse(readFileSync(fallbackFile, 'utf8'));
  if (!fallback?.latest?.tag) throw new Error('fallback has no latest release');
  return { ...fallback, source: 'fallback' };
};

let data;
try {
  data = buildData(await fetchReleases(), 'github', new Date().toISOString());
  console.log(`releases: fetched ${1 + data.earlier.length} from GitHub, latest ${data.latest.tag}`);
} catch (error) {
  data = readFallback();
  console.warn(`releases: GitHub fetch failed (${error?.message || error}); using committed fallback, latest ${data.latest.tag}`);
}

writeFileSync(outFile, `${JSON.stringify(data, null, 2)}\n`);
