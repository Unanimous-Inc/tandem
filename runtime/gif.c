// Tandem runtime: GIF87a/GIF89a decoding and encoding.
//
// Decode: the global and local colour tables, the interlaced row order, LZW
// with a variable code width and the clear code, and transparency through the
// graphic control extension. A multi-frame file yields its first frame, which
// is what a still-image pipeline asks for; this is not an animation decoder and
// does not pretend to be one.
//
// Encode: median-cut quantisation to at most 256 colours (the transparent slot
// is reserved when any pixel needs it), the LZW compressor, and no interlace
// flag -- a still frame has no reason to hide its rows.

#include "tandem.h"
#include "img.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void gif_fail(ImgErr *err, const char *what) {
    snprintf(err->msg, sizeof err->msg, "gif: %s", what);
}

// ---- decoding -----------------------------------------------------------

typedef struct {
    const unsigned char *data;
    size_t len;
    size_t pos;
} GB;

static int gb_u8(GB *b) { return b->pos < b->len ? b->data[b->pos++] : -1; }

static int gb_u16(GB *b) {
    int lo = gb_u8(b), hi = gb_u8(b);
    if (lo < 0 || hi < 0) return -1;
    return lo | (hi << 8);
}

#define GIF_MAX_CODES 4096

// One LZW pass over a sub-blocked stream, writing `npix` palette indices.
static bool gif_lzw_decode(GB *b, unsigned char *out, size_t npix, int min_code_size,
                           ImgErr *err) {
    if (min_code_size < 1 || min_code_size > 11) {
        gif_fail(err, "the LZW code size is out of range");
        return false;
    }
    int clear = 1 << min_code_size;
    int eoi = clear + 1;
    int code_size = min_code_size + 1;
    int next = eoi + 1;

    int prefix[GIF_MAX_CODES];
    unsigned char suffix[GIF_MAX_CODES];
    unsigned char first[GIF_MAX_CODES];
    unsigned char stack[GIF_MAX_CODES];
    for (int i = 0; i < clear; i++) {
        prefix[i] = -1;
        suffix[i] = (unsigned char)i;
        first[i] = (unsigned char)i;
    }

    // The compressed bytes are a run of length-prefixed sub-blocks.
    unsigned char *stream = NULL;
    size_t stream_len = 0, stream_cap = 0;
    for (;;) {
        int n = gb_u8(b);
        if (n <= 0) break;
        if (b->pos + (size_t)n > b->len) {
            gif_fail(err, "a data sub-block runs past the end of the file");
            free(stream);
            return false;
        }
        if (stream_len + (size_t)n > stream_cap) {
            size_t cap = stream_cap ? stream_cap * 2 : 4096;
            while (cap < stream_len + (size_t)n) cap *= 2;
            unsigned char *grown = (unsigned char *)realloc(stream, cap);
            if (!grown) {
                gif_fail(err, "out of memory for the compressed stream");
                free(stream);
                return false;
            }
            stream = grown;
            stream_cap = cap;
        }
        memcpy(stream + stream_len, b->data + b->pos, (size_t)n);
        stream_len += (size_t)n;
        b->pos += (size_t)n;
    }

    size_t at = 0;
    uint32_t bitbuf = 0;
    int bitcnt = 0;
    size_t written = 0;
    int prev = -1;

    for (;;) {
        while (bitcnt < code_size && at < stream_len) {
            bitbuf |= (uint32_t)stream[at++] << bitcnt;
            bitcnt += 8;
        }
        if (bitcnt < code_size) break;
        int code = (int)(bitbuf & ((1u << code_size) - 1));
        bitbuf >>= code_size;
        bitcnt -= code_size;

        if (code == clear) {
            code_size = min_code_size + 1;
            next = eoi + 1;
            prev = -1;
            continue;
        }
        if (code == eoi) break;

        if (prev < 0) {
            if (code >= next) {
                gif_fail(err, "the LZW stream starts with a code it has not defined");
                free(stream);
                return false;
            }
            if (written < npix) out[written++] = suffix[code];
            prev = code;
            continue;
        }

        // The string for `code` is walked backwards through `prefix` into the
        // stack, then written forwards.
        int sp = 0;
        int work = code;
        bool kwkwk = false;
        if (code >= next) {
            if (code > next) {
                gif_fail(err, "the LZW stream names a code past its table");
                free(stream);
                return false;
            }
            // The code being defined right now: the previous string plus its
            // own first character.
            work = prev;
            kwkwk = true;
        }
        int guard = 0;
        while (work >= clear && guard++ < GIF_MAX_CODES) {
            stack[sp++] = suffix[work];
            work = prefix[work];
        }
        if (work >= 0) stack[sp++] = suffix[work];
        else if (work < 0 && work != -1) {
            gif_fail(err, "the LZW table chain is broken");
            free(stream);
            return false;
        }
        if (kwkwk) {
            unsigned char last = stack[sp - 1];
            stack[sp++] = last;
        }
        while (sp > 0 && written < npix) out[written++] = stack[--sp];

        if (next < GIF_MAX_CODES) {
            // The new entry extends the previous string by the first character
            // of the string just written out.
            prefix[next] = prev;
            suffix[next] = first[kwkwk ? prev : code];
            first[next] = first[prev];
            next++;
            if (next == (1 << code_size) && code_size < 12) code_size++;
        }
        prev = code;
    }
    free(stream);
    if (written < npix) {
        gif_fail(err, "the frame's pixel data ends early");
        return false;
    }
    return true;
}

Image *img_gif_decode(const unsigned char *data, size_t len, ImgErr *err) {
    if (len < 13 || (memcmp(data, "GIF87a", 6) != 0 && memcmp(data, "GIF89a", 6) != 0)) {
        gif_fail(err, "not a GIF file");
        return NULL;
    }
    GB b = {data, len, 6};
    int width = gb_u16(&b), height = gb_u16(&b);
    if (width <= 0 || height <= 0 || width > IMG_MAX_SIDE || height > IMG_MAX_SIDE ||
        (size_t)width * (size_t)height > IMG_MAX_PIXELS) {
        gif_fail(err, "the screen size is out of range");
        return NULL;
    }
    int packed = gb_u8(&b);
    int bg = gb_u8(&b);
    if (gb_u8(&b) < 0) {
        gif_fail(err, "the file ends inside its screen descriptor");
        return NULL;
    }
    unsigned char palette[256][3];
    memset(palette, 0, sizeof palette);
    int palette_len = 0;
    if (packed & 0x80) {
        int n = 1 << ((packed & 0x07) + 1);
        if (b.pos + (size_t)n * 3 > b.len) {
            gif_fail(err, "the global colour table runs past the end of the file");
            return NULL;
        }
        for (int i = 0; i < n; i++) {
            palette[i][0] = data[b.pos + (size_t)i * 3 + 0];
            palette[i][1] = data[b.pos + (size_t)i * 3 + 1];
            palette[i][2] = data[b.pos + (size_t)i * 3 + 2];
        }
        b.pos += (size_t)n * 3;
        palette_len = n;
    }

    int transparent = -1;
    while (b.pos < b.len) {
        int block = gb_u8(&b);
        if (block < 0 || block == 0x3B) break;
        if (block == 0x21) {
            int label = gb_u8(&b);
            if (label < 0) break;
            if (label == 0xF9) {
                int size = gb_u8(&b);
                if (size != 4) {
                    gif_fail(err, "the graphic control extension is malformed");
                    return NULL;
                }
                int flags = gb_u8(&b);
                (void)gb_u16(&b); // delay
                int index = gb_u8(&b);
                if (gb_u8(&b) < 0) break; // block terminator
                transparent = (flags & 1) ? index : -1;
            } else {
                for (;;) {
                    int n = gb_u8(&b);
                    if (n <= 0) break;
                    if (b.pos + (size_t)n > b.len) {
                        gif_fail(err, "an extension runs past the end of the file");
                        return NULL;
                    }
                    b.pos += (size_t)n;
                }
            }
            continue;
        }
        if (block != 0x2C) {
            gif_fail(err, "an unknown block type appears in the stream");
            return NULL;
        }
        int left = gb_u16(&b), top = gb_u16(&b);
        int iw = gb_u16(&b), ih = gb_u16(&b);
        int iflags = gb_u8(&b);
        if (iw <= 0 || ih <= 0 || left < 0 || top < 0 ||
            (size_t)iw * (size_t)ih > IMG_MAX_PIXELS) {
            gif_fail(err, "the frame's dimensions are out of range");
            return NULL;
        }
        unsigned char local[256][3];
        int local_len = 0;
        if (iflags & 0x80) {
            int n = 1 << ((iflags & 0x07) + 1);
            if (b.pos + (size_t)n * 3 > b.len) {
                gif_fail(err, "the local colour table runs past the end of the file");
                return NULL;
            }
            for (int i = 0; i < n; i++) {
                local[i][0] = data[b.pos + (size_t)i * 3 + 0];
                local[i][1] = data[b.pos + (size_t)i * 3 + 1];
                local[i][2] = data[b.pos + (size_t)i * 3 + 2];
            }
            b.pos += (size_t)n * 3;
            local_len = n;
        }
        int min_code_size = gb_u8(&b);
        if (min_code_size < 0) break;
        size_t npix = (size_t)iw * (size_t)ih;
        unsigned char *indices = (unsigned char *)malloc(npix);
        if (!indices) {
            gif_fail(err, "out of memory for the frame");
            return NULL;
        }
        if (!gif_lzw_decode(&b, indices, npix, min_code_size, err)) {
            free(indices);
            return NULL;
        }
        Image *im = img_new(width, height);
        if (!im) {
            free(indices);
            gif_fail(err, "out of memory for the image");
            return NULL;
        }
        const unsigned char (*pal)[3] = local_len ? local : palette;
        int pal_n = local_len ? local_len : palette_len;
        // The frame covers part of the screen; the background colour fills the
        // rest when the file has one.
        int bgi = (palette_len && bg < palette_len) ? bg : -1;
        for (size_t i = 0; i < (size_t)width * (size_t)height; i++) {
            unsigned char *px = im->px + i * 4;
            px[0] = px[1] = px[2] = 0;
            px[3] = 0;
            if (bgi >= 0) {
                px[0] = palette[bgi][0];
                px[1] = palette[bgi][1];
                px[2] = palette[bgi][2];
                px[3] = 255;
            }
        }
        bool interlaced = (iflags & 0x40) != 0;
        static const int ROW_START[4] = {0, 4, 2, 1};
        static const int ROW_STEP[4] = {8, 8, 4, 2};
        size_t src = 0;
        int passes = interlaced ? 4 : 1;
        for (int pass = 0; pass < passes; pass++) {
            int start = interlaced ? ROW_START[pass] : 0;
            int step = interlaced ? ROW_STEP[pass] : 1;
            for (int row = start; row < ih; row += step) {
                int ty = top + row;
                if (ty >= height) {
                    src += (size_t)iw;
                    continue;
                }
                for (int x = 0; x < iw; x++) {
                    unsigned idx = indices[src++];
                    int tx = left + x;
                    if (tx >= width || (int)idx == transparent) continue;
                    if ((int)idx >= pal_n) idx = 0;
                    unsigned char *px = im->px + ((size_t)ty * (size_t)width + (size_t)tx) * 4;
                    px[0] = pal[idx][0];
                    px[1] = pal[idx][1];
                    px[2] = pal[idx][2];
                    px[3] = 255;
                }
            }
        }
        free(indices);
        return im; // the first frame is the still image
    }
    gif_fail(err, "the file carries no image");
    return NULL;
}

// ---- encoding -----------------------------------------------------------

typedef struct {
    unsigned char *data;
    size_t len, cap;
    bool oom;
} GBuf;

static void gbuf_byte(GBuf *b, unsigned char v) {
    if (b->oom) return;
    if (b->len == b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 4096;
        unsigned char *grown = (unsigned char *)realloc(b->data, cap);
        if (!grown) {
            b->oom = true;
            return;
        }
        b->data = grown;
        b->cap = cap;
    }
    b->data[b->len++] = v;
}

static void gbuf_u16(GBuf *b, unsigned v) {
    gbuf_byte(b, (unsigned char)(v & 0xFF));
    gbuf_byte(b, (unsigned char)((v >> 8) & 0xFF));
}

// A colour box over the 15-bit histogram: its extent and the sums its centroid
// is formed from.
typedef struct {
    int rmin, rmax, gmin, gmax, bmin, bmax;
    int count;
    unsigned long long sr, sg, sb;
} GBox;

static void gbox_measure(GBox *box, const int *hist) {
    int count = 0;
    unsigned long long sr = 0, sg = 0, sb = 0;
    int rmin = 255, rmax = 0, gmin = 255, gmax = 0, bmin = 255, bmax = 0;
    for (int r = box->rmin; r <= box->rmax; r++) {
        for (int g = box->gmin; g <= box->gmax; g++) {
            for (int b = box->bmin; b <= box->bmax; b++) {
                int c = hist[(r << 10) | (g << 5) | b];
                if (!c) continue;
                count += c;
                sr += (unsigned long long)r * (unsigned)c;
                sg += (unsigned long long)g * (unsigned)c;
                sb += (unsigned long long)b * (unsigned)c;
                if (r < rmin) rmin = r;
                if (r > rmax) rmax = r;
                if (g < gmin) gmin = g;
                if (g > gmax) gmax = g;
                if (b < bmin) bmin = b;
                if (b > bmax) bmax = b;
            }
        }
    }
    box->count = count;
    box->sr = sr;
    box->sg = sg;
    box->sb = sb;
    if (count) {
        box->rmin = rmin;
        box->rmax = rmax;
        box->gmin = gmin;
        box->gmax = gmax;
        box->bmin = bmin;
        box->bmax = bmax;
    }
}

static int gbox_axis_count(const GBox *box, const int *hist, int axis, int value) {
    int total = 0;
    for (int r = box->rmin; r <= box->rmax; r++) {
        for (int g = box->gmin; g <= box->gmax; g++) {
            for (int b = box->bmin; b <= box->bmax; b++) {
                int on_axis = axis == 0 ? r : axis == 1 ? g : b;
                if (on_axis == value) total += hist[(r << 10) | (g << 5) | b];
            }
        }
    }
    return total;
}

unsigned char *img_gif_encode(const Image *im, size_t *out_len, ImgErr *err) {
    if (!im || im->w <= 0 || im->h <= 0) {
        gif_fail(err, "there is no image to encode");
        return NULL;
    }
    if (im->w > 65535 || im->h > 65535) {
        gif_fail(err, "a GIF cannot hold an image this wide or tall");
        return NULL;
    }
    int *hist = (int *)calloc(32768, sizeof(int));
    if (!hist) {
        gif_fail(err, "out of memory for the colour histogram");
        return NULL;
    }
    size_t npix = (size_t)im->w * (size_t)im->h;
    bool has_alpha = false;
    for (size_t i = 0; i < npix; i++) {
        if (im->px[i * 4 + 3] < 128) {
            has_alpha = true;
            continue;
        }
        int r = im->px[i * 4 + 0] >> 3;
        int g = im->px[i * 4 + 1] >> 3;
        int b = im->px[i * 4 + 2] >> 3;
        hist[(r << 10) | (g << 5) | b]++;
    }

    GBox boxes[256];
    int nboxes = 1;
    boxes[0].rmin = boxes[0].gmin = boxes[0].bmin = 0;
    boxes[0].rmax = boxes[0].gmax = boxes[0].bmax = 31;
    gbox_measure(&boxes[0], hist);
    int want = has_alpha ? 255 : 256;

    while (nboxes < want) {
        int pick = -1, best = 0;
        for (int i = 0; i < nboxes; i++) {
            if (boxes[i].count < 2) continue;
            int dr = boxes[i].rmax - boxes[i].rmin;
            int dg = boxes[i].gmax - boxes[i].gmin;
            int db = boxes[i].bmax - boxes[i].bmin;
            int ext = dr > dg ? (dr > db ? dr : db) : (dg > db ? dg : db);
            if (ext > best) {
                best = ext;
                pick = i;
            }
        }
        if (pick < 0) break;
        GBox box = boxes[pick];
        int dr = box.rmax - box.rmin, dg = box.gmax - box.gmin, db = box.bmax - box.bmin;
        int axis = dr >= dg && dr >= db ? 0 : (dg >= db ? 1 : 2);
        int lo = axis == 0 ? box.rmin : axis == 1 ? box.gmin : box.bmin;
        int hi = axis == 0 ? box.rmax : axis == 1 ? box.gmax : box.bmax;
        int total = box.count;
        int acc = 0, cut = lo;
        for (int v = lo; v < hi; v++) {
            acc += gbox_axis_count(&box, hist, axis, v);
            if (acc * 2 >= total) {
                cut = v;
                break;
            }
        }
        GBox left = box, right = box;
        if (axis == 0) {
            left.rmax = cut;
            right.rmin = cut + 1;
        } else if (axis == 1) {
            left.gmax = cut;
            right.gmin = cut + 1;
        } else {
            left.bmax = cut;
            right.bmin = cut + 1;
        }
        gbox_measure(&left, hist);
        gbox_measure(&right, hist);
        if (left.count == 0 || right.count == 0) {
            // This box cannot be cut any further; make it ineligible rather
            // than looping on it.
            boxes[pick].count = 0;
            continue;
        }
        boxes[pick] = left;
        boxes[nboxes++] = right;
    }

    unsigned char pal[256][3];
    int pal_n = nboxes;
    for (int i = 0; i < nboxes; i++) {
        unsigned long long n = (unsigned long long)boxes[i].count;
        if (!n) {
            pal[i][0] = pal[i][1] = pal[i][2] = 0;
            continue;
        }
        pal[i][0] = (unsigned char)((boxes[i].sr / n) * 255 / 31);
        pal[i][1] = (unsigned char)((boxes[i].sg / n) * 255 / 31);
        pal[i][2] = (unsigned char)((boxes[i].sb / n) * 255 / 31);
    }
    int transparent_index = -1;
    if (has_alpha) {
        transparent_index = pal_n++;
        pal[transparent_index][0] = pal[transparent_index][1] = pal[transparent_index][2] = 0;
    }

    unsigned char *indices = (unsigned char *)malloc(npix ? npix : 1);
    if (!indices) {
        free(hist);
        gif_fail(err, "out of memory for the index map");
        return NULL;
    }
    for (size_t i = 0; i < npix; i++) {
        if (transparent_index >= 0 && im->px[i * 4 + 3] < 128) {
            indices[i] = (unsigned char)transparent_index;
            continue;
        }
        int r = im->px[i * 4 + 0] >> 3;
        int g = im->px[i * 4 + 1] >> 3;
        int b = im->px[i * 4 + 2] >> 3;
        int best = 0, bestd = 1 << 30;
        for (int k = 0; k < pal_n; k++) {
            int pr = pal[k][0] >> 3, pg = pal[k][1] >> 3, pb = pal[k][2] >> 3;
            int d = (r - pr) * (r - pr) + (g - pg) * (g - pg) + (b - pb) * (b - pb);
            if (d < bestd) {
                bestd = d;
                best = k;
                if (!d) break;
            }
        }
        indices[i] = (unsigned char)best;
    }
    free(hist);

    int bits = 1;
    while ((1 << bits) < pal_n) bits++;
    if (bits > 8) bits = 8;
    int pal_size = 1 << bits;

    GBuf out;
    memset(&out, 0, sizeof out);
    gbuf_byte(&out, 'G');
    gbuf_byte(&out, 'I');
    gbuf_byte(&out, 'F');
    gbuf_byte(&out, '8');
    gbuf_byte(&out, '9');
    gbuf_byte(&out, 'a');
    gbuf_u16(&out, (unsigned)im->w);
    gbuf_u16(&out, (unsigned)im->h);
    gbuf_byte(&out, (unsigned char)(0x80 | (7 << 4) | (bits - 1)));
    gbuf_byte(&out, 0);
    gbuf_byte(&out, 0);
    for (int i = 0; i < pal_size; i++) {
        gbuf_byte(&out, i < pal_n ? pal[i][0] : 0);
        gbuf_byte(&out, i < pal_n ? pal[i][1] : 0);
        gbuf_byte(&out, i < pal_n ? pal[i][2] : 0);
    }
    if (transparent_index >= 0) {
        gbuf_byte(&out, 0x21);
        gbuf_byte(&out, 0xF9);
        gbuf_byte(&out, 4);
        gbuf_byte(&out, 1);
        gbuf_u16(&out, 0);
        gbuf_byte(&out, (unsigned char)transparent_index);
        gbuf_byte(&out, 0);
    }
    gbuf_byte(&out, 0x2C);
    gbuf_u16(&out, 0);
    gbuf_u16(&out, 0);
    gbuf_u16(&out, (unsigned)im->w);
    gbuf_u16(&out, (unsigned)im->h);
    gbuf_byte(&out, 0);
    int min_code_size = bits < 2 ? 2 : bits;
    gbuf_byte(&out, (unsigned char)min_code_size);

    int clear = 1 << min_code_size;
    int eoi = clear + 1;
    int code_size = min_code_size + 1;
    int next = eoi + 1;
    // The dictionary is keyed by (prefix code, byte); a per-prefix open array of
    // 256 slots is exact and costs 2 MB.
    int16_t *child = (int16_t *)malloc((size_t)GIF_MAX_CODES * 256 * sizeof(int16_t));
    if (!child) {
        free(indices);
        free(out.data);
        gif_fail(err, "out of memory for the LZW table");
        return NULL;
    }
    memset(child, 0xFF, (size_t)GIF_MAX_CODES * 256 * sizeof(int16_t));

    unsigned char sub[255];
    int sub_len = 0;
    uint32_t bitbuf = 0;
    int bitcnt = 0;

#define GIF_PUT(code)                                                         \
    do {                                                                      \
        bitbuf |= (uint32_t)(code) << bitcnt;                                 \
        bitcnt += code_size;                                                  \
        while (bitcnt >= 8) {                                                 \
            sub[sub_len++] = (unsigned char)(bitbuf & 0xFF);                  \
            bitbuf >>= 8;                                                     \
            bitcnt -= 8;                                                      \
            if (sub_len == 255) {                                             \
                gbuf_byte(&out, 255);                                         \
                for (int k = 0; k < 255; k++) gbuf_byte(&out, sub[k]);        \
                sub_len = 0;                                                  \
            }                                                                 \
        }                                                                     \
    } while (0)

    GIF_PUT(clear);
    int prev = -1;
    for (size_t i = 0; i < npix; i++) {
        int c = indices[i];
        if (prev < 0) {
            prev = c;
            continue;
        }
        int16_t *slot = &child[(size_t)prev * 256 + (size_t)c];
        if (*slot >= 0) {
            prev = *slot;
            continue;
        }
        GIF_PUT(prev);
        if (next < GIF_MAX_CODES) {
            *slot = (int16_t)next++;
            if (next == (1 << code_size) && code_size < 12) code_size++;
        } else {
            GIF_PUT(clear);
            memset(child, 0xFF, (size_t)GIF_MAX_CODES * 256 * sizeof(int16_t));
            next = eoi + 1;
            code_size = min_code_size + 1;
        }
        prev = c;
    }
    if (prev >= 0) GIF_PUT(prev);
    GIF_PUT(eoi);
    if (bitcnt > 0) {
        sub[sub_len++] = (unsigned char)(bitbuf & 0xFF);
        bitbuf = 0;
        bitcnt = 0;
        if (sub_len == 255) {
            gbuf_byte(&out, 255);
            for (int k = 0; k < 255; k++) gbuf_byte(&out, sub[k]);
            sub_len = 0;
        }
    }
    if (sub_len) {
        gbuf_byte(&out, (unsigned char)sub_len);
        for (int k = 0; k < sub_len; k++) gbuf_byte(&out, sub[k]);
    }
    gbuf_byte(&out, 0);
    gbuf_byte(&out, 0x3B);
#undef GIF_PUT

    free(child);
    free(indices);
    if (out.oom) {
        free(out.data);
        gif_fail(err, "out of memory for the encoded GIF");
        return NULL;
    }
    *out_len = out.len;
    return out.data;
}
