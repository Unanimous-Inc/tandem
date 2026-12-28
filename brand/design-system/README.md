# Tandem — Cyanotype design system

Cyanotype is Tandem's drafting-table visual language: a compiler's construction sheet. Four inks, two typefaces, hard rules, registration marks and halftone plates. No gradients, no soft shadows, no decoration that does not carry information.

This folder is self-contained. It does not change Tandem's compiler, CLI, runtime or docs; it is the reference for building Tandem web, product and launch surfaces.

```
brand/design-system/
├── tokens.css        design tokens, type scale, base element styles, motion utilities
├── components.css    every component in every state (loads after tokens.css)
├── preview.html      the living style guide — open directly in a browser
├── preview.js        progressive enhancement: tabs, copy buttons, dialogs, toasts
├── logo.svg          lockup for Structure Ink grounds
├── logo-on-field.svg lockup for Field Cobalt grounds
├── favicon.svg       64 px mark
└── fonts/            Anton Regular + IBM Plex Mono (OFL, licences included)
```

## Quick start

```html
<link rel="stylesheet" href="brand/design-system/tokens.css">
<link rel="stylesheet" href="brand/design-system/components.css">
```

Load `tokens.css` first: components consume its semantic aliases only. No build step, no framework, no external requests — fonts and CSS are local.

Open `preview.html` to see every token, component and state in one place.

## Family marks

The eleven Tandem family marks (tandem, loki, hel, crush, spoke, bell, packages, redis-tandem, discord-tdm, editors, tap) share this system. See [`../family/README.md`](../family/README.md) for the marks, the construction rule and the contact sheet; section 15 of `preview.html` renders every mark with its monochrome twin.

## The four inks

| Token | Hex | Role |
| --- | --- | --- |
| `--cy-field` | `#1D46E6` | **Field Cobalt.** The loud ground: hero fields, primary actions, the selected tab, the one loud scene in a sequence. |
| `--cy-ink` | `#070A0F` | **Structure Ink.** The quiet ground: every page, every quiet scene, type on cobalt. |
| `--cy-chalk` | `#E9EEF0` | **Signal Chalk.** Type, rules, registration marks and measurement lines. |
| `--cy-oxide` | `#9C1B2F` | **Exception Oxide.** The exception mark only — a held-out winner, a destructive action, an error. Never a field or a decoration. |

Derived surfaces, states and text-safe aliases live in `tokens.css`. Three rules matter:

1. **One accent per composition.** Cobalt owns the ground or the action, not both as decoration; Oxide appears sparingly enough that it is always a signal.
2. **Small text uses the safe variants.** `--cy-cobalt-text` (`#7089FF`) and `--cy-oxide-text` (`#FF7F93`) are the on-ink text colours; raw `--cy-field` and `--cy-oxide` are for grounds, fills and marks.
3. **Cobalt grounds use Ink type.** Any content placed on `--cy-field` switches to `--cy-ink` and, when required, `.cy-on-field` for focus outlines.

## Type

**Anton** (display only, uppercase) carries scene titles, stat values and card titles. **IBM Plex Mono** carries everything else: body, controls, labels and code. Anton never sets paragraphs; mono never sets a display headline.

- Display scale: `--cy-text-display-1` … `--cy-text-display-5`, line-height `0.9`, tracking `-0.01em`.
- Reading size is `15px` mono (`--cy-text-body`), measure capped at `--cy-measure` (70ch).
- Labels are 12px, semibold, tracked `0.12em`, uppercase (`.cy-eyebrow`, `.cy-label`).
- Code is 14px mono with `1.65` leading.

## Spacing, grid, rules, registration

- Spacing is a 4px scale from `--cy-space-1` (4px) to `--cy-space-14` (160px).
- Layout is a 12-column grid (`--cy-grid-columns`), 24px gutters between columns, page gutter `clamp(1rem, 3.6vw, 3rem)`. `.cy-grid` and `.cy-span-*` implement it; at ≤900px it collapses to six columns.
- Structure comes from **rules** (`--cy-line`, `--cy-line-strong`, `--cy-line-bright`) and **1–2px borders**, not from filled panels.
- Drafting marks are components: `.cy-ruler`, `.cy-cropmarks`, `.cy-regmark` (96px circle, crosshair, optional letter), `.cy-divider-labelled`.
- Halftone texture is used on large fields only and never behind running text.

## Elevation

Soft shadows are prohibited. Depth is either a rule (`.cy-elevation-1`), a stronger border (`.cy-elevation-2`) or a **misregistration plate**: `--cy-elevation-plate` (`6px 6px 0 0 var(--cy-field)`), with chalk and oxide variants. Use the plate on cards, dialogs and toasts that sit above the page; never on more than one object in a viewport.

## Motion

Fast, decisive, cut-like. Durations run 90ms (`instant`) → 140ms (`snap`) → 200ms (`quick`) → 280ms (`base`); easings are `--cy-ease-snap` for the settle, `--cy-ease-in-cut` for exits. Three stock animations: `.cy-cut-enter`, `.cy-cut-leave`, `.cy-stamp`. All durations collapse under `prefers-reduced-motion: reduce`, and the base CSS declares the same.

## Components

`components.css` contains, each with default, hover, focus-visible, active/selected, disabled and error states where relevant:

- **Buttons** — `.cy-btn` with `--primary`, `--secondary`, `--ghost`, `--danger`, sizes `--sm`/`--lg`, `--icon`, `--block`, and joined groups.
- **Fields** — `.cy-field` for inputs, `.cy-select`, `.cy-search`, `.cy-textarea`, hints, errors, counters, with `aria-invalid` support.
- **Choices** — `.cy-check`, `.cy-radio`, `.cy-toggle` with checked, indeterminate, hover, focus and disabled states.
- **Navigation** — `.cy-tabs`, `.cy-segment`, `.cy-breadcrumb`, `.cy-pagination`, `.cy-navbar` (ink and field variants), `.cy-footer`.
- **Feedback** — `.cy-badge` (cobalt, oxide, chalk, muted, dot), `.cy-callout` (info, note, warn, success, field), `.cy-progress` (determinate, segmented, indeterminate, danger), `.cy-toast`, `.cy-tooltip`, `.cy-dialog`.
- **Data** — `.cy-table`, `.cy-stat`, `.cy-bars` bar chart, `.cy-code`, `.cy-term`.
- **Containers** — `.cy-card` (default, field, chalk, raised, interactive, selected), `.cy-logo`, `.cy-logomark`, `.cy-prose`.

### State demos

Every interactive component accepts a **forced state class** so guides, screenshots and tests can show states without interaction: `.is-hover`, `.is-focus`, `.is-active`, `.is-disabled` (plus `.is-error`, `.is-selected`, `.is-copied`, `.is-current`, `.is-checked`, `.is-on`). Real `:hover`, `:focus-visible`, `:active`, `:disabled` and ARIA states are styled alongside them.

Typical markup:

```html
<button class="cy-btn cy-btn--primary">Run the example</button>
<button class="cy-btn cy-btn--secondary" aria-disabled="true">Install</button>
<a class="cy-badge cy-badge--cobalt" href="#">v4.13.0</a>
```

## Accessibility

- Base body type is IBM Plex Mono at 15px; interactive targets have a 40px minimum height (32px at small size).
- Focus is always a 2px Signal Chalk outline with 2px offset; `.cy-on-field` switches it to Ink. Never remove outlines.
- State is never carried by colour alone: active tabs have a cobalt bar, errors have an `!` glyph and an inset rule, toasts carry an icon and title, chart winners are the only oxide bars.
- Disabled controls use `disabled`/`aria-disabled`; the visual style alone is not the contract.
- Motion respects `prefers-reduced-motion`.
- Text on `--cy-field` and `--cy-oxide` should be checked with a contrast tool whenever sizes drop below 14px; prefer the `-text` aliases on Ink.

## Content rules that belong to the system

- Claims are factual and checkable. The benchmark figure shown in the preview is Tandem's measured geomean ("2.08× faster than C", with only 2 of 22 rows at or under 1.00× C on that run); never render it as "beats C".
- Repo paths, binary names and output shown in components come from captured Tandem 4.13.0 runs.
- No gradients, no off-white page grounds, no second accent, no decorative type outside Anton and IBM Plex Mono.

## Licences

Anton and IBM Plex Mono are SIL Open Font Licence 1.1; licence texts are in `fonts/`. Everything else in this folder is MIT with the Tandem repository.
