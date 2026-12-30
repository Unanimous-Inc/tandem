import type { APIRoute } from 'astro';
import { docHref, loadDocs } from '../lib/docs';
import { canonicalUrl } from '../lib/seo';

const STATIC_PATHS = ['/', '/language/', '/benchmarks/', '/playground/', '/install/', '/releases/', '/sponsors/', '/docs/'];

const escapeXml = (value: string) =>
  value.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');

export const GET: APIRoute = async ({ site }) => {
  const docs = await loadDocs();
  const paths = [...STATIC_PATHS, ...docs.map((page) => docHref(page))];
  const seen = new Set<string>();
  const urls = paths
    .map((path) => canonicalUrl(path, site))
    .filter((loc) => (seen.has(loc) ? false : (seen.add(loc), true)));

  const body = [
    '<?xml version="1.0" encoding="UTF-8"?>',
    '<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">',
    ...urls.map((loc) => `  <url><loc>${escapeXml(loc)}</loc></url>`),
    '</urlset>',
    '',
  ].join('\n');

  return new Response(body, {
    headers: { 'content-type': 'application/xml; charset=utf-8' },
  });
};
