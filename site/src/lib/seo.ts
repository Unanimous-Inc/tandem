export const SITE_URL = 'https://tandem.artificialx.dev';
export const SITE_NAME = 'Tandem';
export const SITE_DESCRIPTION =
  'Tandem is a small, TypeScript-flavoured language that compiles to native code: one binary, no VM. The compiler and runtime are written in C.';
export const OG_WIDTH = 1200;
export const OG_HEIGHT = 630;
export const REPO_URL = 'https://github.com/Unanimous-Inc/tandem';
export const LICENSE_URL = 'https://opensource.org/license/mit';

export interface SocialImage {
  src: string;
  alt: string;
}

export const OG_IMAGES = {
  home: {
    src: '/media/og-card.png',
    alt: 'Cyanotype title card on Field Cobalt: Tandem, one file, one binary, no VM.',
  },
  docs: {
    src: '/media/og-docs.png',
    alt: 'Cyanotype card on Field Cobalt: Tandem Docs, guides and reference on main.',
  },
  language: {
    src: '/media/og-language.png',
    alt: 'Cyanotype card on Field Cobalt: Tandem Language, types, collections, coroutines and async.',
  },
  benchmarks: {
    src: '/media/og-benchmarks.png',
    alt: 'Cyanotype card on Field Cobalt: Tandem Benchmarks, 2 of 22 rows at or under 1.00x C, geomean 2.08x.',
  },
  install: {
    src: '/media/og-install.png',
    alt: 'Cyanotype card on Field Cobalt: Install Tandem on Linux x86-64 and macOS.',
  },
  releases: {
    src: '/media/og-releases.png',
    alt: 'Cyanotype card on Field Cobalt: Tandem Releases, the latest release with every asset and install command.',
  },
  sponsors: {
    src: '/media/og-sponsors.png',
    alt: 'Cyanotype card on Field Cobalt: Tandem sponsors, Sentry and OSS Club.',
  },
} satisfies Record<string, SocialImage>;

export type JsonLd = Record<string, unknown>;

export function siteOrigin(site?: URL | string): string {
  return (site ? new URL(site) : new URL(SITE_URL)).origin;
}

export function canonicalPath(pathname: string): string {
  let path = pathname || '/';
  if (!path.startsWith('/')) path = `/${path}`;
  if (!path.endsWith('/') && !/\.[a-z0-9]+$/i.test(path)) path = `${path}/`;
  return path;
}

export function canonicalUrl(pathname: string, site?: URL | string): string {
  return new URL(canonicalPath(pathname), siteOrigin(site)).href;
}

export function absoluteUrl(pathOrUrl: string, site?: URL | string): string {
  return /^https?:\/\//i.test(pathOrUrl) ? pathOrUrl : new URL(pathOrUrl, siteOrigin(site)).href;
}

export function websiteJsonLd(url: string): JsonLd {
  return {
    '@context': 'https://schema.org',
    '@type': 'WebSite',
    name: SITE_NAME,
    url,
    description: SITE_DESCRIPTION,
    inLanguage: 'en',
  };
}

export function softwareApplicationJsonLd(url: string, description = SITE_DESCRIPTION): JsonLd {
  return {
    '@context': 'https://schema.org',
    '@type': 'SoftwareApplication',
    name: SITE_NAME,
    description,
    url,
    applicationCategory: 'DeveloperApplication',
    operatingSystem: 'Linux x86-64, macOS arm64, macOS x86_64',
    license: LICENSE_URL,
    downloadUrl: 'https://tandem.artificialx.dev/install.sh',
    codeRepository: REPO_URL,
    offers: {
      '@type': 'Offer',
      price: '0',
      priceCurrency: 'USD',
    },
  };
}

export function techArticleJsonLd(input: {
  headline: string;
  description: string;
  url: string;
  section: string;
  site: string;
}): JsonLd {
  return {
    '@context': 'https://schema.org',
    '@type': 'TechArticle',
    headline: input.headline,
    description: input.description,
    url: input.url,
    articleSection: input.section,
    inLanguage: 'en',
    isPartOf: {
      '@type': 'WebSite',
      name: SITE_NAME,
      url: input.site,
    },
    publisher: {
      '@type': 'Organization',
      name: SITE_NAME,
      url: input.site,
    },
  };
}

export function breadcrumbJsonLd(items: { name: string; url: string }[]): JsonLd {
  return {
    '@context': 'https://schema.org',
    '@type': 'BreadcrumbList',
    itemListElement: items.map((item, index) => ({
      '@type': 'ListItem',
      position: index + 1,
      name: item.name,
      item: item.url,
    })),
  };
}
