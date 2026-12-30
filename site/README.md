# Tandem site

The website and documentation for Tandem: Astro + MDX on the Cyanotype design
system (`brand/design-system/`), with the language's Tandem samples rendered as
their own highlighted blocks.

## Build

Needs [bun](https://bun.sh) and the compiler built from this tree.

    bun install
    bun run dev        # local preview
    bun run build      # static output in dist/
    bun run audit      # browser audit of dist/ (see below)
    bun run check      # build, then audit

## The docs pages are guarded

Documentation pages live in `src/content/docs/<section>/<slug>.mdx` and carry
frontmatter with `title`, `description`, `section` and `order` (an integer,
unique inside its section). Every `tandem` fence must compile with the
compiler in this tree, and every `tandem-refused` fence must be refused;
`make test-site-docs` checks both plus the frontmatter contract, `make
test-docs` runs it after the repository docs, and the CI docs job runs it too.
See `tests/README.md` for the checker and its self-test.

## Playground

`/playground` runs Tandem in the visitor's browser: a Web Worker evaluates the
language core with the interpreter in `src/lib/tandem/` and the page shows
stdout, stderr and the exit status. Running a program makes no network request.
The examples live in `src/lib/tandem/examples.js`.

    bun scripts/test-playground.mjs

checks the examples and two differential fixtures against output recorded from
the native compiler; set `TANDEM_BIN` to also run the fixtures through it. The
browser QA audit below visits `/playground` and asserts that pressing Run sends
no request.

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
    bun run audit
    bun run check      # build, then audit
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
returns `404.html` for missing paths. `playwright` is a devDependency of this
package (pinned to one version), so `bun install` is all the loader needs: it
tries `site/node_modules/playwright-core` first and keeps the global bun
install as a fallback. It still needs a Chromium binary — a system one is
found automatically, and `bunx playwright install chromium` fetches the one
pinned to the devDependency; set `PLAYWRIGHT_CORE` and `CHROME_PATH` to
override the defaults. `QA_AUDIT_VERBOSE=1` prints each route as it is
checked. The exit code is non-zero when any check fails.

## CI

The `site` job in `.github/workflows/ci.yml` builds the site and runs this
audit on every pull request and push to main, and `build + test` waits on it.
It runs the same commands as a local `bun run check`, with bun pinned to
1.4.5 and Chromium installed from the pinned playwright devDependency:

    bun install --frozen-lockfile
    bunx playwright install --with-deps chromium
    CHROME_PATH=$(bun -e 'const { chromium } = require("playwright-core"); process.stdout.write(chromium.executablePath())')
    bun run build
    bun run audit

The bun package cache and the Playwright browsers cache (`~/.cache/ms-playwright`,
keyed on the pinned playwright version) keep a warm run to build plus audit.
The audit takes minutes; the job timeout is 20.

The job fails on anything the audit prints a `FAIL` line for: a console error
or broken request on any route, horizontal overflow, a missing or duplicate
`h1`, a broken internal link or anchor, text on cobalt below WCAG AA, an
interactive control under 40px at 390, any failed keyboard step of the tour
smoke at 1440 or 390, or any SEO check listed above. It does not compare
screenshots or layout across runs, does not judge GPU rendering, video
playback or scroll animation (those stay a manual check), and views the site
only at the four audited widths.

## Releases page

`/releases` is generated at build time from the project's GitHub releases. The
page reads `src/data/releases.json`, which `scripts/build-releases.mjs` writes
from `https://api.github.com/repos/Unanimous-Inc/tandem/releases` before every
`bun run build` and `bun run dev`. The fetch is unauthenticated; set
`GITHUB_TOKEN` (or `GH_TOKEN`) to use a token when the shared IP is rate
limited. If the network or the API fails, the script writes
`src/data/releases.fallback.json` instead, so the build still succeeds and the
page shows the latest known release with a note that it is the committed
snapshot.

    bun scripts/build-releases.mjs
    TANDEM_RELEASES_API=http://127.0.0.1:9/releases bun run build   # exercise the fallback

`TANDEM_RELEASES_API` and `TANDEM_RELEASES_TIMEOUT_MS` override the endpoint
and the request timeout. The generated JSON carries the latest release with its
assets (name, size, platform, kind, download URL) and the earlier releases as a
compact list. The navbar, footer and sheet revision read the same latest tag.

## Open Graph cards

`scripts/og-card.html` is the 1200x630 social card template in the Cyanotype
language (Field Cobalt field, blueprint grid, Anton title, IBM Plex Mono meta,
the logo-on-field lockup). `scripts/build-og.mjs` renders it in headless
Chromium once per section and writes the PNGs to `public/media/`:
`og-card.png` for the home page and 404, `og-docs.png` for the docs, and
`og-language.png`, `og-benchmarks.png`, `og-install.png`, `og-releases.png` and
`og-sponsors.png` for those pages. It needs `playwright-core` and a Chromium binary, as the QA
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
