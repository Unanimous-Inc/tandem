import { getCollection, type CollectionEntry } from 'astro:content';

export type DocEntry = CollectionEntry<'docs'>;

export interface DocPage {
  slug: string;
  title: string;
  description: string;
  section: string;
  order: number;
  unreleased: boolean;
  body: string;
  entry: DocEntry;
}

export interface DocSection {
  name: string;
  order: number;
  pages: DocPage[];
}

export async function loadDocs(): Promise<DocPage[]> {
  let entries: DocEntry[] = [];
  try {
    entries = await getCollection('docs');
  } catch {
    entries = [];
  }
  return entries
    .map((entry) => ({
      slug: entry.id.replace(/\.mdx?$/, ''),
      title: entry.data.title,
      description: entry.data.description,
      section: entry.data.section,
      order: entry.data.order,
      unreleased: entry.data.unreleased ?? false,
      body: entry.body ?? '',
      entry,
    }))
    .sort((a, b) => a.order - b.order || a.title.localeCompare(b.title));
}

export function groupSections(pages: DocPage[]): DocSection[] {
  const map = new Map<string, DocPage[]>();
  for (const page of pages) {
    const list = map.get(page.section) ?? [];
    list.push(page);
    map.set(page.section, list);
  }
  const sections: DocSection[] = [...map.entries()].map(([name, list]) => {
    const ordered = [...list].sort((a, b) => a.order - b.order || a.title.localeCompare(b.title));
    return { name, order: ordered[0]?.order ?? 0, pages: ordered };
  });
  const canonical = [
    'getting started',
    'language',
    'tooling',
    'benchmarks',
    'internals',
    'library',
  ];
  const rank = (name: string) => {
    const index = canonical.indexOf(name.toLowerCase());
    return index === -1 ? canonical.length : index;
  };
  return sections.sort(
    (a, b) => rank(a.name) - rank(b.name) || a.order - b.order || a.name.localeCompare(b.name),
  );
}

export function flattenSections(sections: DocSection[]): DocPage[] {
  return sections.flatMap((section) => section.pages);
}

export function docHref(page: DocPage): string {
  return `/docs/${page.slug}/`;
}

export function toPlainText(body: string): string {
  return body
    .replace(/^---[\s\S]*?---/m, ' ')
    .replace(/```[\s\S]*?```/g, ' ')
    .replace(/`([^`]+)`/g, '$1')
    .replace(/!\[[^\]]*\]\([^)]*\)/g, ' ')
    .replace(/\[([^\]]+)\]\([^)]*\)/g, '$1')
    .replace(/<[^>]+>/g, ' ')
    .replace(/^#{1,6}\s+/gm, '')
    .replace(/^>\s?/gm, '')
    .replace(/[*_~]/g, '')
    .replace(/\s+/g, ' ')
    .trim();
}

export function headingsFromBody(body: string): { depth: number; slug: string; text: string }[] {
  const out: { depth: number; slug: string; text: string }[] = [];
  const seen = new Map<string, number>();
  for (const line of body.split('\n')) {
    const match = /^(#{2,3})\s+(.+?)\s*#*\s*$/.exec(line);
    if (!match) continue;
    const text = match[2].replace(/`([^`]+)`/g, '$1').replace(/\[([^\]]+)\]\([^)]*\)/g, '$1').trim();
    const base =
      text
        .toLowerCase()
        .trim()
        .replace(/[^\p{L}\p{N}]+/gu, '-')
        .replace(/^-+|-+$/g, '') || 'section';
    const count = seen.get(base) ?? 0;
    seen.set(base, count + 1);
    out.push({ depth: match[1].length, slug: count === 0 ? base : `${base}-${count}`, text });
  }
  return out;
}

export function sectionId(name: string): string {
  return (
    name
      .toLowerCase()
      .trim()
      .replace(/[^\p{L}\p{N}]+/gu, '-')
      .replace(/^-+|-+$/g, '') || 'section'
  );
}
