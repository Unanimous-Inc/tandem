# Native windows and widgets (`ui`)

`ui` is the library a native application is written with: a window, a canvas of
pixels to draw on, input, timers and a frame loop, and — on top of them, in
later units — a widget set and a layout engine. It lives in the tandem tree at
`lib/ui/` and it is written in tandem. Nothing here wraps GTK, Qt, SDL, Skia or
Cairo, and nothing here links a C library for the window: the X11 requests are
built in `lib/ui/x11.tdm` and written to the display's socket.

```tandem
import { App, Canvas, Color } from "../lib/ui/ui.tdm";

const app = new App();
const window = app.window("Hello", 640, 400, 0x14171c);

window.onPaint((canvas: Canvas): void => {
  canvas.clear(0x14171c);
  canvas.text(24, 24, "hello from tandem", 0xe8ecf2, 2);
});

window.onKey((event): boolean => {
  println("key " + event.key);
  return true;
});

await app.run();
```

`demos/ui-window.tdm` is the program the first slice ships: a window that
paints, draws text, animates, reports its own pace and closes on Escape or on
the window's close button. A program imports the library by path, as it does
any module in the tree: `import { App, Canvas, Color } from "../lib/ui/ui.tdm"`.

## Status: what this slice is

| Piece | State |
|---|---|
| X11 connection, auth, setup, keyboard map | **implemented** (`lib/ui/x11.tdm`) |
| Window: create, title, `WM_DELETE_WINDOW`, map, destroy | **implemented** |
| Canvas: clear, fill, stroke, text, clip, pixel surface | **implemented** (`lib/ui/raster.tdm`) |
| Bundled bitmap font, 8x16, ASCII 32..126 | **implemented** (`lib/ui/font.tdm`) |
| Events: expose, resize, key, pointer, wheel, close | **implemented** (`lib/ui/ui.tdm`) |
| Frame loop, frame callback, idle wait, timers | **implemented** |
| Widgets: button, label, input, checkbox, scroll list, menu, dialog | **contract only** — units 2..n |
| Layout: stack, row, padding, alignment, flex weights | **contract only** |
| Style tokens beyond the default theme | **contract only** |
| Font stack: sizes, weights, proportional, fallbacks | **contract only** |
| Wayland (`xdg-shell`) backend | **not started** |

The contract below is what the later units are written against. A name in it is
either implemented in this slice or explicitly marked as pending in the table
above; nothing is invented twice.

## The application

| Call | Returns | Notes |
|---|---|---|
| `new App(display?)` | `App` | Connects to `$DISPLAY` (or the name given). Throws when there is no X server to connect to. |
| `app.window(title, width, height, background?)` | `Window` | Opens a window at 64,64 with `background` as its pixel (default black). |
| `await app.run()` | `undefined` | Runs until the last window closes or `quit()` is called. |
| `app.quit()` | `undefined` | Ends the loop after the current frame. |
| `app.after(ms, callback)` | `number` | A one-shot timer; the callback draws on the loop's own thread. Returns the timer id. |
| `app.cancel(id)` | `undefined` | Cancels a timer. A cancelled timer never fires and never holds the program open. |
| `app.theme` | `Theme` | The tokens below. |

## A window

| Call | Returns | Notes |
|---|---|---|
| `window.onPaint(handler)` | `Window` | Draws the whole window. Called on the first frame, on expose, on resize and after `requestFrame()`. |
| `window.onFrame(handler)` | `Window` | A continuous frame callback, paced at 60 Hz, `{time, delta, frames}`. Draw only what changed. |
| `window.onKey(handler)` | `Window` | `KeyEvent`; return `true` when the key was used, `false` to let the default run (Escape closes when nothing handled it). |
| `window.onPointer(handler)` | `Window` | `PointerEvent` for down, up, move and wheel. |
| `window.onResize(handler)` | `Window` | `ResizeEvent` after the canvas has been resized. |
| `window.onClose(handler)` | `Window` | Before the window is destroyed, whether Escape, the close button or `close()` asked. |
| `window.requestFrame()` | `undefined` | Repaints once, at the next frame, through `onPaint`. |
| `window.setTitle(title)` | `undefined` | Rewrites `WM_NAME` and `_NET_WM_NAME`. |
| `window.width()`, `window.height()` | `number` | The canvas's size in pixels. |
| `window.canvas` | `Canvas` | The surface to draw on, inside or outside a frame callback. |

A window is a toplevel on the display's root. Positions are pixels, the title
bar belongs to the window manager, and closing the window destroys it; a program
whose last window closed ends unless it keeps the loop alive with a timer.

## The canvas

The canvas is a pixel surface and a drawing device at once: every call writes
into `canvas.pixels` (so a later text run blends over what is already there) and
sends the cheapest X11 request that draws it. A rectangle is one
`PolyFillRectangle` of twenty bytes, a run of text is one `PutImage` of the
run's own pixels, and a clear is the same rectangle as the window.

| Call | Returns | Notes |
|---|---|---|
| `canvas.clear(color)` | `undefined` | Fills the window. `color` is `0xRRGGBB`. |
| `canvas.fillRect(x, y, w, h, color)` | `undefined` | Axis-aligned, clipped to the canvas and to `setClip`. |
| `canvas.strokeRect(x, y, w, h, color)` | `undefined` | A one-pixel outline: four fills. |
| `canvas.text(x, y, text, color, scale?)` | `number` | Draws a run and returns its advance in pixels. `scale` repeats every font pixel (2 is a heading). |
| `canvas.textWidth(text, scale?)` | `number` | What `text` will advance, without drawing. |
| `canvas.setClip(x, y, w, h)` | `undefined` | Restricts the pixel side of drawing; server-side fills honour the rectangle they are given. |
| `canvas.pixels` | `number[]` | One packed `0xRRGGBB` per pixel, row-major. |

The font is the bundled 8x16 bitmap: one glyph per character, `textWidth` is
`8 * scale` per character. Proportional text, several sizes and a real font
stack arrive with the widget set, behind this same call shape.

## Style tokens

`Theme` is a value object a window draws with; the defaults are a dark surface.

| Token | Default | Meaning |
|---|---|---|
| `background` | `#14171c` | The window behind everything. |
| `surface` | `#1c2027` | Bars, header, the inside of a control. |
| `raised` | `#262b34` | A control lifted off the surface. |
| `text` | `#e8ecf2` | Primary text. |
| `muted` | `#8b94a3` | Secondary text and hints. |
| `accent` | `#6aa7ff` | Selection, focus, the one thing to look at. |
| `warning` | `#f0b85a` | A paused or interrupted state. |
| `border` | `#2f353f` | One-pixel separators. |
| `radius` | `6` | Corner radius in pixels. |
| `spacing` | `8` | The base spacing unit; every padding is a multiple. |

`Color` is `new Color(r, g, b)`, `Color.hex(0xRRGGBB)`, `color.value()` and
`color.mix(other, amount)`.

## Events

| Event | Fields |
|---|---|
| `KeyEvent` | `key` (a name such as `"Escape"`, `"Enter"`, `"ArrowLeft"`, `"F1"`, or the character itself), `text` (what the key types, `""` for a key that types nothing), `ctrl`, `shift`, `alt`, `superKey` |
| `PointerEvent` | `kind` (`"down"`, `"up"`, `"move"`, `"wheel"`), `x`, `y`, `button` (0 left, 1 middle, 2 right, -1 when none), `wheel` (+1 up, -1 down), `ctrl`, `shift`, `alt` |
| `ResizeEvent` | `width`, `height` |
| `FrameEvent` | `time` (ms), `delta` (ms since the last frame), `frames` (frames drawn so far) |
| `CloseEvent` | none; `onClose` takes no argument |

Escape closes the window when no key handler returned `true`. The window
manager's close button arrives as `WM_DELETE_WINDOW` and takes the same path.

## Layout and widgets (the contract)

The widget set is built on the canvas, not beside it. A widget tree is measured
and arranged before it is drawn, and both passes are tandem code:

```tandem
// The shape the widget units implement; not in this slice.
const root = ui.column({ gap: 12, padding: 16 }, [
  ui.label("Settings", { scale: 2 }),
  ui.row({ gap: 8 }, [
    ui.input({ id: "name", weight: 1, value: "tandem" }),
    ui.button("Save", { onPress: save }),
  ]),
  ui.checkbox({ id: "wrap", label: "Wrap long lines", checked: true }),
  ui.scroll({ height: 240 }, [
    ui.list(options, { onSelect: choose, rowHeight: 28 }),
  ]),
]);
window.show(root);
```

| Layout | Call | Meaning |
|---|---|---|
| Column | `ui.column(options, children)` | Children stacked top to bottom. |
| Row | `ui.row(options, children)` | Children left to right. |
| Padding | `options.padding` | Pixels inside the container, or `[vertical, horizontal]`. |
| Gap | `options.gap` | Pixels between children. |
| Alignment | `options.align` | `"start"`, `"center"`, `"end"`, `"stretch"` across the axis. |
| Weight | `options.weight` | A flex weight: how much of the leftover space the child takes. |

| Widget | Call | Notes |
|---|---|---|
| Label | `ui.label(text, options)` | Text with the theme's colour, optionally scaled. |
| Button | `ui.button(text, { onPress })` | Focusable, Enter and Space activate, hover and press states. |
| Text input | `ui.input({ id, value, onInput })` | Caret, selection, clipboard, IME-free text entry. |
| Checkbox | `ui.checkbox({ id, label, checked, onChange })` | Toggle with the keyboard. |
| Scroll list | `ui.list(items, { rowHeight, onSelect })` | Clipped rows, wheel and keyboard scrolling. |
| Menu | `ui.menu(items)` | A popup with keyboard navigation. |
| Dialog | `ui.dialog({ title, body, actions })` | Modal, centred, Escape cancels. |

A widget is identified by `id` when it keeps state between frames (focus,
caret, scroll offset); a widget without one is stateless and is drawn from its
arguments alone. `window.show(root)` replaces this slice's `onPaint`: the tree
is arranged and drawn, and exposed regions are redrawn from the tree rather than
from a callback.

## The frame loop

- A window with an `onFrame` handler is paced to 60 Hz (`FRAME_MS`, 16 ms). The
  loop runs the handler, then presents.
- A window without one waits for input: the loop looks for packets every
  `IDLE_POLL_MS` (4 ms) and draws nothing, so an idle window paints nothing at
  all.
- `onPaint` is a full repaint. It runs on the first frame, on expose, on resize
  and after `requestFrame()`, and never otherwise.
- Requests are written as they are made, in order, so a frame's drawing reaches
  the server before the loop sleeps.
- Measured on the machine this was built on, with `demos/ui-window.tdm` at
  720x460 and the box moving once per frame: **60.5 frames/s** while animating
  (303 frames in 5 s, sampled every second) and **1 paint in 4 s** while idle.

## Errors

Failures are tandem errors with a message that says what could not happen:

```
ui: DISPLAY is not set, so there is no X server to open a window on
ui: no X server at /tmp/.X11-unix/X1; the display :1 is not reachable
ui: the X server refused the connection: ...
```

A program that cannot reach a display fails at `new App()`, not on the first
draw.

## What it does not do

- **No Wayland backend.** The client speaks X11, through Xwayland where the
  session is Wayland. A `xdg-shell` backend is the second backend, written to
  the same public surface.
- **No server-side text.** Text is a bundled bitmap; every run is a `PutImage`
  of its own pixels. A glyph cache and a real font stack come with the widgets.
- **No clipping of server-side fills.** `setClip` restricts what the canvas
  draws, and a fill sends the clipped rectangle it computed; a clip region that
  is not a rectangle is not sent to the server.
- **No layout in this slice.** Widgets, layout and `window.show` are the
  contract the next units fill in.
- **One window per program is the tested shape.** Several windows are tracked by
  window id, but the slice's demo and its case exercise one.
