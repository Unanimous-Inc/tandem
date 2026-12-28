# The development server (`tandem web dev`)

`tandem web dev` builds a Tandem web app, serves a static root on `127.0.0.1`,
watches the source tree, and live-reloads the browser through an SSE endpoint.

```sh
tandem web dev app.tdm --root public --port 3000
```

The app entry is compiled with the normal `tandem build` pipeline. Its output
is a starting compile check: the dev server serves the files under `--root`
(default: the folder containing `app.tdm`), injects a small live-reload client
into every HTML response, and polls the root and app file. When a change
appears, it runs the build again; a successful rebuild increments the reload
generation and broadcasts an SSE `reload` event to every open browser.

| option | default | meaning |
| --- | --- | --- |
| `--root <dir>` | app folder | files served by the dev server |
| `--port <n>` | `3000` | TCP port on `127.0.0.1` |
| `--host <host>` | `127.0.0.1` | bind address |
| `--interval <ms>` | `150` | polling interval for the source tree |

## Live reload

Every served `.html` response gets this client inserted before `</body>` (or
appended at the end):

```html
<script>new EventSource("/__tandem/reload").addEventListener("reload", function () { location.reload(); });</script>
```

`GET /__tandem/reload` is a `text/event-stream` response. It sends
`: connected`, and on each successful rebuild:

```text
event: reload
data: 1
```

HTML responses carry `Cache-Control: no-store`. The SSE endpoint is served even
while the build is failing, so a fixed source file reloads the browser back to
the working page.


## Production builds (`tandem web build`)

`tandem web build` compiles the app into a deployable out directory and
fingerprints its static assets:

```sh
tandem web build app.tdm --root public --out dist
```

The out directory has two entries:

| path | contents |
| --- | --- |
| `dist/server` | the app compiled with `tandem build` |
| `dist/public/` | static files from `--root`; non-HTML files are copied as `<name>.<8hex>.<ext>` using an FNV-1a hash of their bytes, and the HTML files at their original paths have those references rewritten |

For example `public/style.css` and `public/app.js` become
`public/style.<hash>.css` and `public/app.<hash>.js`, while `index.html` still
has `href="style.<hash>.css"` and `src="app.<hash>.js"`. Root-relative
(`/style.css`), dot-relative (`./style.css`) and path-relative references to a
fingerprinted file are rewritten. The standard `std/web/assets` handler treats
a content-hashed name as `public, max-age=31536000, immutable` and an
unhashed HTML page as `public, max-age=3600`, so no separate header table is
needed.

Text assets are also written as precompressed `.gz` siblings when the gzip is
smaller than the original (`.html`, `.htm`, `.css`, `.js`, `.mjs`, `.json`,
`.svg`, `.txt`, `.xml`, `.map` and `.webmanifest`). The built server serves the
`.gz` file for `Accept-Encoding: gzip`, sending `content-encoding: gzip` and
`vary: accept-encoding`; the same URL without that header serves the original
file unchanged.

### Conditional requests

A built asset's strong `ETag` is the SHA-256 hash of its bytes, so it is
derived from content rather than modification time. The tag is the same for the
plain and gzip representations of one URL. A request carrying a matching
`If-None-Match` receives `304 Not Modified` with no body; a changed file or a
mismatched tag receives `200` and the current representation. `Last-Modified`
and `If-Modified-Since` remain available as the date fallback when no tag is
sent.

| option | default | meaning |
| --- | --- | --- |
| `--root <dir>` | app folder | static files to fingerprint |
| `--out <dir>` | `<root>/dist` | deployable output directory (must differ from `--root`) |
| `--watch` | off | rebuild when the app or static root changes |
| `--interval <ms>` | `150` | watch polling interval |

The default is a one-shot build: it exits `0` on success and `1` when the
compiler fails. With `--watch`, the command keeps the last successful output,
rebuilds on each change, and prints `rebuilt` or `build failed; waiting for
changes`. The watcher is the same tree signature the dev server uses, with the
out directory skipped so a build never triggers itself.

## Build failures

A failed build prints the compiler diagnostics and a short
`tandem web dev: build failed; serving the error page` line to the terminal.
The dev server stays up and answers requests with an HTML `500` page titled
**Build failed**, showing the compiler's message (HTML-escaped) and the same
reload client. The next successful build replaces that page.

## Limits

- The dev server serves static files; it does not mount a router or server-side
  handler. A server-rendered app uses its own server in production and points
  `tandem web dev` at the static assets it serves.
- The watcher is a polling hash over file metadata under the root and the app
  file, not inotify; it is portable and cheap for a development tree.
- `tandem web dev` binds `127.0.0.1` by default and has no authentication; it is
  a local development tool.
