# Guestbook — the framework layer example

A complete little app on `std/web/app`: a layout template, a static stylesheet,
a server-mode session with CSRF on the POST, a form body, a cookie and a
redirect. The program makes its own requests on an ephemeral port and exits, so
it runs as a smoke test.

```sh
bin/tandem build examples/web-app/app.tdm -o /tmp/guestbook
cd "$(git rev-parse --show-toplevel)" && /tmp/guestbook
# guestbook ok: 1 entry
```

The views live in `views/` (loaded by name by `App({ views })`) and the static
file in `public/` (mounted at `/static`). The framework contract is in
[`docs/web-framework.md`](../../docs/web-framework.md).
