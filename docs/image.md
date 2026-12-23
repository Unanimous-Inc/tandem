# Images, canvas and text

The `image` and `canvas` namespaces are first-party code in the runtime
(`runtime/png.c`, `jpeg.c`, `gif.c`, `resize.c`, `canvas.c`, `font.c`). Nothing
is linked in for them and no browser engine is pulled in: a bot that draws a rank
card uses the codecs and the drawing layer and nothing else.

An image, a canvas and a loaded font are opaque positive-number handles. A
handle that was never opened is a thrown `TypeError` in a sentence naming the
call.

## `image` — codecs and resampling

Pixels are 8-bit RGBA with straight alpha. Every decoder produces that format
and every encoder consumes it.

| call | what it does |
| --- | --- |
| `image.decode(bytes)` | Sniffs PNG, JPEG or GIF from the bytes and decodes it. WebP and BMP are *recognised* and refused in a sentence; they are not decoded in this tree. |
| `image.decodeFile(path)` | Reads the file and decodes it the same way. |
| `image.format(bytes)` | The format's name from its magic bytes: `png`, `jpeg`, `gif`, `webp`, `bmp` or `unknown`. |
| `image.info(bytes)` | `{ format, width, height }` from the headers, without decoding the pixels. |
| `image.size(img)` | `[width, height]`. |
| `image.width(img)` | The width in pixels. |
| `image.height(img)` | The height in pixels. |
| `image.create(width, height)` | A transparent image of that size. |
| `image.fromRGBA(width, height, bytes)` | Wraps `width * height * 4` bytes of RGBA. |
| `image.toRGBA(img)` | The pixels as a string of `width * height * 4` bytes. |
| `image.getPixel(img, x, y)` | `[r, g, b, a]`. |
| `image.setPixel(img, x, y, [r, g, b, a])` | Writes one pixel; three or four components. |
| `image.fill(img, r, g, b, a)` | Fills every pixel. |
| `image.resize(img, width, height, filter?)` | Resamples. `filter` is `box` (exact area average), `bilinear` or `lanczos` (the default, 3-lobed). The kernel support scales with the downscale factor, so shrinking averages over the source pixels rather than point-sampling them, on premultiplied colour. |
| `image.crop(img, x, y, width, height)` | A rectangle of the image. |
| `image.encode(img, format, quality?, subsample?, orientation?)` | `png` (quality is the zlib level 0-9, default 6), `jpeg` (quality 1-100 default 85; subsample `1` = 4:4:4 or `2` = 4:2:0 default; orientation 1-8 written as EXIF when given) or `gif` (median-cut palette of at most 256 colours). Returns the encoded bytes. |
| `image.save(img, path, format?, quality?)` | Encodes and writes the file; the format defaults to the extension. Returns the byte count. |

### What the decoders handle

- **PNG** (ISO 15948): colour types 0, 2, 3, 4 and 6; bit depths 1, 2, 4, 8 and
  16; `tRNS` transparency in all three forms; Adam7 interlacing; all five
  scanline filters; every chunk CRC verified. 16-bit samples are taken as their
  high byte.
- **JPEG** (T.81): baseline and extended sequential, progressive with
  successive approximation, restart intervals, grey / YCbCr / RGB / CMYK / YCCK,
  4:4:4, 4:2:2, 4:2:0 and 4:4:0 sampling, and EXIF orientation applied.
- **GIF** (89a): global and local colour tables, LZW, interlacing, transparency.
  A multi-frame file yields its first frame.

The encoder side writes an 8-bit PNG with a per-row adaptive filter and the
tree's own zlib, a baseline JPEG with the Annex K Huffman tables and libjpeg's
quality scaling, and a GIF through median-cut quantisation.

## `canvas` — the 2D drawing layer

A canvas is premultiplied RGBA while it is being drawn and is converted to
8-bit straight RGBA when it becomes an image. Coverage is computed analytically
in x and with four sub-scanlines in y, so edges and glyphs are anti-aliased
without supersampling a whole tile. Paths are flattened into device space as
they are built: the current transform applies at `moveTo`/`lineTo` time, the
rule the web canvas follows.

### Life and pixels

| call | what it does |
| --- | --- |
| `canvas.new(width, height)` | A transparent canvas. |
| `canvas.width(c)` | The width in pixels. |
| `canvas.height(c)` | The height in pixels. |
| `canvas.toImage(c)` | The canvas as an image handle, straight RGBA. |
| `canvas.encode(c, format, quality?)` | `toImage` then `image.encode` in one call. |
| `canvas.getPixel(c, x, y)` | `[r, g, b, a]`. |
| `canvas.setPixel(c, x, y, [r, g, b, a])` | Writes one pixel. |

### State and transforms

| call | what it does |
| --- | --- |
| `canvas.save(c)` | Pushes the current state (transform, paint, line style, alpha, font, clip). |
| `canvas.restore(c)` | Pops it. |
| `canvas.translate(c, x, y)` | Moves the origin. |
| `canvas.scale(c, sx, sy)` | Scales. |
| `canvas.rotate(c, radians)` | Rotates. |
| `canvas.transform(c, [a, b, c, d, e, f])` | Right-multiplies the transform by that matrix. |
| `canvas.setTransform(c, [a, b, c, d, e, f])` | Replaces the transform. |

### Style

| call | what it does |
| --- | --- |
| `canvas.setFill(c, r, g, b, a)` | Solid fill colour, 0-255 components. |
| `canvas.setStroke(c, r, g, b, a)` | Solid stroke colour. |
| `canvas.linearGradient(c, x0, y0, x1, y1, stops)` | Sets the fill to a linear gradient. `stops` is an array of `[offset, r, g, b, a]` rows (or flat numbers). |
| `canvas.radialGradient(c, x, y, r0, r1, stops)` | Sets the fill to a radial gradient centred on `(x, y)` from radius `r0` to `r1`. |
| `canvas.setLineWidth(c, width)` | Stroke width in user units. |
| `canvas.setLineJoin(c, name)` | `miter`, `round` or `bevel`. |
| `canvas.setLineCap(c, name)` | `butt`, `round` or `square`. |
| `canvas.setMiterLimit(c, limit)` | The miter length limit, default 10. |
| `canvas.setGlobalAlpha(c, alpha)` | 0-1, multiplied into every subsequent draw. |

### Paths and drawing

| call | what it does |
| --- | --- |
| `canvas.beginPath(c)` | Starts a fresh path. |
| `canvas.moveTo(c, x, y)` | Starts a subpath. |
| `canvas.lineTo(c, x, y)` | Adds a line segment. |
| `canvas.quadTo(c, cx, cy, x, y)` | A quadratic Bezier. |
| `canvas.cubicTo(c, [cx1, cy1, cx2, cy2, x, y])` | A cubic Bezier. |
| `canvas.arc(c, cx, cy, radius, start, end)` | Adds an arc (radians, clockwise). |
| `canvas.ellipse(c, cx, cy, rx, ry, rotation)` | Adds a full ellipse. |
| `canvas.closePath(c)` | Closes the current subpath. |
| `canvas.rect(c, x, y, w, h)` | Adds a rectangle as its own subpath. |
| `canvas.roundRect(c, x, y, w, h, r)` | A rectangle with circular corners. |
| `canvas.fill(c)` | Fills the path, nonzero winding, through the fill paint. |
| `canvas.stroke(c)` | Strokes the path through the stroke paint (segments as quads, joins and caps as polygons). |
| `canvas.clip(c)` | Intersects the clip with the path. |
| `canvas.fillRect(c, x, y, w, h)` | A filled rectangle. |
| `canvas.strokeRect(c, x, y, w, h)` | A stroked rectangle. |
| `canvas.clearRect(c, x, y, w, h)` | Clears the rectangle to transparent. |
| `canvas.drawImage(c, img, x, y, w, h)` | Blits the whole image into that rectangle, through the current transform and alpha. |

### Text

| call | what it does |
| --- | --- |
| `canvas.loadFont(name?)` | Loads a font from a path or a family name found by system discovery, or the default sans when omitted. Returns a font handle. |
| `canvas.fontInfo(font)` | `{ family, unitsPerEm, glyphs, ascender, descender, cff }`. |
| `canvas.fonts()` | The family names installed on the box. |
| `canvas.setFont(c, font, size)` | The font and its size in pixels. |
| `canvas.setTextAlign(c, name)` | `left`, `center` or `right`. |
| `canvas.setTextBaseline(c, name)` | `alphabetic`, `top`, `middle` or `bottom`. |
| `canvas.measureText(c, text)` | `{ width, ascent, descent }` in user units, before drawing. |
| `canvas.fillText(c, text, x, y)` | Draws the text through the fill paint. |
| `canvas.strokeText(c, text, x, y)` | Strokes the glyph outlines through the stroke paint. |

Fonts are TrueType (`glyf` outlines, simple and composite) and OpenType CFF
(Type 2 charstrings). Glyph shapes are unhinted: a canvas does not snap stems.
Text is laid out left to right with `hmtx` advances and `kern` pairs. Complex
shaping (Arabic, Indic), ligatures and bidi are not implemented; a run of
combining marks is drawn at the advance the font gives it.

Font discovery reads `/usr/share/fonts`, `/usr/local/share/fonts` and
`~/.local/share/fonts` on Linux, and `/System/Library/Fonts`, `/Library/Fonts`
and `~/Library/Fonts` on macOS, reading only each file's table directory and
`name` table for the family. The list is cached for the life of the process.

## Measured

The benchmark in `benchmarks/image-rank-card.tdm` draws a 1200x630 rank card
(gradient background, rounded avatar with a ring, three text runs) and reports
milliseconds per card; `benchmarks/image-rank-card.mjs` is the same card drawn
by `@napi-rs/canvas` on the same box for comparison.
