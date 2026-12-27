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

With no `--base` the script serves `dist/` itself on an ephemeral port and
returns `404.html` for missing paths. It needs `playwright-core` (local or the
global bun install) and a Chromium binary; set `PLAYWRIGHT_CORE` and
`CHROME_PATH` to override the defaults. `QA_AUDIT_VERBOSE=1` prints each route
as it is checked. The exit code is non-zero when any check fails.
