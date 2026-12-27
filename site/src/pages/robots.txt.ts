import type { APIRoute } from 'astro';
import { canonicalUrl } from '../lib/seo';

export const GET: APIRoute = ({ site }) => {
  const body = [
    'User-agent: *',
    'Allow: /',
    '',
    `Sitemap: ${canonicalUrl('/sitemap.xml', site)}`,
    '',
  ].join('\n');

  return new Response(body, {
    headers: { 'content-type': 'text/plain; charset=utf-8' },
  });
};
