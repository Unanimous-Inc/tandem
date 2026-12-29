# The terminal as a grid (`tui`)

`tui` is the terminal UI host object. It owns raw mode, the alternate screen, a
cell framebuffer and the parsing of key bytes into named events — the layer a
terminal UI is built on, and the layer a TUI library's core is.

| Call | Returns | Notes |
|---|---|---|
| `tui.start()` | `boolean` | Raw mode and the alternate screen. `true` when a terminal is attached, `false` when the program has no tty — the framebuffer still works then. |
| `tui.stop()` | `undefined` | Restores the terminal. Also runs at exit, so a panic does not leave the caller's shell in raw mode. |
| `tui.attached()` | `boolean` | Whether `start()` found a terminal. |
| `tui.size()` | `number[]` | `[columns, rows]` of the frame. |
| `tui.resize(cols, rows)` | `undefined` | Sizes the frame yourself: 1..1000 columns, 1..500 rows. What a program without a terminal uses, and what a program that owns part of the screen uses. |
| `tui.clear()` | `undefined` | Every cell blank, default colours. |
| `tui.text(x, y, text, fg?, bg?, attrs?)` | `undefined` | Writes `text` from cell `(x, y)`. A wide glyph covers two cells and a combining mark rides on the cell before it. |
| `tui.box(x, y, w, h, fg?, bg?)` | `undefined` | A single-line border, `w` by `h` cells, corners included. |
| `tui.cursor(x, y)` | `undefined` | Puts the cursor there on the next frame; a negative `x` or `y` hides it. |
| `tui.present()` | `string` | Writes the cells that changed since the last frame and returns those bytes. |
| `tui.feed(bytes)` | `undefined` | Pushes input bytes as if the terminal had sent them. |
| `tui.key(timeoutMs?)` | `object` or `null` | The next key event, or `null` when the wait ran out. No timeout waits until a key arrives. |
| `tui.input(options?)` | `object` | A single-line text field: `{ value?, placeholder?, mask? }`. The object is the field's state — `value`, `cursor`, `placeholder`, `mask`, `fitted`, `focused` — and a form is one object per field. |
| `tui.inputKey(field, key)` | `boolean` | Feeds one key event into the field and answers `true` when the field took it. An unfocused field takes nothing. |
| `tui.inputDraw(field, x, y, width, fg?, bg?)` | `undefined` | Draws the field in a box `width` cells wide: the value or the placeholder, the mask in place of a masked value, and the cursor on the caret's cell while the field has focus. |
| `tui.inputSet(field, value)` | `undefined` | Replaces the value and leaves the caret after it. |

Colours are 256-colour indexes (`0`..`255`), or `-1` for the terminal's own
default. Attributes are the letters `b` (bold), `d` (dim), `i` (italic), `u`
(underline) and `r` (reverse), in any order: `tui.text(1, 0, "error", 1, -1, "b")`.

```tandem
if (!tui.start()) {
  println("this demo wants a terminal");
  process.exit(1);
}
tui.resize(40, 8);
tui.box(0, 0, 40, 8, 4);
tui.text(2, 1, "press q to leave", 15, -1, "b");
tui.present();

for (;;) {
  const key = tui.key();
  if (key === null) continue;
  if (key.name === "q") break;
  tui.text(2, 3, key.name + (key.ctrl ? " with ctrl" : ""), 11);
  tui.present();
}
tui.stop();
```

## The demo

`demos/tui-palette.tdm` is the smallest complete screen: a 46x14 frame with a
wordmark row, rules above and below the list, a full-width selection band, and
a footer that shows either the empty state (`nothing chosen yet`) or the chosen
entry, above a dim row naming the keys. The rows are fixed: header at 1, rules
at 2 and 10, list from 4, status at 11 and the hint at 12 inside a 14-row frame.

## A frame is a diff

`tui.present()` compares the frame against the one the terminal already has and
writes only what changed: one cursor move per run of changed cells, then the
cells, then the attributes they need. A frame where nothing moved writes nothing
and returns `""`. The bytes come back to the caller as well, because a program
without a terminal — a test, a renderer writing to a file — can then assert its
frame instead of guessing at it.

`tui.text` clips a run to the grid before it decodes a code point: a row
outside the grid is a return, a start past the last column draws nothing, and a
run that reaches the right edge stops there. A log view that asks for all
10,000 lines every frame therefore pays for the visible rows and the present,
not for the log.

### Frame timing

`bench/tui/timing.tdm` (`./bench/tui/run.sh`) times two full frames of a 100x30
grid with no terminal attached: a 10,000-line log scrolled a line a frame and a
200-row table scrolled a row a frame. Measured on beasted (x86_64, 4 cores,
load 3.7-5.1), 60 frames, five runs each, median of the run medians and p95s:

| scenario | before clipping: median / p95 | after clipping: median / p95 |
| --- | --- | --- |
| `log-10000` | 20.664 ms / 33.705 ms | 1.405 ms / 2.713 ms |
| `table-200` | 0.691 ms / 1.529 ms | 0.437 ms / 0.470 ms |

Both frames sit under the 16 ms budget after the clip. Before it, the log
frame decoded all 10,000 rows of UTF-8 every frame and spent 1.3x the budget at
the median and 2.1x at p95 to show 29 of them. `tests/cases/2640-tui-offscreen-text-clips-at-the-viewport.tdm`
pins the output and the cost.

## The input widget

`tui.input` is the field: a value, a caret in it, a placeholder shown while it
is empty, a mask that hides what was typed, and a window that scrolls so the
caret is never off the box. It is a plain object, not a handle, so a form is
one object per field and the screen reads and writes them like any record:

```tandem
const name = tui.input({ placeholder: "your name" });
const pw = tui.input({ mask: "*", placeholder: "your password" });

name.focused = true;
tui.inputDraw(name, 12, 5, 38, 15, 0);   // draws the field and the caret's cell
tui.present();

for (;;) {
  const key = tui.key();
  if (key === null) continue;
  const field = name.focused ? name : pw;
  if (!tui.inputKey(field, key)) {
    if (key.name === "tab") { name.focused = !name.focused; pw.focused = !pw.focused; }
    if (key.name === "escape") break;
  }
  tui.inputDraw(field, 12, 5, 38, 15, 0);
  tui.present();
}
```

`tui.inputKey(field, key)` takes the key records `tui.key()` answers, so there
is no second spelling of a key to learn:

| Key | What the field does |
|---|---|
| a printable character | inserts it at the caret, and the caret steps over it |
| `space` | inserts one space, the one printable name that is a word |
| `left`, `right` | one character, which is one step of the caret whatever the byte count |
| `home`, `end` | the start or the end of the value |
| `backspace`, `delete` | drops the character before, or after, the caret |
| `ctrl-left`, `ctrl-right` | steps a word: a run of non-spaces, spaces first |
| `ctrl-w`, `ctrl-backspace` | deletes the word before the caret |
| anything else | the field answers `false` and changes nothing, so `return`, `tab` and `escape` are the screen's |

An unfocused field takes no key at all — that is the whole of focus here, and
it is why `tui.inputDraw` shows the cursor only for the focused field. The
cursor is the terminal's own (`tui.cursor`), placed on the caret's cell inside
the grid, so a terminal blinks it; the cell itself stays as drawn.

A masked field still holds the real value — `field.value` is the text that was
typed — and draws the mask string's first character for every character of it.
`field.fitted` is where the drawn window starts, a byte offset into the value:
it moves when the caret walks past the right edge of the box and back when it
comes inside again. Case
`tests/cases/2642-a-focused-text-input-draws-its-caret-and-mask.tdm` pins the
placeholder, the mask, the cursor's cell and the scroll.

`demos/tui-input.tdm` is the demo screen: a 56x16 sign-in frame with a `name`
field and a masked `password` field, `tab` to move between them, `enter` to
sign in.

The widget's frame is the same budget as any other: `bench/tui/timing.tdm`'s
`input-10k` scenario draws the 10,000-line log with a focused field over it and
feeds the field a key a frame (a character, then backspace, so the field and its
caret are redrawn every frame). 60 frames, five runs on beasted at load average
5.4: median **1.487 ms**, p95 **1.713 ms** — the field costs the cells it shows
and the caret, not the log behind it, and the frame stays inside the 16 ms
budget.

## Key events

`tui.key()` answers an object with the fields a UI library reports:

| Field | Meaning |
|---|---|
| `name` | `"a"`, `"space"`, `"return"`, `"escape"`, `"up"`, `"pageup"`, `"f5"`, … A printable character is itself. |
| `sequence` | The characters the key produced, or the bytes of the sequence. |
| `raw` | The bytes that arrived. |
| `ctrl`, `shift`, `meta` | Modifiers. `meta` is what a terminal without the Kitty protocol reports for `Alt`. |
| `eventType` | `"press"`, or `"release"` for a pointer event. |

The sequence table covers the arrows in both forms (`CSI A` and `SS3 A`), home,
end, insert, delete, page up/down, `F1`..`F12`, shift-tab, return, tab,
backspace, escape, the control letters, and UTF-8 text. A lone escape byte is
decided by a 30 ms grace period, because no byte ends that sequence.

## Mouse events

A terminal reports the pointer as an escape sequence, and a program that had to
read `\x1b[<0;5;3M` would be parsing a terminal instead of writing a screen.
`tui.mouse(true)` asks the terminal for the SGR form of reporting — one report
per event, carrying the cell the pointer is on — and `tui.key()` then answers
pointer events as records like any other key:

| Field | Meaning |
|---|---|
| `name` | `"mouse"`. |
| `button` | `0` left, `1` middle, `2` right, `64` wheel up, `65` wheel down. A report caused by the pointer moving while a button is held carries that button plus `32` (`32` left, `33` middle, `34` right, `35` nothing held). |
| `x`, `y` | The cell the pointer is over, counted from **1** the way the terminal counts. |
| `pressed` | `true` for a button going down, `false` for it coming up. |
| `eventType` | `"press"` or `"release"`. |
| `ctrl`, `shift`, `meta` | The modifier bits travel with the report rather than replacing the button. |

The call answers `true` only when the mode was actually installed. With no
terminal behind the program — a test, a frame written to a file — there is
nothing to ask, so it answers `false` and installs nothing; a terminal that
ignores the sequence is the same case as far as the program can tell, so an app
that needs the pointer reads the answer instead of waiting for events that will
never come. `tui.stop()` turns the reporting off again, because a terminal left
in mouse mode writes escape sequences where a shell expects typing.

Reporting is SGR only (`1006`), on top of `1000` for presses and releases and
`1002` for the motion a drag needs. The older X10 and UTF-8 forms are not
decoded, and a report in those forms arrives as `unknown`.

## What it does not do

- **No layout.** Positions are cells the caller names. Flexbox is a library on
  top; this is what such a library draws into.
- **No hit-testing.** `tui` says which cell the pointer is on; which widget
  that cell belongs to is the layer above, which knows where its boxes went.
- **No drag or hover state of its own.** `1002` reports the motion; the
  program keeps whatever "still dragging" means for it.
- **One terminal per process.** A second `tui.start()` reattaches rather than
  nesting, and there is no second framebuffer.

## Width: two cells, one cell, or none

The framebuffer counts **display columns, not code points**, and it asks the same
rule `unicode.width` answers from: East Asian Wide and Fullwidth characters take
two cells, combining marks and control characters take none, everything else
takes one. Three consequences, and each one is a case:

- **A wide glyph owns both of its cells.** The second cell is a continuation that
  never draws: the terminal already advanced two columns when it painted the
  glyph, so anything written there would push the rest of the row right by one.
  Cases 1458 (a wide column holds its columns at 20, 24, 30 and 40 cells) and 1461
  (a wide label clipped to whole glyphs).
- **One column left is not enough for a wide glyph**, so the cell is blank rather
  than half a glyph — a terminal handed a wide character in a single column
  decides for itself whether to wrap, clip or shift the row. Case 1459.
- **Overwriting either half clears the other**, so a narrow character written
  where a wide one stood does not leave its second half behind.

## Narrow terminals: a strip elides, it does not shift

A tab strip whose last label does not fit has two honest answers: scroll it, or
keep it still and cut it. `tui` pins nothing itself — a strip is a program — but
the rule this tree's cases use is **elide**, because a frame is a still picture:
scrolling needs state between frames and a way for the reader to learn the strip
moved, while an elided strip says the same thing every frame.

The strip keeps whole labels while each fits beside its `" | "` separator, skips
the first label that does not fit, and gives the ellipsis the column its
separator would have taken. Case 1460 pins the three strips that fall out of that
rule at 16, 20 and 30 columns.

## Why not link OpenTUI itself

OpenTUI's native core is a Zig library with an experimental C ABI
(`opentui.h`, `ot_*`, ABI version 2 — "this header does not stabilize the
library's legacy renderer, Yoga, or other FFI exports", and the C and Zig
guides both build it from a source checkout with `bun install` and
`prepare:zig`). A Tandem program's runtime is compiled into the binary and links
nothing platform-specific, so a per-platform, version-locked shared library is a
different project: an FFI door and a vendored native dependency. What is here is
the surface OpenTUI's renderer needs from its host — cells, a diffed frame,
named key events — so a program written against this shape can be ported to
OpenTUI's component tree, and a binding to `opentui.h` becomes an addition
beside `runtime/tui.c` rather than a redesign of it.
