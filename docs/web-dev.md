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
