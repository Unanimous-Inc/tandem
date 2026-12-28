# Tandem family marks

The Tandem family uses one Cyanotype 01 construction rule across eleven marks and thirteen repositories. Each mark is a 48×48 tile with a 6-unit stroke, a 4-unit gap and a 0 corner radius: one cobalt tile, one chalk glyph, one oxide accent. Wordmarks are Anton uppercase; labels are IBM Plex Mono.

![Tandem family contact sheet](contact-sheet.png)

Vector source: [`contact-sheet.svg`](contact-sheet.svg).

## The system

- **Four inks:** Field Cobalt `#1D46E6`, Structure Ink `#070A0F`, Signal Chalk `#E9EEF0`, Exception Oxide `#9C1B2F`.
- **Type:** Anton for wordmarks (uppercase), IBM Plex Mono for labels and descriptions.
- **Construction:** 48×48 tile, 6-unit stroke, 4-unit gap, 0 corner radius. Lockup 320×64, mark 64×64.
- **One rule per mark:** cobalt tile, chalk glyph, one oxide accent. On Field Cobalt the tile switches to Structure Ink and the wordmark to Ink. Monochrome variants are one color in `currentColor`, with the glyph knocked out of the tile.
- **No gradients, no filters, no soft shadows, no external references.**

## Using the marks

Each repo carries the seven-file set under `assets/`:

| File | Use |
|---|---|
| `assets/logo.svg` | 320×64 lockup for dark grounds: cobalt tile, chalk wordmark. |
| `assets/logo-light.svg` | 320×64 lockup for light grounds: cobalt tile, ink wordmark. |
| `assets/logo-on-field.svg` | 320×64 lockup for Field Cobalt grounds: ink tile, ink wordmark. |
| `assets/logo-mono.svg` | 320×64 monochrome lockup in `currentColor`. |
| `assets/mark.svg` | 64×64 mark: cobalt tile, chalk glyph, oxide accent. |
| `assets/mark-mono.svg` | 64×64 monochrome mark in `currentColor`. |
| `assets/wordmark.svg` | Standalone Anton wordmark in `currentColor`, tight viewBox. |

Tandem also carries the centered favicon at `site/public/favicon.svg` and `brand/design-system/favicon.svg`. Discord-TDM carries the same seven files plus its `assets/icon.svg`, which is the DT mark. The Cyanotype preview at `brand/design-system/preview.html` renders all eleven marks and their monochrome twins in section 15.

## Repos

| # | Project | Wordmark | Repos |
|---|---|---|---|
| 01 | tandem | TANDEM | Unanimous-Inc/tandem |
| 02 | loki | LOKI | Unanimous-Inc/loki |
| 03 | hel | HEL | Unanimous-Inc/hel |
| 04 | crush | CRUSH | Unanimous-Inc/crush |
| 05 | spoke | SPOKE | Unanimous-Inc/spoke |
| 06 | bell | BELL | Unanimous-Inc/bell |
| 07 | packages | PACKAGES | Unanimous-Inc/packages |
| 08 | redis-tandem | REDIS-TANDEM | Unanimous-Inc/redis-tandem |
| 09 | discord-tdm | DISCORD-TDM | Unanimous-Inc/discord-tdm |
| 10 | editors | EDITORS | Unanimous-Inc/tandem.nvim, Unanimous-Inc/zed-tandem, Unanimous-Inc/tandem-treesitter |
| 11 | tap | TAP | Unanimous-Inc/homebrew-tandem |

## Marks

| # | Project | Wordmark | Mark | Mono | Repos | Glyph |
|---|---|---|---|---|---|---|
| 01 | tandem | TANDEM | [mark](marks/tandem-mark.svg) | [mono](marks/tandem-mark-mono.svg) | Unanimous-Inc/tandem | Three staggered bars: two lines running in step. |
| 02 | loki | LOKI | [mark](marks/loki-mark.svg) | [mono](marks/loki-mark-mono.svg) | Unanimous-Inc/loki | Two interlocked square links with an oxide node: the package and version manager linking packages. |
| 03 | hel | HEL | [mark](marks/hel-mark.svg) | [mono](marks/hel-mark-mono.svg) | Unanimous-Inc/hel | A bounded frame with one gate, a confined square and an oxide core: the confined sandbox runner. |
| 04 | crush | CRUSH | [mark](marks/crush-mark.svg) | [mono](marks/crush-mark-mono.svg) | Unanimous-Inc/crush | Two solid triangles squeezing an oxide square: compression. |
| 05 | spoke | SPOKE | [mark](marks/spoke-mark.svg) | [mono](marks/spoke-mark-mono.svg) | Unanimous-Inc/spoke | A wheel with an oxide hub: one hub, many spokes; one binary, many names. |
| 06 | bell | BELL | [mark](marks/bell-mark.svg) | [mono](marks/bell-mark-mono.svg) | Unanimous-Inc/bell | A blocky bell with an oxide clapper: the terminal UI library. |
| 07 | packages | PACKAGES | [mark](marks/packages-mark.svg) | [mono](marks/packages-mark-mono.svg) | Unanimous-Inc/packages | A tabbed catalog card with two entries, one marked oxide: the catalog of packages. |
| 08 | redis-tandem | REDIS-TANDEM | [mark](marks/redis-tandem-mark.svg) | [mono](marks/redis-tandem-mark-mono.svg) | Unanimous-Inc/redis-tandem | Request and response arrows around an oxide node: the RESP client. |
| 09 | discord-tdm | DISCORD-TDM | [mark](marks/discord-tdm-mark.svg) | [mono](marks/discord-tdm-mark-mono.svg) | Unanimous-Inc/discord-tdm | A rectilinear DT monogram with an oxide notification dot: the Discord library, built on the existing DT icon. |
| 10 | editors | EDITORS | [mark](marks/editors-mark.svg) | [mono](marks/editors-mark-mono.svg) | Unanimous-Inc/tandem.nvim, Unanimous-Inc/zed-tandem, Unanimous-Inc/tandem-treesitter | A syntax tree with an oxide leaf: Neovim, Zed and tree-sitter support. |
| 11 | tap | TAP | [mark](marks/tap-mark.svg) | [mono](marks/tap-mark-mono.svg) | Unanimous-Inc/homebrew-tandem | A faucet with an oxide drop: the Homebrew tap. |
