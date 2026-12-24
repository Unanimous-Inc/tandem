// Tandem runtime: PNG (ISO/IEC 15948) decoding and encoding.
//
// The decoder covers the whole of the format a file in the wild uses: colour
// types 0 (grey), 2 (RGB), 3 (palette), 4 (grey+alpha) and 6 (RGBA); bit depths
// 1, 2, 4, 8 and 16; transparency through tRNS in each of the three ways it is
// spelled; and Adam7 interlacing. Every chunk's CRC is verified, so a truncated
// or corrupt body fails with the chunk that failed instead of producing a
// half-image.
//
// The encoder writes 8-bit RGB or RGBA -- RGBA only when the pixels actually
// carry transparency -- with a per-row filter chosen by the minimum-sum-of-
// absolute-differences heuristic from the specification, and compresses the
// result through this tree's own zlib (runtime/gzip.c), so the language still
// links nothing for image work.
//
// The 16-bit case is reduced to 8 bits by taking the high byte, which is what
// every consumer of this format does with an 8-bit pipeline, and is stated here
// rather than silently done.

#include "tandem.h"
#include "img.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const unsigned char PNG_SIG[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};

static uint32_t be32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void put_be32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static void png_fail(ImgErr *err, const char *what) {
    snprintf(err->msg, sizeof err->msg, "png: %s", what);
}

// ---- decoding -----------------------------------------------------------

static bool tag_is(const unsigned char *p, const char *t) { return memcmp(p, t, 4) == 0; }

typedef struct {
    int w, h;
    int depth;     // bits per sample: 1, 2, 4, 8, 16
    int ctype;     // 0, 2, 3, 4, 6
    int interlace; // 0 or 1
    int channels;
    unsigned char palette[256][4];
    int palette_len;
    bool has_trns;
    unsigned trns_gray;
    unsigned trns_r, trns_g, trns_b;
    unsigned char *idat;
    size_t idat_len, idat_cap;
} PngInfo;

static bool png_push_idat(PngInfo *p, const unsigned char *src, size_t n) {
    if (p->idat_len + n > p->idat_cap) {
        size_t cap = p->idat_cap ? p->idat_cap : 8192;
        while (cap < p->idat_len + n) cap *= 2;
        unsigned char *grown = (unsigned char *)realloc(p->idat, cap);
        if (!grown) return false;
        p->idat = grown;
        p->idat_cap = cap;
    }
    memcpy(p->idat + p->idat_len, src, n);
    p->idat_len += n;
    return true;
}

static bool png_parse_ihdr(PngInfo *p, const unsigned char *d, size_t n, ImgErr *err) {
    if (n != 13) {
        png_fail(err, "IHDR is not 13 bytes");
        return false;
    }
    uint32_t w = be32(d), h = be32(d + 4);
    p->depth = d[8];
    p->ctype = d[9];
    p->interlace = d[12];
    if (w == 0 || h == 0 || w > IMG_MAX_SIDE || h > IMG_MAX_SIDE ||
        (size_t)w * (size_t)h > IMG_MAX_PIXELS) {
        png_fail(err, "the header's dimensions are out of range");
        return false;
    }
    if (d[10] != 0) {
        png_fail(err, "unknown compression method");
        return false;
    }
    if (d[11] != 0) {
        png_fail(err, "unknown filter method");
        return false;
    }
    if (p->interlace > 1) {
        png_fail(err, "unknown interlace method");
        return false;
    }
    int channels;
    switch (p->ctype) {
        case 0: channels = 1; break;
        case 2: channels = 3; break;
        case 3: channels = 1; break;
        case 4: channels = 2; break;
        case 6: channels = 4; break;
        default:
            png_fail(err, "unknown colour type");
            return false;
    }
    bool depth_ok;
    switch (p->ctype) {
        case 0: depth_ok = p->depth == 1 || p->depth == 2 || p->depth == 4 ||
                           p->depth == 8 || p->depth == 16; break;
        case 3: depth_ok = p->depth == 1 || p->depth == 2 || p->depth == 4 ||
                           p->depth == 8; break;
        default: depth_ok = p->depth == 8 || p->depth == 16; break;
    }
    if (!depth_ok) {
        png_fail(err, "the bit depth is not one this colour type allows");
        return false;
    }
    p->channels = channels;
    p->w = (int)w;
    p->h = (int)h;
    return true;
}

static bool png_parse_plte(PngInfo *p, const unsigned char *d, size_t n, ImgErr *err) {
    if (n == 0 || n % 3 != 0 || n / 3 > 256) {
        png_fail(err, "PLTE is not a whole number of RGB triples");
        return false;
    }
    p->palette_len = (int)(n / 3);
    if (p->ctype == 3 && p->palette_len > (1 << p->depth)) {
        png_fail(err, "PLTE holds more entries than the bit depth can index");
        return false;
    }
    for (int i = 0; i < p->palette_len; i++) {
        p->palette[i][0] = d[i * 3 + 0];
        p->palette[i][1] = d[i * 3 + 1];
        p->palette[i][2] = d[i * 3 + 2];
        p->palette[i][3] = 255;
    }
    return true;
}

static bool png_parse_trns(PngInfo *p, const unsigned char *d, size_t n, ImgErr *err) {
    p->has_trns = true;
    if (p->ctype == 0) {
        if (n != 2) {
            png_fail(err, "tRNS for a grey image is not 2 bytes");
            return false;
        }
        p->trns_gray = ((unsigned)d[0] << 8) | d[1];
    } else if (p->ctype == 2) {
        if (n != 6) {
            png_fail(err, "tRNS for an RGB image is not 6 bytes");
            return false;
        }
        p->trns_r = ((unsigned)d[0] << 8) | d[1];
        p->trns_g = ((unsigned)d[2] << 8) | d[3];
        p->trns_b = ((unsigned)d[4] << 8) | d[5];
    } else if (p->ctype == 3) {
        if (p->palette_len == 0) {
            png_fail(err, "tRNS appears before PLTE");
            return false;
        }
        for (size_t i = 0; i < n && (int)i < p->palette_len; i++) p->palette[i][3] = d[i];
    } else {
        png_fail(err, "tRNS is not allowed for this colour type");
        return false;
    }
    return true;
}

// One filtered scanline, unfiltered in place. `bpp` is the filter unit: the
// bytes between a sample and the sample above it in the previous means of
// prediction, which for sub-byte depths is one byte.
static bool png_unfilter(unsigned char *row, const unsigned char *prev, int filter,
                         size_t rowbytes, size_t bpp) {
    switch (filter) {
        case 0:
            break;
        case 1: // Sub
            for (size_t i = bpp; i < rowbytes; i++) row[i] = (unsigned char)(row[i] + row[i - bpp]);
            break;
        case 2: // Up
            if (prev)
                for (size_t i = 0; i < rowbytes; i++) row[i] = (unsigned char)(row[i] + prev[i]);
            break;
        case 3: // Average
            for (size_t i = 0; i < rowbytes; i++) {
                unsigned a = i >= bpp ? row[i - bpp] : 0;
                unsigned b = prev ? prev[i] : 0;
                row[i] = (unsigned char)(row[i] + ((a + b) >> 1));
            }
            break;
        case 4: { // Paeth
            for (size_t i = 0; i < rowbytes; i++) {
                int a = i >= bpp ? row[i - bpp] : 0;
                int b = prev ? prev[i] : 0;
                int c = (prev && i >= bpp) ? prev[i - bpp] : 0;
                int pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c);
                int pred = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
                row[i] = (unsigned char)(row[i] + pred);
            }
            break;
        }
        default:
            return false;
    }
    return true;
}

static unsigned sample_at(const unsigned char *row, int index, int depth) {
    switch (depth) {
        case 8: return row[index];
        case 16: return ((unsigned)row[index * 2] << 8) | row[index * 2 + 1];
        case 4: {
            unsigned byte = row[index >> 1];
            return (index & 1) ? (byte & 0x0f) : (byte >> 4);
        }
        case 2: {
            unsigned byte = row[index >> 2];
            return (byte >> (6 - 2 * (index & 3))) & 0x03;
        }
        default: { // 1
            unsigned byte = row[index >> 3];
            return (byte >> (7 - (index & 7))) & 0x01;
        }
    }
}

static unsigned char expand_sample(unsigned v, int depth) {
    switch (depth) {
        case 1: return (unsigned char)(v * 255);
        case 2: return (unsigned char)(v * 85);
        case 4: return (unsigned char)(v * 17);
        case 8: return (unsigned char)v;
        default: return (unsigned char)(v >> 8); // 16: the high byte
    }
}

// Converts one unfiltered scanline of `width` pixels into RGBA.
static void png_row_to_rgba(const PngInfo *p, const unsigned char *row, int width,
                            unsigned char *out) {
    for (int x = 0; x < width; x++) {
        unsigned char *px = out + (size_t)x * 4;
        switch (p->ctype) {
            case 0: {
                unsigned v = sample_at(row, x, p->depth);
                unsigned char g = expand_sample(v, p->depth);
                px[0] = px[1] = px[2] = g;
                px[3] = (p->has_trns && v == p->trns_gray) ? 0 : 255;
                break;
            }
            case 2: {
                unsigned r = sample_at(row, x * 3 + 0, p->depth);
                unsigned g = sample_at(row, x * 3 + 1, p->depth);
                unsigned b = sample_at(row, x * 3 + 2, p->depth);
                px[0] = expand_sample(r, p->depth);
                px[1] = expand_sample(g, p->depth);
                px[2] = expand_sample(b, p->depth);
                px[3] = (p->has_trns && r == p->trns_r && g == p->trns_g && b == p->trns_b)
                            ? 0 : 255;
                break;
            }
            case 3: {
                unsigned idx = sample_at(row, x, p->depth);
                if ((int)idx >= p->palette_len) idx = 0;
                px[0] = p->palette[idx][0];
                px[1] = p->palette[idx][1];
                px[2] = p->palette[idx][2];
                px[3] = p->palette[idx][3];
                break;
            }
            case 4: {
                unsigned g = sample_at(row, x * 2 + 0, p->depth);
                unsigned a = sample_at(row, x * 2 + 1, p->depth);
                px[0] = px[1] = px[2] = expand_sample(g, p->depth);
                px[3] = expand_sample(a, p->depth);
                break;
            }
            default: {
                unsigned r = sample_at(row, x * 4 + 0, p->depth);
                unsigned g = sample_at(row, x * 4 + 1, p->depth);
                unsigned b = sample_at(row, x * 4 + 2, p->depth);
                unsigned a = sample_at(row, x * 4 + 3, p->depth);
                px[0] = expand_sample(r, p->depth);
                px[1] = expand_sample(g, p->depth);
                px[2] = expand_sample(b, p->depth);
                px[3] = expand_sample(a, p->depth);
                break;
            }
        }
    }
}

static size_t png_row_bytes(int width, int depth, int channels) {
    return ((size_t)width * (size_t)channels * (size_t)depth + 7) / 8;
}

// Pass origins and steps for Adam7; pass 7 is the whole image.
static const int ADAM7_X0[7] = {0, 4, 0, 2, 0, 1, 0};
static const int ADAM7_Y0[7] = {0, 0, 4, 0, 2, 0, 1};
static const int ADAM7_DX[7] = {8, 8, 4, 4, 2, 2, 1};
static const int ADAM7_DY[7] = {8, 8, 8, 4, 4, 2, 2};

Image *img_png_decode(const unsigned char *data, size_t len, ImgErr *err) {
    if (len < 8 || memcmp(data, PNG_SIG, 8) != 0) {
        png_fail(err, "not a PNG file");
        return NULL;
    }
    PngInfo p;
    memset(&p, 0, sizeof p);
    bool have_header = false, have_end = false;
    size_t pos = 8;
    while (pos + 8 <= len) {
        size_t start = pos;
        uint32_t clen = be32(data + start);
        const unsigned char *type = data + start + 4;
        if (start + 12 + (size_t)clen > len) {
            png_fail(err, "a chunk runs past the end of the file");
            free(p.idat);
            return NULL;
        }
        const unsigned char *cdata = data + start + 8;
        uint32_t stored_crc = be32(cdata + clen);
        uint32_t crc = tandem_crc32_run(0, type, 4 + (size_t)clen);
        if (crc != stored_crc) {
            char msg[96];
            snprintf(msg, sizeof msg, "chunk '%.4s' fails its CRC", (const char *)type);
            png_fail(err, msg);
            free(p.idat);
            return NULL;
        }
        if (tag_is(type, "IHDR")) {
            if (!png_parse_ihdr(&p, cdata, clen, err)) {
                free(p.idat);
                return NULL;
            }
            have_header = true;
        } else if (tag_is(type, "PLTE")) {
            if (!png_parse_plte(&p, cdata, clen, err)) {
                free(p.idat);
                return NULL;
            }
        } else if (tag_is(type, "tRNS")) {
            if (!png_parse_trns(&p, cdata, clen, err)) {
                free(p.idat);
                return NULL;
            }
        } else if (tag_is(type, "IDAT")) {
            if (!have_header) {
                png_fail(err, "IDAT appears before IHDR");
                free(p.idat);
                return NULL;
            }
            if (!png_push_idat(&p, cdata, clen)) {
                png_fail(err, "out of memory collecting IDAT");
                free(p.idat);
                return NULL;
            }
        } else if (tag_is(type, "IEND")) {
            have_end = true;
            break;
        } else if (!(type[0] & 0x20)) {
            // An unknown critical chunk is a refusal by the specification: the
            // decoder cannot know what the file means without it.
            char msg[96];
            snprintf(msg, sizeof msg, "unknown critical chunk '%.4s'", (const char *)type);
            png_fail(err, msg);
            free(p.idat);
            return NULL;
        }
        pos = start + 12 + clen;
    }
    if (!have_header || !have_end) {
        png_fail(err, have_header ? "the file ends before IEND" : "the file has no IHDR");
        free(p.idat);
        return NULL;
    }
    if (p.idat_len == 0) {
        png_fail(err, "the file has no image data");
        free(p.idat);
        return NULL;
    }
    if (p.ctype == 3 && p.palette_len == 0) {
        png_fail(err, "a palette image has no PLTE");
        free(p.idat);
        return NULL;
    }

    unsigned char *raw = NULL;
    size_t raw_len = 0;
    if (!tandem_zlib_inflate(p.idat, p.idat_len, &raw, &raw_len)) {
        png_fail(err, "the image data does not inflate");
        free(p.idat);
        return NULL;
    }
    free(p.idat);

    Image *im = img_new(p.w, p.h);
    if (!im) {
        png_fail(err, "out of memory for the image");
        free(raw);
        return NULL;
    }
    size_t bpp = (size_t)((p.channels * p.depth + 7) / 8);
    if (bpp == 0) bpp = 1;

    size_t offset = 0;
    int passes = p.interlace ? 7 : 1;
    for (int pass = 0; pass < passes; pass++) {
        int x0 = p.interlace ? ADAM7_X0[pass] : 0;
        int y0 = p.interlace ? ADAM7_Y0[pass] : 0;
        int dx = p.interlace ? ADAM7_DX[pass] : 1;
        int dy = p.interlace ? ADAM7_DY[pass] : 1;
        int pw = (p.w - x0 + dx - 1) / dx;
        int ph = (p.h - y0 + dy - 1) / dy;
        if (pw <= 0 || ph <= 0) continue;
        size_t rowbytes = png_row_bytes(pw, p.depth, p.channels);
        if (rowbytes == 0) continue;
        // The unfiltered previous row is kept in its own buffer: the scanline
        // being unfiltered is worked on in place, so a pointer to it is not a
        // pointer to the row above by the time the next row reads it.
        unsigned char *prev = NULL;
        unsigned char *row = (unsigned char *)malloc(rowbytes);
        unsigned char *prevrow = (unsigned char *)malloc(rowbytes);
        if (!row || !prevrow) {
            png_fail(err, "out of memory for a scanline");
            free(row);
            free(prevrow);
            img_free(im);
            free(raw);
            return NULL;
        }
        for (int y = 0; y < ph; y++) {
            if (offset + 1 + rowbytes > raw_len) {
                png_fail(err, "the image data ends mid-scanline");
                free(row);
                free(prevrow);
                img_free(im);
                free(raw);
                return NULL;
            }
            int filter = raw[offset++];
            memcpy(row, raw + offset, rowbytes);
            offset += rowbytes;
            if (!png_unfilter(row, prev, filter, rowbytes, bpp)) {
                char msg[64];
                snprintf(msg, sizeof msg, "scanline filter %d is not a PNG filter", filter);
                png_fail(err, msg);
                free(row);
                free(prevrow);
                img_free(im);
                free(raw);
                return NULL;
            }
            int ty = y0 + y * dy;
            if (ty < p.h) {
                if (!p.interlace) {
                    png_row_to_rgba(&p, row, pw, im->px + (size_t)ty * (size_t)p.w * 4);
                } else {
                    unsigned char *tmp = (unsigned char *)malloc((size_t)pw * 4);
                    if (!tmp) {
                        png_fail(err, "out of memory for a scanline");
                        free(row);
                        free(prevrow);
                        img_free(im);
                        free(raw);
                        return NULL;
                    }
                    png_row_to_rgba(&p, row, pw, tmp);
                    for (int x = 0; x < pw; x++) {
                        int tx = x0 + x * dx;
                        if (tx >= p.w) continue;
                        memcpy(im->px + ((size_t)ty * (size_t)p.w + (size_t)tx) * 4,
                               tmp + (size_t)x * 4, 4);
                    }
                    free(tmp);
                }
            }
            memcpy(prevrow, row, rowbytes);
            prev = prevrow;
        }
        free(row);
        free(prevrow);
    }
    free(raw);
    return im;
}

// ---- encoding -----------------------------------------------------------

typedef struct {
    unsigned char *data;
    size_t len, cap;
    bool oom;
} Buf;

static void buf_bytes(Buf *b, const void *src, size_t n) {
    if (b->oom) return;
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap : 1024;
        while (cap < b->len + n) cap *= 2;
        unsigned char *grown = (unsigned char *)realloc(b->data, cap);
        if (!grown) {
            b->oom = true;
            return;
        }
        b->data = grown;
        b->cap = cap;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void buf_be32(Buf *b, uint32_t v) {
    unsigned char tmp[4];
    put_be32(tmp, v);
    buf_bytes(b, tmp, 4);
}

static void png_chunk(Buf *out, const char *type, const unsigned char *data, size_t len) {
    buf_be32(out, (uint32_t)len);
    unsigned char head[4];
    memcpy(head, type, 4);
    buf_bytes(out, head, 4);
    if (len) buf_bytes(out, data, len);
    uint32_t crc = tandem_crc32_run(0, head, 4);
    crc = tandem_crc32_run(crc, data, len);
    buf_be32(out, crc);
}

static unsigned paeth_predict(unsigned a, unsigned b, unsigned c) {
    int pa = abs((int)b - (int)c), pb = abs((int)a - (int)c);
    int pc = abs((int)a + (int)b - 2 * (int)c);
    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

// The specification's heuristic: the filter whose output has the smallest sum
// of absolute signed values compresses best, because it is closest to zero.
static size_t filter_score(const unsigned char *row, size_t n) {
    size_t sum = 0;
    for (size_t i = 0; i < n; i++) {
        int v = (int)(signed char)row[i];
        sum += (size_t)(v < 0 ? -v : v);
    }
    return sum;
}

unsigned char *img_png_encode(const Image *im, int level, size_t *out_len, ImgErr *err) {
    if (!im || im->w <= 0 || im->h <= 0) {
        png_fail(err, "there is no image to encode");
        return NULL;
    }
    if (level < 0) level = 0;
    if (level > 9) level = 9;

    bool alpha = false;
    size_t npix = (size_t)im->w * (size_t)im->h;
    for (size_t i = 0; i < npix; i++) {
        if (im->px[i * 4 + 3] != 255) {
            alpha = true;
            break;
        }
    }
    int channels = alpha ? 4 : 3;
    size_t rowbytes = (size_t)im->w * (size_t)channels;

    // Filtered scanlines, each with its leading filter type byte.
    size_t raw_len = (rowbytes + 1) * (size_t)im->h;
    unsigned char *raw = (unsigned char *)malloc(raw_len);
    unsigned char *cand = (unsigned char *)malloc(rowbytes * 5);
    if (!raw || !cand) {
        free(raw);
        free(cand);
        png_fail(err, "out of memory for the scanline buffer");
        return NULL;
    }
    unsigned char *prevrow = (unsigned char *)calloc(rowbytes ? rowbytes : 1, 1);
    if (!prevrow) {
        free(raw);
        free(cand);
        png_fail(err, "out of memory for the scanline buffer");
        return NULL;
    }
    const unsigned char *prev = NULL;
    size_t at = 0;
    for (int y = 0; y < im->h; y++) {
        unsigned char *cur = cand;         // filter 0 accumulates into cand[0..rowbytes)
        unsigned char *sub = cand + rowbytes;
        unsigned char *up = sub + rowbytes;
        unsigned char *avg = up + rowbytes;
        unsigned char *pth = avg + rowbytes;
        const unsigned char *src = im->px + (size_t)y * (size_t)im->w * 4;
        for (int x = 0; x < im->w; x++) {
            cur[x * channels + 0] = src[x * 4 + 0];
            cur[x * channels + 1] = src[x * 4 + 1];
            cur[x * channels + 2] = src[x * 4 + 2];
            if (channels == 4) cur[x * channels + 3] = src[x * 4 + 3];
        }
        for (size_t i = 0; i < rowbytes; i++) {
            unsigned a = i >= (size_t)channels ? cur[i - channels] : 0;
            unsigned b = prev ? prev[i] : 0;
            unsigned c = (prev && i >= (size_t)channels) ? prev[i - channels] : 0;
            sub[i] = (unsigned char)(cur[i] - a);
            up[i] = (unsigned char)(cur[i] - b);
            avg[i] = (unsigned char)(cur[i] - ((a + b) >> 1));
            pth[i] = (unsigned char)(cur[i] - paeth_predict(a, b, c));
        }
        int best = 0;
        size_t best_score = filter_score(cur, rowbytes);
        size_t s;
        s = filter_score(sub, rowbytes);
        if (s < best_score) { best_score = s; best = 1; }
        s = filter_score(up, rowbytes);
        if (s < best_score) { best_score = s; best = 2; }
        s = filter_score(avg, rowbytes);
        if (s < best_score) { best_score = s; best = 3; }
        s = filter_score(pth, rowbytes);
        if (s < best_score) { best_score = s; best = 4; }
        raw[at++] = (unsigned char)best;
        const unsigned char *row = best == 0 ? cur : best == 1 ? sub : best == 2 ? up
                                   : best == 3 ? avg : pth;
        memcpy(raw + at, row, rowbytes);
        at += rowbytes;
        // The next row's Up, Average and Paeth predictors read this row as it
        // was before filtering, so it is carried forward here rather than
        // recomputed from the filtered copy.
        memcpy(prevrow, cur, rowbytes);
        prev = prevrow;
    }
    free(prevrow);
    free(cand);

    unsigned char *deflated = NULL;
    size_t deflated_len = 0;
    bool ok = tandem_zlib_deflate(raw, raw_len, level, &deflated, &deflated_len);
    free(raw);
    if (!ok) {
        free(deflated);
        png_fail(err, "the image data could not be compressed");
        return NULL;
    }

    Buf out;
    memset(&out, 0, sizeof out);
    buf_bytes(&out, PNG_SIG, 8);
    unsigned char ihdr[13];
    put_be32(ihdr, (uint32_t)im->w);
    put_be32(ihdr + 4, (uint32_t)im->h);
    ihdr[8] = 8;
    ihdr[9] = (unsigned char)(alpha ? 6 : 2);
    ihdr[10] = 0;
    ihdr[11] = 0;
    ihdr[12] = 0;
    png_chunk(&out, "IHDR", ihdr, sizeof ihdr);
    png_chunk(&out, "IDAT", deflated, deflated_len);
    png_chunk(&out, "IEND", NULL, 0);
    free(deflated);
    if (out.oom) {
        free(out.data);
        png_fail(err, "out of memory for the encoded PNG");
        return NULL;
    }
    *out_len = out.len;
    return out.data;
}
