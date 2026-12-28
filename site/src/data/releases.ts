import data from './releases.json';

export interface ReleaseAsset {
  name: string;
  size: number | null;
  url: string;
  platform: string;
  kind: string;
}

export interface ReleaseSummary {
  tag: string;
  version: string;
  name: string;
  publishedAt: string;
  url: string;
  prerelease: boolean;
}

export interface LatestRelease extends ReleaseSummary {
  assets: ReleaseAsset[];
}

export interface ReleasesData {
  source: 'github' | 'fallback';
  repo: string;
  syncedAt: string;
  latest: LatestRelease;
  earlier: ReleaseSummary[];
}

export const releases = data as ReleasesData;
export const latestRelease = releases.latest;
export const earlierReleases = releases.earlier;

export const RELEASES_PAGE_URL = 'https://github.com/Unanimous-Inc/tandem/releases';

export function formatReleaseDate(iso: string): string {
  const date = new Date(iso);
  if (Number.isNaN(date.getTime())) return iso;
  return new Intl.DateTimeFormat('en-GB', {
    day: 'numeric',
    month: 'long',
    year: 'numeric',
    timeZone: 'UTC',
  }).format(date);
}

export function formatAssetSize(bytes: number | null | undefined): string {
  if (typeof bytes !== 'number' || !Number.isFinite(bytes) || bytes <= 0) return 'n/a';
  if (bytes < 1024) return `${bytes} B`;
  const kb = bytes / 1024;
  if (kb < 1024) return kb < 10 ? `${kb.toFixed(1)} KB` : `${Math.round(kb)} KB`;
  return `${(kb / 1024).toFixed(1)} MB`;
}
