# Static files and uploads (`std/web/assets`)

What a hosted page is actually made of: files served with the right type, a
cache policy that follows the name, ranges, compression, and an upload path that
does not trust what the client says its file is.

```tandem
import * as assets from "../../std/web/assets.tdm";
import * as web from "../../std/net/http.tdm";

const statics = new assets.Assets({
  root: "public",
  // Optional: one explicit Cache-Control for every file answer. Leave it empty
  // to keep the content-hash policy below.
  cacheControl: "private, max-age=60",
});
const server = web.create((req) => statics.handle(req), { port: 8080 });
server.start();
```

## Serving

`Assets.handle(req)` answers a `GET` or `HEAD`; anything else is a 405 with
`Allow`, which is what lets it sit behind a router.

| decision | how |
| --- | --- |
| which file | the path is percent-decoded once, refused on `..` or a backslash (403) and on a NUL (400), joined under the root, and the file's canonical path is checked against the root again — so a symlink that points outside is refused too (403) |
| directory | without its trailing slash a 301 to the slash; with it, `index.html` or whatever `index` names; no index is a 404, and `index: ""` refuses directories (403) rather than listing them |
| type | the extension, from a table of the types a page is made of; anything else is `application/octet-stream` |
| changed? | a strong `ETag` of size and mtime and a `Last-Modified` date; `If-None-Match` (and `*`) answers 304 with no body and takes precedence over the date; `If-Modified-Since` answers 304 when there is no tag |
| which bytes | a single `Range` is a 206 with `Content-Range`; a suffix range is the last N bytes; past the end or a multi-range request is a 416 naming the size (`Content-Range: bytes */size`) with no partial body |
| compression | `gzip` when the client accepts it and the type is text worth it; a `.gz` beside a file is preferred; a `.br` beside a file is served if one exists |
| how long | a name carrying a content hash (`app.9f2c1ab4.js`) is `public, max-age=31536000, immutable`; anything else is `public, max-age=3600` with its `ETag`; a non-empty `cacheControl` option replaces this header on every file answer, including 304 |

The body is streamed in 64 KiB windows through the connection's writer, so a
large video is never one value in memory. `HEAD` returns the headers a `GET`
would and no body.

## Uploads

```tandem
const uploads = new assets.Uploads({ dir: "uploads", maxBytes: 8 * 1024 * 1024 });
const stored = uploads.put(req);        // { name, type, size, path }
const res = uploads.serve(stored.name); // 200 or 404
```

- **The name is generated**: 16 random bytes, base64url, plus the extension of
  the sniffed type. Two uploads called `photo.png` cannot replace each other,
  and a stored name says nothing about who sent it.
- **The type comes from the bytes.** PNG, JPEG, GIF, WebP, WAV, PDF, OGG, ZIP,
  gzip, MP4 (`ftyp`), FLAC are recognised by their magic bytes; the
  `content-type` header is read for nothing. Anything else — including HTML, SVG
  and a script — is a 415. A stored file whose type is a guess is how an upload
  directory becomes a script host.
- **Written temp-then-rename**, mode 0644, so a reader never sees half a file.
- **Served back as an attachment** with `X-Content-Type-Options: nosniff` and a
  private cache policy.
- `multipart/form-data` is not accepted by `Uploads.put` (415): it wants the
  raw file. Use `Request.multipart()` and the parser in `std/net/http` for
  browser form uploads (see `docs/net-http.md`).

## Limits

- **Brotli is not in the runtime.** A `.br` beside a file is served when one
  exists; nothing here compresses to brotli. When `std.compress` has it,
  `negotiate()` is the one function that changes.
- **Uploads are buffered in memory** up to `maxBytes` (the request body limit
  of the HTTP server is separate and comes first).
- **No directory listing.**
- **`If-Range` is compared by tag**, not by date.
- **A multi-range request is not served as multipart/byteranges**: it is a 416 with `Content-Range: bytes */size`; a client can retry without `Range` for the whole file.
