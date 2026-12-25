import type { APIRoute } from 'astro';
import { loadDocs, docHref, toPlainText } from '../../lib/docs';

export const GET: APIRoute = async () => {
  const pages = await loadDocs();
  const index = pages.map((page) => ({
    title: page.title,
    description: page.description,
    section: page.section,
    url: docHref(page),
    body: toPlainText(page.body),
  }));
  return new Response(JSON.stringify(index), {
    headers: { 'content-type': 'application/json; charset=utf-8' },
  });
};
