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
