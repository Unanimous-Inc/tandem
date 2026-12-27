# Tandem site

The website and documentation for Tandem: Astro + MDX on the Cyanotype design
system (`brand/design-system/`), with the language's Tandem samples rendered as
their own highlighted blocks.

## Build

Needs [bun](https://bun.sh) and the compiler built from this tree.

    bun install
    bun run dev        # local preview
    bun run build      # static output in dist/

## The docs pages are guarded

Documentation pages live in `src/content/docs/<section>/<slug>.mdx` and carry
frontmatter with `title`, `description`, `section` and `order` (an integer,
unique inside its section). Every `tandem` fence must compile with the
compiler in this tree, and every `tandem-refused` fence must be refused;
`make test-site-docs` checks both plus the frontmatter contract, `make
test-docs` runs it after the repository docs, and the CI docs job runs it too.
See `tests/README.md` for the checker and its self-test.

## Browser QA audit

`scripts/qa-audit.mjs` walks the built site in headless Chromium. It loads the
marketing pages, `/docs`, a spread of docs pages, a missing URL and `/AGENTS.md`
at 1440x900, 1280x800, 768x1024 and 390x844, and checks each route for the
expected status, console errors, a single `h1`, horizontal overflow, broken
internal links and anchors, text on cobalt below WCAG AA, and — at 390 —
interactive controls smaller than 40px. It then runs a keyboard-only smoke of
the onboarding tour at 1440 and 390: arrow keys and Tab through the picker,
real keystrokes and Backspace in the typing beat, the question and answer
beats, the focus trap, the handoff to the hero, localStorage, `?tour=1` replay
and Escape to skip.

    bun run build
    bun scripts/qa-audit.mjs
    bun scripts/qa-audit.mjs --base http://127.0.0.1:4630 --json qa-report.json

Before the browser walk, the audit also runs a static SEO pass over every
built HTML page in `dist/`: a non-empty `<title>` and meta description, an
absolute canonical URL that matches the page's own path, Open Graph and
Twitter `summary_large_image` tags, an `og:image` that exists in `dist` as a
1200x630 PNG, the page listed in `sitemap.xml`, `robots.txt` allowing crawlers
and pointing at the sitemap, `noindex` on the 404, and parseable JSON-LD
(`WebSite` + `SoftwareApplication` on the home page, `TechArticle` +
`BreadcrumbList` on every docs page). The canonical origin, `sitemap.xml` and
`robots.txt` come from `site` in `astro.config.mjs`.

With no `--base` the script serves `dist/` itself on an ephemeral port and
returns `404.html` for missing paths. It needs `playwright-core` (local or the
global bun install) and a Chromium binary; set `PLAYWRIGHT_CORE` and
`CHROME_PATH` to override the defaults. `QA_AUDIT_VERBOSE=1` prints each route
as it is checked. The exit code is non-zero when any check fails.

## Open Graph cards

`scripts/og-card.html` is the 1200x630 social card template in the Cyanotype
language (Field Cobalt field, blueprint grid, Anton title, IBM Plex Mono meta,
the logo-on-field lockup). `scripts/build-og.mjs` renders it in headless
Chromium once per section and writes the PNGs to `public/media/`:
`og-card.png` for the home page and 404, `og-docs.png` for the docs, and
`og-language.png`, `og-benchmarks.png`, `og-install.png` and `og-sponsors.png`
for those pages. It needs `playwright-core` and a Chromium binary, as the QA
audit does.

    bun scripts/build-og.mjs

## Merge scroll benchmark

`scripts/merge-scroll-bench.mjs` measures how smoothly the home page scrolls
through the merge section (FIG. 03). It scrolls a fixed 20 px per frame
through the section in headless Chromium at 1440x900 and prints frame rate,
average, median and p95 frame time plus the count of frames over 20 ms,
each line beside the machine's 1-minute load average.

    bun scripts/merge-scroll-bench.mjs --before http://127.0.0.1:4631 \
      --after http://127.0.0.1:4632 --rounds 4 --json merge-bench.json
    bun scripts/merge-scroll-bench.mjs --base http://127.0.0.1:4630

It does not start a server: serve the build (`bun run build`, then a static
server on `dist/`) and pass its URL, or two URLs to compare a branch against
its base. Runs alternate between the targets, and the median of the rounds
is printed at the end. It needs `playwright-core` and a Chromium binary, as
`scripts/qa-audit.mjs` does. Read the numbers with
the load column: on a busy laptop both builds fall below 60 fps together.
