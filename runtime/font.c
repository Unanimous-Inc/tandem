// Tandem runtime: TrueType and OpenType parsing for canvas text.
//
// The layer answers three questions a text renderer asks: which glyph is this
// character (`cmap`, formats 0, 4, 6 and 12), how wide is it (`hmtx`, plus `kern`
// pairs), and what shape is it (`glyf` outlines for TrueType, Type 2 charstrings
// for OpenType's CFF table). Outlines come back as a flat list of segments in
// font units; canvas.c transforms, flattens and rasterises them, so this file
// holds no pixel code.
//
// Hinting is deliberately not implemented: shapes are scaled from the em box
// without snapping stems, which is what a canvas expects.
//
// System font discovery walks the platform's font directories, reads only each
// file's table directory and `name` table for its family, and caches the list.
// There is no fontconfig dependency.

#include "tandem.h"
#include "img.h"
#include "font.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <strings.h>
#include <sys/stat.h>

static uint16_t rdu16(const unsigned char *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static int16_t rds16(const unsigned char *p) { return (int16_t)rdu16(p); }
static uint32_t rdu32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static const unsigned char *find_table(const unsigned char *data, size_t len, const char *tag,
                                       size_t *out_len) {
    if (len < 12) return NULL;
    int n = rdu16(data + 4);
    if (len < 12 + (size_t)n * 16) return NULL;
    for (int i = 0; i < n; i++) {
        const unsigned char *rec = data + 12 + i * 16;
        if (memcmp(rec, tag, 4) != 0) continue;
        uint32_t off = rdu32(rec + 8);
        uint32_t tlen = rdu32(rec + 12);
        if ((size_t)off + tlen > len) return NULL;
        if (out_len) *out_len = tlen;
        return data + off;
    }
    return NULL;
}

// ---- glyph segments -----------------------------------------------------

typedef struct {
    FontSeg *segs;
    int n, cap;
    bool oom;
} SegBuf;

static void seg_push(SegBuf *b, unsigned char op, float x1, float y1, float x2, float y2,
                     float x3, float y3) {
    if (b->oom) return;
    if (b->n == b->cap) {
        int cap = b->cap ? b->cap * 2 : 64;
        FontSeg *grown = (FontSeg *)realloc(b->segs, (size_t)cap * sizeof(FontSeg));
        if (!grown) {
            b->oom = true;
            return;
        }
        b->segs = grown;
        b->cap = cap;
    }
    FontSeg *s = &b->segs[b->n++];
    s->op = op;
    s->x1 = x1; s->y1 = y1;
    s->x2 = x2; s->y2 = y2;
    s->x3 = x3; s->y3 = y3;
}

// ---- TrueType glyf ------------------------------------------------------

typedef struct {
    const unsigned char *glyf;
    const unsigned char *loca;
    size_t glyf_len, loca_len;
    int loca_format;
    int num_glyphs;
    SegBuf *out;
    int depth;
} GlyfCtx;

static void glyf_xform(float a, float b, float c, float d, float dx, float dy, int x, int y,
                       float *ox, float *oy) {
    *ox = a * (float)x + c * (float)y + dx;
    *oy = b * (float)x + d * (float)y + dy;
}

static void glyf_emit(GlyfCtx *ctx, int gid, float a, float b, float c, float d,
                      float dx, float dy) {
    if (gid < 0 || gid >= ctx->num_glyphs || ctx->depth > 8) return;
    uint32_t off0, off1;
    if (ctx->loca_format == 0) {
        if ((size_t)gid * 2 + 4 > ctx->loca_len) return;
        off0 = (uint32_t)rdu16(ctx->loca + gid * 2) * 2;
        off1 = (uint32_t)rdu16(ctx->loca + gid * 2 + 2) * 2;
    } else {
        if ((size_t)gid * 4 + 8 > ctx->loca_len) return;
        off0 = rdu32(ctx->loca + gid * 4);
        off1 = rdu32(ctx->loca + gid * 4 + 4);
    }
    if (off1 <= off0 || (size_t)off1 > ctx->glyf_len) return;
    const unsigned char *g = ctx->glyf + off0;
    size_t glen = off1 - off0;
    if (glen < 10) return;
    int ncontours = rds16(g);
    if (ncontours >= 0) {
        if (ncontours == 0) return;
        if (ncontours > 512) return;
        const unsigned char *p = g + 10;
        const unsigned char *end = g + glen;
        if (p + (size_t)ncontours * 2 + 2 > end) return;
        int ends[512];
        for (int i = 0; i < ncontours; i++) ends[i] = rdu16(p + i * 2);
        p += (size_t)ncontours * 2;
        int ninstr = rdu16(p);
        p += 2 + ninstr;
        int npts = ends[ncontours - 1] + 1;
        if (npts <= 0 || npts > 10000) return;
        if (p + (size_t)(npts + 7) / 8 > end) return;
        // Wait: the flag byte count is at most npts bytes; the check above
        // bounds the worst case without repeating it per flag.
        unsigned char flags[10000];
        int fi = 0;
        const unsigned char *fp = p;
        while (fi < npts && fp < end) {
            unsigned char f = *fp++;
            flags[fi++] = f;
            if (f & 8) {
                if (fp >= end) break;
                int rep = *fp++;
                while (rep-- > 0 && fi < npts) flags[fi++] = f;
            }
        }
        p = fp;
        int xs[10000], ys[10000];
        int v = 0;
        for (int i = 0; i < npts; i++) {
            if (flags[i] & 2) {
                if (p >= end) return;
                int dlt = *p++;
                v += (flags[i] & 16) ? dlt : -dlt;
            } else if (!(flags[i] & 16)) {
                if (p + 2 > end) return;
                v += rds16(p);
                p += 2;
            }
            xs[i] = v;
        }
        v = 0;
        for (int i = 0; i < npts; i++) {
            if (flags[i] & 4) {
                if (p >= end) return;
                int dlt = *p++;
                v += (flags[i] & 32) ? dlt : -dlt;
            } else if (!(flags[i] & 32)) {
                if (p + 2 > end) return;
                v += rds16(p);
                p += 2;
            }
            ys[i] = v;
        }
        int start = 0;
        for (int ci = 0; ci < ncontours; ci++) {
            int endpt = ends[ci];
            if (endpt >= npts) break;
            int count = endpt - start + 1;
            if (count <= 0) {
                start = endpt + 1;
                continue;
            }
            int first = start;
            float px, py;
            int idx = first;
            if (flags[first] & 1) {
                glyf_xform(a, b, c, d, dx, dy, xs[first], ys[first], &px, &py);
                seg_push(ctx->out, 0, px, py, 0, 0, 0, 0);
                idx = first + 1;
            } else {
                // Start on the implied midpoint of the first off-curve point
                // and the last point when that is on-curve, or between the two
                // off-curve ends.
                float ax, ay, bx, by;
                glyf_xform(a, b, c, d, dx, dy, xs[first], ys[first], &ax, &ay);
                if (flags[endpt] & 1) {
                    glyf_xform(a, b, c, d, dx, dy, xs[endpt], ys[endpt], &bx, &by);
                } else {
                    float lx, ly;
                    glyf_xform(a, b, c, d, dx, dy, xs[endpt], ys[endpt], &lx, &ly);
                    bx = (ax + lx) * 0.5f;
                    by = (ay + ly) * 0.5f;
                }
                seg_push(ctx->out, 0, bx, by, 0, 0, 0, 0);
                px = bx;
                py = by;
            }
            for (int k = idx; k <= endpt; k++) {
                float x, y;
                glyf_xform(a, b, c, d, dx, dy, xs[k], ys[k], &x, &y);
                if (flags[k] & 1 || k == first) {
                    seg_push(ctx->out, 1, x, y, 0, 0, 0, 0);
                    px = x;
                    py = y;
                    continue;
                }
                // An off-curve point is a quadratic control; the on-curve end
                // is the next point, or the implied midpoint when that is
                // off-curve too, or the start when the contour wraps.
                float nx, ny;
                int kn = k + 1;
                if (kn > endpt) {
                    if (flags[first] & 1) {
                        glyf_xform(a, b, c, d, dx, dy, xs[first], ys[first], &nx, &ny);
                    } else {
                        float lx, ly;
                        glyf_xform(a, b, c, d, dx, dy, xs[endpt], ys[endpt], &lx, &ly);
                        nx = (x + lx) * 0.5f;
                        ny = (y + ly) * 0.5f;
                    }
                } else if (flags[kn] & 1) {
                    glyf_xform(a, b, c, d, dx, dy, xs[kn], ys[kn], &nx, &ny);
                } else {
                    float tx, ty;
                    glyf_xform(a, b, c, d, dx, dy, xs[kn], ys[kn], &tx, &ty);
                    nx = (x + tx) * 0.5f;
                    ny = (y + ty) * 0.5f;
                }
                seg_push(ctx->out, 2, x, y, nx, ny, 0, 0);
                px = nx;
                py = ny;
            }
            seg_push(ctx->out, 4, 0, 0, 0, 0, 0, 0);
            start = endpt + 1;
        }
    } else {
        const unsigned char *p = g + 10;
        const unsigned char *end = g + glen;
        ctx->depth++;
        while (p + 4 <= end) {
            int flags = rdu16(p);
            int gidx = rdu16(p + 2);
            p += 4;
            float sx = 1, sy = 1, sxy = 0, syx = 0;
            float offx = 0, offy = 0;
            if (flags & 1) {
                if (p + 4 > end) break;
                if (flags & 2) {
                    offx = (float)rds16(p);
                    offy = (float)rds16(p + 2);
                } else {
                    offx = (float)rdu16(p);
                    offy = (float)rdu16(p + 2);
                }
                p += 4;
            } else {
                if (p + 2 > end) break;
                if (flags & 2) {
                    offx = (float)(int8_t)p[0];
                    offy = (float)(int8_t)p[1];
                } else {
                    offx = (float)p[0];
                    offy = (float)p[1];
                }
                p += 2;
            }
            if (flags & 8) {
                if (p + 2 > end) break;
                sx = sy = (float)rds16(p) / 16384.0f;
                p += 2;
            } else if (flags & 0x40) {
                if (p + 4 > end) break;
                sx = (float)rds16(p) / 16384.0f;
                sy = (float)rds16(p + 2) / 16384.0f;
                p += 4;
            } else if (flags & 0x80) {
                if (p + 8 > end) break;
                sx = (float)rds16(p) / 16384.0f;
                sxy = (float)rds16(p + 2) / 16384.0f;
                syx = (float)rds16(p + 4) / 16384.0f;
                sy = (float)rds16(p + 6) / 16384.0f;
                p += 8;
            }
            if (!(flags & 2)) offx = offy = 0;
            float na = a * sx + c * syx;
            float nb = b * sx + d * syx;
            float nc = a * sxy + c * sy;
            float nd = b * sxy + d * sy;
            float ndx = a * offx + c * offy + dx;
            float ndy = b * offx + d * offy + dy;
            glyf_emit(ctx, gidx, na, nb, nc, nd, ndx, ndy);
            if (!(flags & 0x20)) break;
        }
        ctx->depth--;
    }
}

// ---- CFF ------------------------------------------------------------------

// A CFF INDEX header: count, offset size, then count+1 offsets relative to the
// byte after the offset array.
typedef struct {
    const unsigned char *base; // the whole table's bytes
    size_t len;
    size_t index_pos;          // offset of the INDEX header inside `base`
    int count;
} CffIndexRef;

static bool cff_index_header(const unsigned char *base, size_t len, size_t pos,
                             CffIndexRef *ref) {
    if (pos + 2 > len) return false;
    int count = rdu16(base + pos);
    ref->base = base;
    ref->len = len;
    ref->index_pos = pos;
    ref->count = count;
    return true;
}

static bool cff_index_item(const CffIndexRef *ref, int index, const unsigned char **out,
                           size_t *out_len) {
    if (ref->count == 0 || index < 0 || index >= ref->count) return false;
    size_t pos = ref->index_pos + 2;
    if (pos >= ref->len) return false;
    int off_size = ref->base[pos];
    if (off_size < 1 || off_size > 4) return false;
    size_t offs = pos + 1;
    if (offs + (size_t)(ref->count + 1) * (size_t)off_size > ref->len) return false;
    uint32_t a = 0, b = 0;
    for (int i = 0; i < off_size; i++) {
        a = (a << 8) | ref->base[offs + (size_t)index * (size_t)off_size + i];
        b = (b << 8) | ref->base[offs + (size_t)(index + 1) * (size_t)off_size + i];
    }
    size_t data = offs + (size_t)(ref->count + 1) * (size_t)off_size - 1;
    if (b < a || data + b > ref->len) return false;
    *out = ref->base + data + a;
    *out_len = b - a;
    return true;
}

static size_t cff_index_end(const CffIndexRef *ref) {
    if (ref->count == 0) return ref->index_pos + 2;
    size_t pos = ref->index_pos + 2;
    if (pos >= ref->len) return ref->len;
    int off_size = ref->base[pos];
    size_t offs = pos + 1;
    if (offs + (size_t)(ref->count + 1) * (size_t)off_size > ref->len) return ref->len;
    uint32_t last = 0;
    for (int i = 0; i < off_size; i++)
        last = (last << 8) | ref->base[offs + (size_t)ref->count * (size_t)off_size + i];
    return offs + (size_t)(ref->count + 1) * (size_t)off_size - 1 + last;
}

typedef struct {
    const unsigned char *data;
    size_t len;
    long stack[48];
    int n;
    size_t at;
} DictReader;

static bool dict_num(DictReader *r, long *out) {
    if (r->at >= r->len) return false;
    unsigned char b0 = r->data[r->at];
    if (b0 == 28) {
        if (r->at + 3 > r->len) return false;
        *out = rds16(r->data + r->at + 1);
        r->at += 3;
        return true;
    }
    if (b0 == 29) {
        if (r->at + 5 > r->len) return false;
        *out = (long)rdu32(r->data + r->at + 1);
        r->at += 5;
        return true;
    }
    if (b0 == 30) {
        float v = 0;
        bool neg = false, ended = false;
        r->at++;
        while (r->at < r->len && !ended) {
            unsigned char byte = r->data[r->at++];
            for (int half = 0; half < 2 && !ended; half++) {
                int nib = half == 0 ? (byte >> 4) : (byte & 15);
                if (nib <= 9) v = v * 10 + (float)nib;
                else if (nib == 0xa) v += 0.1f;
                else if (nib == 0xb) v += 0.01f;
                else if (nib == 0xc) v += 0.001f;
                else if (nib == 0xe) neg = true;
                else if (nib == 0xf) ended = true;
            }
        }
        *out = (long)(neg ? -v : v);
        return true;
    }
    if (b0 >= 32 && b0 <= 246) {
        *out = (long)b0 - 139;
        r->at++;
        return true;
    }
    if (b0 >= 247 && b0 <= 250) {
        if (r->at + 2 > r->len) return false;
        *out = (long)(b0 - 247) * 256 + r->data[r->at + 1] + 108;
        r->at += 2;
        return true;
    }
    if (b0 >= 251 && b0 <= 254) {
        if (r->at + 2 > r->len) return false;
        *out = -(long)(b0 - 251) * 256 - r->data[r->at + 1] - 108;
        r->at += 2;
        return true;
    }
    return false;
}

// Reads one DICT entry: its operator and its operands in `r->stack`.
static bool dict_next(DictReader *r, int *op) {
    r->n = 0;
    for (;;) {
        if (r->at >= r->len) return false;
        unsigned char b0 = r->data[r->at];
        if (b0 <= 21) {
            r->at++;
            int which = b0;
            if (b0 == 12) {
                if (r->at >= r->len) return false;
                which = 1200 + r->data[r->at++];
            }
            *op = which;
            return true;
        }
        long v;
        if (!dict_num(r, &v)) {
            r->at++;
            continue;
        }
        if (r->n < 48) r->stack[r->n++] = v;
    }
}

typedef struct {
    const unsigned char *base;
    size_t len;
    CffIndexRef charstrings;
    CffIndexRef gsubrs;
    CffIndexRef lsubrs;
    bool has_lsubrs;
    int gsubr_bias;
    int lsubr_bias;
} CffState;

static int subr_bias_for(int count) {
    if (count < 1240) return 107;
    if (count < 33900) return 1131;
    return 32768;
}

static void cff_charstring(const CffState *cf, const unsigned char *code, size_t len,
                           int depth, SegBuf *out);

static void cff_call_subr(const CffState *cf, bool local, int index, int depth, SegBuf *out) {
    const CffIndexRef *ref = local ? &cf->lsubrs : &cf->gsubrs;
    int bias = local ? cf->lsubr_bias : cf->gsubr_bias;
    if (!ref->count) return;
    const unsigned char *body;
    size_t blen;
    if (!cff_index_item(ref, index + bias, &body, &blen)) return;
    cff_charstring(cf, body, blen, depth + 1, out);
}

static void cff_charstring(const CffState *cf, const unsigned char *code, size_t len,
                           int depth, SegBuf *out) {
    if (depth > 10) return;
    float stack[64];
    int sp = 0;
    float x = 0, y = 0;
    bool have_width = false;
    size_t i = 0;
    while (i < len) {
        unsigned char b0 = code[i++];
        if (b0 >= 32 || b0 == 28) {
            float v = 0;
            if (b0 == 28) {
                if (i + 2 > len) return;
                v = (float)rds16(code + i);
                i += 2;
            } else if (b0 <= 246) {
                v = (float)((int)b0 - 139);
            } else if (b0 <= 250) {
                if (i >= len) return;
                v = (float)((int)(b0 - 247) * 256 + code[i++] + 108);
            } else if (b0 <= 254) {
                if (i >= len) return;
                v = (float)(-(int)(b0 - 251) * 256 - code[i++] - 108);
            } else {
                if (i + 4 > len) return;
                i += 4;
            }
            if (sp < 64) stack[sp++] = v;
            continue;
        }
        switch (b0) {
            case 1:
            case 3:
            case 18:
            case 23:
                if ((sp & 1) && !have_width) have_width = true;
                sp = 0;
                break;
            case 19:
            case 20: {
                if ((sp & 1) && !have_width) have_width = true;
                int bytes = (sp + 1) / 2;
                if (bytes < 1) bytes = 1;
                if (i + (size_t)bytes > len) return;
                i += (size_t)bytes;
                sp = 0;
                break;
            }
            case 21:
                if (sp >= 2) {
                    if (sp == 3 && !have_width) have_width = true;
                    x += stack[sp - 2];
                    y += stack[sp - 1];
                    seg_push(out, 0, x, y, 0, 0, 0, 0);
                }
                sp = 0;
                break;
            case 22:
                if (sp >= 1) {
                    if (sp == 2 && !have_width) have_width = true;
                    x += stack[sp - 1];
                    seg_push(out, 0, x, y, 0, 0, 0, 0);
                }
                sp = 0;
                break;
            case 4:
                if (sp >= 1) {
                    if (sp == 2 && !have_width) have_width = true;
                    y += stack[sp - 1];
                    seg_push(out, 0, x, y, 0, 0, 0, 0);
                }
                sp = 0;
                break;
            case 5: {
                int k = 0;
                while (k + 1 < sp) {
                    x += stack[k];
                    y += stack[k + 1];
                    seg_push(out, 1, x, y, 0, 0, 0, 0);
                    k += 2;
                }
                sp = 0;
                break;
            }
            case 6: {
                int k = 0;
                bool horiz = true;
                while (k < sp) {
                    if (horiz) x += stack[k];
                    else y += stack[k];
                    seg_push(out, 1, x, y, 0, 0, 0, 0);
                    horiz = !horiz;
                    k++;
                }
                sp = 0;
                break;
            }
            case 7: {
                int k = 0;
                bool vert = true;
                while (k < sp) {
                    if (vert) y += stack[k];
                    else x += stack[k];
                    seg_push(out, 1, x, y, 0, 0, 0, 0);
                    vert = !vert;
                    k++;
                }
                sp = 0;
                break;
            }
            case 8: {
                int k = 0;
                while (k + 5 < sp) {
                    float c1x = x + stack[k], c1y = y + stack[k + 1];
                    float c2x = c1x + stack[k + 2], c2y = c1y + stack[k + 3];
                    x = c2x + stack[k + 4];
                    y = c2y + stack[k + 5];
                    seg_push(out, 3, c1x, c1y, c2x, c2y, x, y);
                    k += 6;
                }
                sp = 0;
                break;
            }
            case 24: {
                int k = 0;
                while (k + 5 < sp - 2) {
                    float c1x = x + stack[k], c1y = y + stack[k + 1];
                    float c2x = c1x + stack[k + 2], c2y = c1y + stack[k + 3];
                    x = c2x + stack[k + 4];
                    y = c2y + stack[k + 5];
                    seg_push(out, 3, c1x, c1y, c2x, c2y, x, y);
                    k += 6;
                }
                if (k + 1 < sp) {
                    x += stack[k];
                    y += stack[k + 1];
                    seg_push(out, 1, x, y, 0, 0, 0, 0);
                }
                sp = 0;
                break;
            }
            case 25: {
                int k = 0;
                while (k + 1 < sp - 6) {
                    x += stack[k];
                    y += stack[k + 1];
                    seg_push(out, 1, x, y, 0, 0, 0, 0);
                    k += 2;
                }
                if (k + 5 < sp) {
                    float c1x = x + stack[k], c1y = y + stack[k + 1];
                    float c2x = c1x + stack[k + 2], c2y = c1y + stack[k + 3];
                    x = c2x + stack[k + 4];
                    y = c2y + stack[k + 5];
                    seg_push(out, 3, c1x, c1y, c2x, c2y, x, y);
                }
                sp = 0;
                break;
            }
            case 26: {
                int k = 0;
                float dx = 0;
                if (sp >= 5 && (sp % 4) == 1) dx = stack[k++];
                while (k + 3 < sp) {
                    float c1x = x + dx, c1y = y + stack[k];
                    float c2x = c1x + stack[k + 1], c2y = c1y + stack[k + 2];
                    x = c2x;
                    y = c2y + stack[k + 3];
                    seg_push(out, 3, c1x, c1y, c2x, c2y, x, y);
                    dx = 0;
                    k += 4;
                }
                sp = 0;
                break;
            }
            case 27: {
                int k = 0;
                float dy = 0;
                if (sp >= 5 && (sp % 4) == 1) dy = stack[k++];
                while (k + 3 < sp) {
                    float c1x = x + stack[k], c1y = y + dy;
                    float c2x = c1x + stack[k + 1], c2y = c1y + stack[k + 2];
                    x = c2x + stack[k + 3];
                    y = c2y;
                    seg_push(out, 3, c1x, c1y, c2x, c2y, x, y);
                    dy = 0;
                    k += 4;
                }
                sp = 0;
                break;
            }
            case 30:
            case 31: {
                int k = 0;
                bool horiz = b0 == 31;
                while (k + 3 < sp) {
                    int last = (sp - k == 5) ? 1 : 0;
                    float c1x, c1y, c2x, c2y;
                    if (horiz) {
                        c1x = x + stack[k];
                        c1y = y;
                        c2x = c1x + stack[k + 1];
                        c2y = c1y + stack[k + 2];
                        y = c2y + stack[k + 3];
                        x = c2x + (last ? stack[k + 4] : 0);
                    } else {
                        c1x = x;
                        c1y = y + stack[k];
                        c2x = c1x + stack[k + 1];
                        c2y = c1y + stack[k + 2];
                        x = c2x + stack[k + 3];
                        y = c2y + (last ? stack[k + 4] : 0);
                    }
                    seg_push(out, 3, c1x, c1y, c2x, c2y, x, y);
                    k += 4 + last;
                    horiz = !horiz;
                }
                sp = 0;
                break;
            }
            case 10:
            case 29: {
                if (sp < 1) break;
                int index = (int)stack[--sp];
                cff_call_subr(cf, b0 == 10, index, depth, out);
                break;
            }
            case 11:
                return;
            case 14:
                sp = 0;
                return;
            case 12: {
                if (i >= len) return;
                unsigned char b1 = code[i++];
                if (b1 == 3 && sp >= 2) {
                    stack[sp - 2] = (stack[sp - 2] != 0 && stack[sp - 1] != 0) ? 1 : 0;
                    sp--;
                } else if (b1 == 4 && sp >= 2) {
                    stack[sp - 2] = (stack[sp - 2] != 0 || stack[sp - 1] != 0) ? 1 : 0;
                    sp--;
                } else if (b1 == 5 && sp >= 1) {
                    stack[sp - 1] = stack[sp - 1] != 0 ? 0 : 1;
                } else if (b1 == 9 && sp >= 1 && stack[sp - 1] < 0) {
                    stack[sp - 1] = -stack[sp - 1];
                } else if (b1 == 10 && sp >= 2) {
                    stack[sp - 2] += stack[sp - 1];
                    sp--;
                } else if (b1 == 11 && sp >= 2) {
                    stack[sp - 2] -= stack[sp - 1];
                    sp--;
                } else if (b1 == 24 && sp >= 2) {
                    stack[sp - 2] *= stack[sp - 1];
                    sp--;
                } else if (b1 == 12 && sp >= 2) {
                    if (stack[sp - 1] != 0) stack[sp - 2] /= stack[sp - 1];
                    sp--;
                } else if (b1 == 14 && sp >= 1) {
                    stack[sp - 1] = -stack[sp - 1];
                } else if (b1 == 18 && sp >= 1) {
                    sp--;
                } else if (b1 == 20) {
                    sp -= 2;
                    if (sp < 0) sp = 0;
                } else if (b1 == 21) {
                    if (sp > 0) sp--;
                } else if (b1 == 26 && sp >= 1) {
                    float v = stack[sp - 1];
                    float r = v > 0 ? v : 0;
                    if (r > 0)
                        for (int it = 0; it < 12; it++) r = 0.5f * (r + v / r);
                    stack[sp - 1] = r;
                } else if (b1 == 34 && sp >= 7) {
                    float y0 = y, x0 = x;
                    float c1x = x0 + stack[0], c1y = y0;
                    float c2x = c1x + stack[1], c2y = c1y + stack[2];
                    float ex = c2x + stack[3];
                    seg_push(out, 3, c1x, c1y, c2x, c2y, ex, c2y);
                    x = ex;
                    y = c2y;
                    float d1x = x + stack[4], d1y = y;
                    float d2x = d1x + stack[5], d2y = y0;
                    float fx = d2x + stack[6];
                    seg_push(out, 3, d1x, d1y, d2x, d2y, fx, d2y);
                    x = fx;
                    y = d2y;
                    sp = 0;
                } else if (b1 == 35 && sp >= 13) {
                    float c1x = x + stack[0], c1y = y + stack[1];
                    float c2x = c1x + stack[2], c2y = c1y + stack[3];
                    float ex = c2x + stack[4], ey = c2y + stack[5];
                    seg_push(out, 3, c1x, c1y, c2x, c2y, ex, ey);
                    x = ex;
                    y = ey;
                    float d1x = x + stack[6], d1y = y + stack[7];
                    float d2x = d1x + stack[8], d2y = d1y + stack[9];
                    float fx = d2x + stack[10], fy = d2y + stack[11];
                    seg_push(out, 3, d1x, d1y, d2x, d2y, fx, fy);
                    x = fx;
                    y = fy;
                    sp = 0;
                } else if (b1 == 36 && sp >= 9) {
                    float y0 = y;
                    float c1x = x + stack[0], c1y = y + stack[1];
                    float c2x = c1x + stack[2], c2y = c1y + stack[3];
                    float ex = c2x + stack[4];
                    seg_push(out, 3, c1x, c1y, c2x, c2y, ex, c2y);
                    x = ex;
                    y = c2y;
                    float d1x = x + stack[5], d1y = y;
                    float d2x = d1x + stack[6], d2y = d1y + stack[7];
                    float fx = d2x + stack[8];
                    seg_push(out, 3, d1x, d1y, d2x, d2y, fx, y0);
                    x = fx;
                    y = y0;
                    sp = 0;
                } else if (b1 == 37 && sp >= 11) {
                    float x0 = x, y0 = y;
                    float c1x = x0 + stack[0], c1y = y0 + stack[1];
                    float c2x = c1x + stack[2], c2y = c1y + stack[3];
                    float ex = c2x + stack[4], ey = c2y + stack[5];
                    seg_push(out, 3, c1x, c1y, c2x, c2y, ex, ey);
                    x = ex;
                    y = ey;
                    float d1x = x + stack[6], d1y = y + stack[7];
                    float d2x = d1x + stack[8], d2y = d1y + stack[9];
                    float fx = d2x + stack[10], fy = d2y;
                    if ((d2x - x0) + (d2y - y0) < 0) {
                        fx = d2x;
                        fy = d2y + stack[10];
                    }
                    seg_push(out, 3, d1x, d1y, d2x, d2y, fx, fy);
                    x = fx;
                    y = fy;
                    sp = 0;
                } else {
                    sp = 0;
                }
                break;
            }
            default:
                sp = 0;
                break;
        }
    }
}

// ---- font object --------------------------------------------------------

struct Font {
    unsigned char *data;
    size_t len;
    int units_per_em;
    int num_glyphs;
    int num_hmetrics;
    int ascender, descender, line_gap;
    const unsigned char *hmtx;
    const unsigned char *cmap;
    const unsigned char *kern;
    const unsigned char *loca;
    const unsigned char *glyf;
    size_t hmtx_len, cmap_len, kern_len, loca_len, glyf_len;
    int loca_format;
    bool has_cff;
    CffState cff;
    char family[96];
};

static bool cff_init(Font *f, size_t *gsubrs_count_out) {
    size_t tlen = 0;
    const unsigned char *cff = find_table(f->data, f->len, "CFF ", &tlen);
    if (!cff || tlen < 4) return false;
    size_t pos = cff[2];
    CffIndexRef name_idx, top_idx, str_idx, gsubr_idx;
    if (!cff_index_header(cff, tlen, pos, &name_idx)) return false;
    pos = cff_index_end(&name_idx);
    if (!cff_index_header(cff, tlen, pos, &top_idx) || top_idx.count < 1) return false;
    pos = cff_index_end(&top_idx);
    if (!cff_index_header(cff, tlen, pos, &str_idx)) return false;
    pos = cff_index_end(&str_idx);
    if (!cff_index_header(cff, tlen, pos, &gsubr_idx)) return false;
    f->cff.base = cff;
    f->cff.len = tlen;
    f->cff.gsubrs = gsubr_idx;
    f->cff.gsubr_bias = subr_bias_for(gsubr_idx.count);
    if (gsubrs_count_out) *gsubrs_count_out = (size_t)gsubr_idx.count;

    const unsigned char *top;
    size_t top_len;
    if (!cff_index_item(&top_idx, 0, &top, &top_len)) return false;
    DictReader dr = {top, top_len, {0}, 0, 0};
    int op;
    long charstrings_off = -1, private_size = -1, private_off = -1;
    while (dict_next(&dr, &op)) {
        if (op == 17 && dr.n >= 1) charstrings_off = dr.stack[dr.n - 1];
        if (op == 18 && dr.n >= 2) {
            private_size = dr.stack[dr.n - 2];
            private_off = dr.stack[dr.n - 1];
        }
    }
    if (charstrings_off < 0 || (size_t)charstrings_off >= tlen) return false;
    if (!cff_index_header(cff, tlen, (size_t)charstrings_off, &f->cff.charstrings)) return false;
    if (private_off >= 0 && private_size > 0 &&
        (size_t)private_off + (size_t)private_size <= tlen) {
        long subrs_off = -1;
        DictReader pr = {cff + private_off, (size_t)private_size, {0}, 0, 0};
        while (dict_next(&pr, &op)) {
            if (op == 19 && pr.n >= 1) subrs_off = pr.stack[pr.n - 1];
        }
        if (subrs_off >= 0) {
            size_t spos = (size_t)private_off + (size_t)subrs_off;
            if (spos < tlen && cff_index_header(cff, tlen, spos, &f->cff.lsubrs)) {
                f->cff.has_lsubrs = f->cff.lsubrs.count > 0;
                f->cff.lsubr_bias = subr_bias_for(f->cff.lsubrs.count);
            }
        }
    }
    if (!f->cff.has_lsubrs) f->cff.lsubr_bias = 107;
    f->num_glyphs = f->cff.charstrings.count;
    f->has_cff = true;
    return true;
}

Font *font_load(const unsigned char *data, size_t len) {
    Font *f = (Font *)calloc(1, sizeof(Font));
    if (!f) return NULL;
    unsigned char *copy = (unsigned char *)malloc(len);
    if (!copy) {
        free(f);
        return NULL;
    }
    memcpy(copy, data, len);
    f->data = copy;
    f->len = len;
    size_t tlen = 0;
    const unsigned char *head = find_table(copy, len, "head", &tlen);
    const unsigned char *hhea = find_table(copy, len, "hhea", &tlen);
    const unsigned char *maxp = find_table(copy, len, "maxp", &tlen);
    bool ok = head && hhea && maxp && tlen >= 6;
    if (ok) {
        f->units_per_em = rdu16(head + 18);
        if (f->units_per_em == 0) f->units_per_em = 1000;
        f->loca_format = rds16(head + 50);
        f->ascender = rds16(hhea + 4);
        f->descender = rds16(hhea + 6);
        f->line_gap = rds16(hhea + 8);
        f->num_hmetrics = rdu16(hhea + 34);
        f->num_glyphs = rdu16(maxp + 4);
        f->hmtx = find_table(copy, len, "hmtx", &f->hmtx_len);
        f->cmap = find_table(copy, len, "cmap", &f->cmap_len);
        f->kern = find_table(copy, len, "kern", &f->kern_len);
        size_t name_len = 0;
        const unsigned char *name = find_table(copy, len, "name", &name_len);
        if (name) {
            int count = rdu16(name + 2);
            int string_offset = rdu16(name + 4);
            int best_score = -1;
            for (int i = 0; i < count; i++) {
                const unsigned char *rec = name + 6 + i * 12;
                if ((size_t)(rec - name) + 12 > name_len) break;
                int platform = rdu16(rec);
                int nameid = rdu16(rec + 6);
                int slen = rdu16(rec + 8);
                int off = rdu16(rec + 10);
                if (nameid != 1 && nameid != 16) continue;
                if (platform != 3 && platform != 0) continue;
                if ((size_t)string_offset + off + slen > name_len) continue;
                const unsigned char *src = name + string_offset + off;
                char tmp[96];
                size_t n = 0;
                for (int k = 0; k + 1 < slen && n + 1 < sizeof tmp; k += 2) {
                    unsigned cp = ((unsigned)src[k] << 8) | src[k + 1];
                    if (cp < 32 || cp > 126) break;
                    tmp[n++] = (char)cp;
                }
                tmp[n] = 0;
                if (!tmp[0]) continue;
                int score = (nameid == 16 ? 2 : 1) + (platform == 3 ? 1 : 0);
                if (score > best_score) {
                    best_score = score;
                    snprintf(f->family, sizeof f->family, "%s", tmp);
                }
            }
        }
        f->glyf = find_table(copy, len, "glyf", &f->glyf_len);
        f->loca = find_table(copy, len, "loca", &f->loca_len);
        if (!f->glyf || !f->loca) {
            if (!cff_init(f, NULL)) ok = false;
        }
    } else {
        ok = false;
    }
    if (!ok) {
        free(copy);
        free(f);
        return NULL;
    }
    if (!f->family[0]) snprintf(f->family, sizeof f->family, "unnamed");
    return f;
}

void font_free(Font *f) {
    if (!f) return;
    free(f->data);
    free(f);
}

const char *font_family(const Font *f) { return f->family; }
int font_units_per_em(const Font *f) { return f->units_per_em; }
int font_ascender(const Font *f) { return f->ascender; }
int font_descender(const Font *f) { return f->descender; }
int font_line_gap(const Font *f) { return f->line_gap; }
int font_num_glyphs(const Font *f) { return f->num_glyphs; }
bool font_is_cff(const Font *f) { return f->has_cff; }

// ---- cmap ---------------------------------------------------------------

static int cmap_lookup(const unsigned char *sub, int format, uint32_t cp) {
    if (format == 4) {
        if (cp > 0xFFFF) return 0;
        int segx2 = rdu16(sub + 6);
        int segs = segx2 / 2;
        const unsigned char *endc = sub + 14;
        const unsigned char *startc = endc + segx2 + 2;
        const unsigned char *idelta = startc + segx2;
        const unsigned char *idrange = idelta + segx2;
        int lo = 0, hi = segs - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            unsigned start = rdu16(startc + mid * 2);
            unsigned end = rdu16(endc + mid * 2);
            if (cp < start) {
                hi = mid - 1;
            } else if (cp > end) {
                lo = mid + 1;
            } else {
                unsigned range_offset = rdu16(idrange + mid * 2);
                if (range_offset == 0) return (int)((cp + rds16(idelta + mid * 2)) & 0xFFFF);
                const unsigned char *gaddr = idrange + mid * 2 + range_offset +
                                             (cp - start) * 2;
                int gid = rdu16(gaddr);
                if (gid == 0) return 0;
                return (gid + rds16(idelta + mid * 2)) & 0xFFFF;
            }
        }
        return 0;
    }
    if (format == 6) {
        unsigned first = rdu16(sub + 6);
        unsigned count = rdu16(sub + 8);
        if (cp < first || cp >= first + count) return 0;
        return rdu16(sub + 10 + (cp - first) * 2);
    }
    if (format == 12) {
        uint32_t ngroups = rdu32(sub + 12);
        uint32_t lo = 0, hi = ngroups;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            const unsigned char *g = sub + 16 + (size_t)mid * 12;
            uint32_t start = rdu32(g), end = rdu32(g + 4), startgid = rdu32(g + 8);
            if (cp < start) hi = mid;
            else if (cp > end) lo = mid + 1;
            else return (int)(startgid + (cp - start));
        }
        return 0;
    }
    if (format == 0) {
        if (cp > 255) return 0;
        return sub[6 + cp];
    }
    return 0;
}

int font_glyph_index(const Font *f, uint32_t cp) {
    if (!f->cmap || cp == 0) return 0;
    int n = rdu16(f->cmap + 2);
    const unsigned char *best = NULL;
    int best_format = 0, best_score = -1;
    for (int i = 0; i < n; i++) {
        const unsigned char *rec = f->cmap + 4 + (size_t)i * 8;
        if ((size_t)(rec - f->cmap) + 8 > f->cmap_len) break;
        unsigned platform = rdu16(rec);
        unsigned encoding = rdu16(rec + 2);
        uint32_t off = rdu32(rec + 4);
        if ((size_t)off + 8 > f->cmap_len) continue;
        const unsigned char *sub = f->cmap + off;
        int format = rdu16(sub);
        int score = -1;
        if (format == 12) score = 6;
        else if (format == 4) score = 5;
        else if (format == 6) score = 2;
        else if (format == 0) score = 1;
        if (platform == 3 && encoding == 10) score += 3;
        else if (platform == 3 && encoding == 1) score += 2;
        else if (platform == 0) score += 1;
        if (score > best_score) {
            best_score = score;
            best = sub;
            best_format = format;
        }
    }
    if (!best) return 0;
    return cmap_lookup(best, best_format, cp);
}

double font_advance(const Font *f, int gid) {
    if (!f->hmtx || f->num_hmetrics <= 0) return (double)f->units_per_em * 0.5;
    if (gid < 0) gid = 0;
    if (gid >= f->num_hmetrics) gid = f->num_hmetrics - 1;
    if ((size_t)gid * 4 + 2 > f->hmtx_len) return (double)f->units_per_em * 0.5;
    return (double)rdu16(f->hmtx + gid * 4);
}

double font_kern(const Font *f, int g1, int g2) {
    if (!f->kern || f->kern_len < 18) return 0;
    int n = rdu16(f->kern + 2);
    const unsigned char *p = f->kern + 4;
    const unsigned char *end = f->kern + f->kern_len;
    for (int i = 0; i < n && p + 12 <= end; i++) {
        int length = rdu16(p + 2);
        int coverage = rdu16(p + 4);
        if ((coverage >> 8) == 0 && length > 14) {
            int npairs = rdu16(p + 6);
            const unsigned char *pair = p + 14;
            int lo = 0, hi = npairs - 1;
            unsigned key = ((unsigned)g1 << 16) | (unsigned)g2;
            while (lo <= hi) {
                int mid = (lo + hi) / 2;
                const unsigned char *e = pair + (size_t)mid * 6;
                if (e + 6 > end) break;
                unsigned k = ((unsigned)rdu16(e) << 16) | rdu16(e + 2);
                if (k == key) return (double)rds16(e + 4);
                if (k < key) lo = mid + 1;
                else hi = mid - 1;
            }
        }
        if (length <= 0) break;
        p += length;
    }
    return 0;
}

int font_glyph_segments(Font *f, int gid, FontSeg **out, int *count) {
    SegBuf buf = {NULL, 0, 0, false};
    if (f->has_cff) {
        const unsigned char *body;
        size_t blen;
        if (!cff_index_item(&f->cff.charstrings, gid, &body, &blen)) return -1;
        cff_charstring(&f->cff, body, blen, 0, &buf);
    } else {
        if (!f->glyf || !f->loca) return -1;
        GlyfCtx ctx = {f->glyf, f->loca, f->glyf_len, f->loca_len, f->loca_format,
                       f->num_glyphs, &buf, 0};
        glyf_emit(&ctx, gid, 1, 0, 0, 1, 0, 0);
    }
    if (buf.oom) {
        free(buf.segs);
        return -1;
    }
    *out = buf.segs;
    *count = buf.n;
    return 0;
}

// ---- system font discovery ----------------------------------------------

struct FontList {
    char **paths;
    char **families;
    int n, cap;
};

static bool font_suffix_ok(const char *name) {
    size_t n = strlen(name);
    if (n < 4) return false;
    const char *s = name + n - 4;
    return strcasecmp(s, ".ttf") == 0 || strcasecmp(s, ".otf") == 0;
}

static char *read_family_from_file(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    unsigned char head[12];
    if (fread(head, 1, 12, fp) != 12) {
        fclose(fp);
        return NULL;
    }
    int n = rdu16(head + 4);
    unsigned char recs[16 * 64];
    int nrec = n > 64 ? 64 : n;
    if (fread(recs, 16, (size_t)nrec, fp) != (size_t)nrec) {
        fclose(fp);
        return NULL;
    }
    for (int i = 0; i < nrec; i++) {
        if (memcmp(recs + i * 16, "name", 4) != 0) continue;
        uint32_t off = rdu32(recs + i * 16 + 8);
        uint32_t tlen = rdu32(recs + i * 16 + 12);
        if (tlen < 6 || tlen > (1u << 20)) break;
        unsigned char *tbl = (unsigned char *)malloc(tlen);
        if (!tbl) break;
        if (fseek(fp, (long)off, SEEK_SET) != 0 || fread(tbl, 1, tlen, fp) != tlen) {
            free(tbl);
            break;
        }
        int count = rdu16(tbl + 2);
        int string_offset = rdu16(tbl + 4);
        char best[96];
        best[0] = 0;
        int best_score = -1;
        for (int k = 0; k < count; k++) {
            const unsigned char *rec = tbl + 6 + (size_t)k * 12;
            if ((size_t)(rec - tbl) + 12 > tlen) break;
            int platform = rdu16(rec);
            int nameid = rdu16(rec + 6);
            int slen = rdu16(rec + 8);
            int soff = rdu16(rec + 10);
            if (nameid != 1 && nameid != 16) continue;
            if (platform != 3 && platform != 0) continue;
            if ((size_t)string_offset + soff + slen > tlen) continue;
            const unsigned char *src = tbl + string_offset + soff;
            char tmp[96];
            size_t m = 0;
            for (int j = 0; j + 1 < slen && m + 1 < sizeof tmp; j += 2) {
                unsigned cp = ((unsigned)src[j] << 8) | src[j + 1];
                if (cp < 32 || cp > 126) break;
                tmp[m++] = (char)cp;
            }
            tmp[m] = 0;
            if (!tmp[0]) continue;
            int score = (nameid == 16 ? 2 : 1) + (platform == 3 ? 1 : 0);
            if (score > best_score) {
                best_score = score;
                snprintf(best, sizeof best, "%s", tmp);
            }
        }
        free(tbl);
        fclose(fp);
        if (!best[0]) return NULL;
        char *out = (char *)malloc(strlen(best) + 1);
        if (out) strcpy(out, best);
        return out;
    }
    fclose(fp);
    return NULL;
}

static void font_list_add(FontList *l, const char *path, const char *family) {
    if (!family || !family[0]) return;
    for (int i = 0; i < l->n; i++)
        if (strcmp(l->families[i], family) == 0) return; // first face wins
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 32;
        char **p = (char **)realloc(l->paths, (size_t)cap * sizeof(char *));
        if (!p) return;
        l->paths = p;
        char **f = (char **)realloc(l->families, (size_t)cap * sizeof(char *));
        if (!f) return;
        l->families = f;
        l->cap = cap;
    }
    l->paths[l->n] = (char *)malloc(strlen(path) + 1);
    l->families[l->n] = (char *)malloc(strlen(family) + 1);
    if (!l->paths[l->n] || !l->families[l->n]) return;
    strcpy(l->paths[l->n], path);
    strcpy(l->families[l->n], family);
    l->n++;
}

static void font_scan_dir(FontList *l, const char *dir, int depth) {
    if (depth > 4) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            font_scan_dir(l, path, depth + 1);
        } else if (S_ISREG(st.st_mode) && font_suffix_ok(e->d_name)) {
            char *family = read_family_from_file(path);
            if (family) {
                font_list_add(l, path, family);
                free(family);
            }
        }
    }
    closedir(d);
}

static FontList g_list_cache;
static bool g_list_ready = false;

FontList *font_list_system(void) {
    if (g_list_ready) return &g_list_cache;
    g_list_ready = true;
    const char *home = getenv("HOME");
#ifdef __APPLE__
    static const char *const dirs[] = {"/System/Library/Fonts", "/Library/Fonts", NULL};
    for (int i = 0; dirs[i]; i++) font_scan_dir(&g_list_cache, dirs[i], 0);
    if (home) {
        char p[512];
        snprintf(p, sizeof p, "%s/Library/Fonts", home);
        font_scan_dir(&g_list_cache, p, 0);
    }
#else
    static const char *const dirs[] = {"/usr/share/fonts", "/usr/local/share/fonts", NULL};
    for (int i = 0; dirs[i]; i++) font_scan_dir(&g_list_cache, dirs[i], 0);
    if (home) {
        char p[512];
        snprintf(p, sizeof p, "%s/.local/share/fonts", home);
        font_scan_dir(&g_list_cache, p, 0);
        snprintf(p, sizeof p, "%s/.fonts", home);
        font_scan_dir(&g_list_cache, p, 0);
    }
#endif
    return &g_list_cache;
}

int font_list_count(void) {
    FontList *l = font_list_system();
    return l->n;
}

const char *font_list_family(int i) {
    FontList *l = font_list_system();
    return i >= 0 && i < l->n ? l->families[i] : NULL;
}

const char *font_list_path(int i) {
    FontList *l = font_list_system();
    return i >= 0 && i < l->n ? l->paths[i] : NULL;
}

// Finds a family by exact name first, then by substring, so "DejaVu Sans" and
// "dejavu" both land. Returns the file path or NULL.
static bool contains_ci(const char *hay, const char *needle) {
    size_t nl = strlen(needle);
    if (!nl) return true;
    for (const char *p = hay; *p; p++) {
        size_t k = 0;
        while (k < nl && p[k] && tolower((unsigned char)p[k]) == tolower((unsigned char)needle[k]))
            k++;
        if (k == nl) return true;
    }
    return false;
}

const char *font_find_family(const char *name) {
    FontList *l = font_list_system();
    for (int i = 0; i < l->n; i++)
        if (strcasecmp(l->families[i], name) == 0) return l->paths[i];
    for (int i = 0; i < l->n; i++)
        if (contains_ci(l->families[i], name)) return l->paths[i];
    return NULL;
}

const char *font_default_path(void) {
    static const char *const prefs[] = {
        "DejaVu Sans", "Liberation Sans", "Noto Sans", "Helvetica", "Arial",
        "DejaVu Serif", NULL};
    for (int i = 0; prefs[i]; i++) {
        const char *p = font_find_family(prefs[i]);
        if (p) return p;
    }
    FontList *l = font_list_system();
    return l->n ? l->paths[0] : NULL;
}
