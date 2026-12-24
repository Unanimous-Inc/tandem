// Tandem runtime: image allocation, EXIF orientation, and resampling.
//
// The resampler is separable: a horizontal pass into a float buffer, then a
// vertical pass out. Both work on premultiplied colour, so a transparent
// avatar's edges do not darken when it is shrunk -- the defect that makes a
// naive resize of an RGBA sprite look like it has a black fringe.
//
// Three filters, each with its support scaled by the downscale factor, which is
// what makes the downscale path average over the source pixels a destination
// pixel covers rather than point-sampling them:
//
//   box        exact area averaging (the overlap of the source and destination
//              pixel intervals), the honest downscale filter
//   bilinear   a triangle kernel, support 1
//   lanczos    3-lobed Lanczos, support 3, the default
//
// The horizontal accumulation has an SSE2 path on x86-64 and a scalar fallback
// everywhere else; the two produce the same numbers to within the float
// summation order.

#include "tandem.h"
#include "img.h"

#include <math.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Image *img_new(int w, int h) {
    if (w <= 0 || h <= 0 || (size_t)w * (size_t)h > IMG_MAX_PIXELS) return NULL;
    Image *im = (Image *)malloc(sizeof(Image));
    if (!im) return NULL;
    im->w = w;
    im->h = h;
    im->px = (unsigned char *)calloc((size_t)w * (size_t)h, 4);
    if (!im->px) {
        free(im);
        return NULL;
    }
    return im;
}

void img_free(Image *im) {
    if (!im) return;
    free(im->px);
    free(im);
}

bool img_alloc_ok(int w, int h, ImgErr *err) {
    if (w <= 0 || h <= 0 || w > IMG_MAX_SIDE || h > IMG_MAX_SIDE) {
        snprintf(err->msg, sizeof err->msg, "image: %dx%d is not a size an image can be", w, h);
        return false;
    }
    if ((size_t)w * (size_t)h > IMG_MAX_PIXELS) {
        snprintf(err->msg, sizeof err->msg,
                 "image: %dx%d is past the %zu-pixel limit this runtime decodes", w, h,
                 IMG_MAX_PIXELS);
        return false;
    }
    return true;
}

void img_fill(Image *im, unsigned char r, unsigned char g, unsigned char b, unsigned char a) {
    size_t n = (size_t)im->w * (size_t)im->h;
    for (size_t i = 0; i < n; i++) {
        im->px[i * 4 + 0] = r;
        im->px[i * 4 + 1] = g;
        im->px[i * 4 + 2] = b;
        im->px[i * 4 + 3] = a;
    }
}

// EXIF orientations 2..8 are the transpositions of the frame. 1 is the identity.
// The numbers mean: 2 mirror horizontal, 3 rotate 180, 4 mirror vertical,
// 5 transpose, 6 rotate 90 clockwise, 7 transverse, 8 rotate 270 clockwise.
void image_orient(Image *im, int orientation) {
    if (!im || orientation < 2 || orientation > 8) return;
    int w = im->w, h = im->h;
    bool swap = orientation >= 5;
    int nw = swap ? h : w;
    int nh = swap ? w : h;
    unsigned char *out = (unsigned char *)malloc((size_t)nw * (size_t)nh * 4);
    if (!out) return;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int dx = 0, dy = 0;
            switch (orientation) {
                case 2: dx = w - 1 - x; dy = y; break;
                case 3: dx = w - 1 - x; dy = h - 1 - y; break;
                case 4: dx = x; dy = h - 1 - y; break;
                case 5: dx = y; dy = x; break;
                case 6: dx = h - 1 - y; dy = x; break;
                case 7: dx = h - 1 - y; dy = w - 1 - x; break;
                case 8: dx = y; dy = w - 1 - x; break;
            }
            memcpy(out + ((size_t)dy * (size_t)nw + (size_t)dx) * 4,
                   im->px + ((size_t)y * (size_t)w + (size_t)x) * 4, 4);
        }
    }
    free(im->px);
    im->px = out;
    im->w = nw;
    im->h = nh;
}

// ---- resampling ---------------------------------------------------------

typedef struct {
    int n;      // taps
    int *idx;   // source index per tap
    float *w;   // weight per tap
} Taps;

static double sinc(double x) {
    if (x == 0.0) return 1.0;
    double px = x * 3.14159265358979323846;
    return sin(px) / px;
}

static double lanczos3(double x) {
    if (x < 0) x = -x;
    if (x >= 3.0) return 0.0;
    return sinc(x) * sinc(x / 3.0);
}

static bool taps_build(int src, int dst, ImgFilter filter, Taps **out, ImgErr *err) {
    Taps *t = (Taps *)calloc((size_t)dst, sizeof(Taps));
    if (!t) {
        snprintf(err->msg, sizeof err->msg, "image: out of memory for the resampling weights");
        return false;
    }
    double scale = (double)src / (double)dst;
    for (int i = 0; i < dst; i++) {
        double center = ((double)i + 0.5) * scale - 0.5;
        int lo, hi;
        double support;
        if (filter == IMG_FILTER_BOX && scale >= 1.0) {
            // Exact area averaging: the destination pixel covers [i*scale,
            // (i+1)*scale) in source coordinates and each source pixel
            // contributes the length of the overlap.
            double a = (double)i * scale;
            double b = a + scale;
            lo = (int)floor(a);
            hi = (int)ceil(b) - 1;
            if (lo < 0) lo = 0;
            if (hi > src - 1) hi = src - 1;
            int n = hi - lo + 1;
            if (n <= 0) { n = 1; lo = hi = i < src ? i : src - 1; }
            t[i].n = n;
            t[i].idx = (int *)malloc((size_t)n * sizeof(int));
            t[i].w = (float *)malloc((size_t)n * sizeof(float));
            if (!t[i].idx || !t[i].w) goto oom;
            double total = 0;
            for (int j = 0; j < n; j++) {
                double s = (double)(lo + j);
                double overlap = (b < s + 1 ? b : s + 1) - (a > s ? a : s);
                if (overlap < 0) overlap = 0;
                t[i].idx[j] = lo + j;
                t[i].w[j] = (float)overlap;
                total += overlap;
            }
            if (total > 0)
                for (int j = 0; j < n; j++) t[i].w[j] = (float)(t[i].w[j] / total);
            continue;
        }
        switch (filter) {
            case IMG_FILTER_BOX: support = 0.5; break;
            case IMG_FILTER_BILINEAR: support = 1.0; break;
            default: support = 3.0; break;
        }
        support *= scale > 1.0 ? scale : 1.0;
        lo = (int)floor(center - support + 0.5);
        hi = (int)ceil(center + support - 0.5);
        if (lo < 0) lo = 0;
        if (hi > src - 1) hi = src - 1;
        int n = hi - lo + 1;
        if (n <= 0) {
            n = 1;
            lo = hi = (int)(center < 0 ? 0 : center > src - 1 ? src - 1 : center);
        }
        t[i].n = n;
        t[i].idx = (int *)malloc((size_t)n * sizeof(int));
        t[i].w = (float *)malloc((size_t)n * sizeof(float));
        if (!t[i].idx || !t[i].w) goto oom;
        double total = 0;
        for (int j = 0; j < n; j++) {
            double x;
            double wgt;
            if (filter == IMG_FILTER_BOX) {
                // A box kernel that is not the exact-area case (an upscale, or
                // a fractional scale): weight the taps by their overlap of the
                // destination's footprint.
                wgt = 1.0;
                x = (double)(lo + j) - center;
                if (x < -scale / 2.0 || x > scale / 2.0) wgt = 0.0;
            } else if (filter == IMG_FILTER_BILINEAR) {
                x = ((double)(lo + j) - center) / (scale > 1.0 ? scale : 1.0);
                wgt = x < 0 ? 1.0 + x : 1.0 - x;
                if (wgt < 0) wgt = 0;
            } else {
                x = ((double)(lo + j) - center) / (scale > 1.0 ? scale : 1.0);
                wgt = lanczos3(x);
            }
            t[i].idx[j] = lo + j;
            t[i].w[j] = (float)wgt;
            total += wgt;
        }
        if (total != 0)
            for (int j = 0; j < n; j++) t[i].w[j] = (float)(t[i].w[j] / total);
    }
    *out = t;
    return true;
oom:
    snprintf(err->msg, sizeof err->msg, "image: out of memory for the resampling weights");
    for (int i = 0; i < dst; i++) {
        free(t[i].idx);
        free(t[i].w);
    }
    free(t);
    return false;
}

static void taps_free(Taps *t, int n) {
    if (!t) return;
    for (int i = 0; i < n; i++) {
        free(t[i].idx);
        free(t[i].w);
    }
    free(t);
}

static inline void accum4(float *acc, const float *src, float w) {
    acc[0] += src[0] * w;
    acc[1] += src[1] * w;
    acc[2] += src[2] * w;
    acc[3] += src[3] * w;
}

// One horizontal row of the first pass: `src` is a row of premultiplied floats,
// `dst` receives `dst_w` pixels.
static void resample_row_h(const float *src, float *dst, int dst_w, const Taps *taps) {
    for (int i = 0; i < dst_w; i++) {
        const Taps *t = &taps[i];
        float acc[4] = {0, 0, 0, 0};
#if defined(__SSE2__)
        __m128 v = _mm_setzero_ps();
        for (int j = 0; j < t->n; j++) {
            __m128 s = _mm_loadu_ps(src + (size_t)t->idx[j] * 4);
            v = _mm_add_ps(v, _mm_mul_ps(s, _mm_set1_ps(t->w[j])));
        }
        _mm_storeu_ps(acc, v);
#else
        for (int j = 0; j < t->n; j++) accum4(acc, src + (size_t)t->idx[j] * 4, t->w[j]);
#endif
        memcpy(dst + (size_t)i * 4, acc, sizeof acc);
    }
}

Image *img_resize(const Image *src, int dw, int dh, ImgFilter filter, ImgErr *err) {
    if (!src || src->w <= 0 || src->h <= 0) {
        snprintf(err->msg, sizeof err->msg, "image: there is no image to resize");
        return NULL;
    }
    if (!img_alloc_ok(dw, dh, err)) return NULL;
    if (dw == src->w && dh == src->h) {
        Image *copy = img_new(dw, dh);
        if (!copy) {
            snprintf(err->msg, sizeof err->msg, "image: out of memory for the copy");
            return NULL;
        }
        memcpy(copy->px, src->px, (size_t)dw * (size_t)dh * 4);
        return copy;
    }
    Image *out = img_new(dw, dh);
    if (!out) {
        snprintf(err->msg, sizeof err->msg, "image: out of memory for the resized image");
        return NULL;
    }
    Taps *htaps = NULL, *vtaps = NULL;
    if (!taps_build(src->w, dw, filter, &htaps, err)) {
        img_free(out);
        return NULL;
    }
    if (!taps_build(src->h, dh, filter, &vtaps, err)) {
        taps_free(htaps, dw);
        img_free(out);
        return NULL;
    }

    // Premultiply the source once: every tap then interpolates colour and
    // coverage together, which is what keeps a translucent edge from picking up
    // the colour of whatever is behind it in the buffer.
    float *row = (float *)malloc((size_t)src->w * 4 * sizeof(float));
    float *mid = (float *)malloc((size_t)dw * (size_t)src->h * 4 * sizeof(float));
    if (!row || !mid) {
        free(row);
        free(mid);
        taps_free(htaps, dw);
        taps_free(vtaps, dh);
        img_free(out);
        snprintf(err->msg, sizeof err->msg, "image: out of memory for the resampling buffer");
        return NULL;
    }
    for (int y = 0; y < src->h; y++) {
        const unsigned char *p = src->px + (size_t)y * (size_t)src->w * 4;
        for (int x = 0; x < src->w; x++) {
            float a = (float)p[x * 4 + 3];
            row[(size_t)x * 4 + 0] = (float)p[x * 4 + 0] * a * (1.0f / 255.0f);
            row[(size_t)x * 4 + 1] = (float)p[x * 4 + 1] * a * (1.0f / 255.0f);
            row[(size_t)x * 4 + 2] = (float)p[x * 4 + 2] * a * (1.0f / 255.0f);
            row[(size_t)x * 4 + 3] = a;
        }
        resample_row_h(row, mid + (size_t)y * (size_t)dw * 4, dw, htaps);
    }
    for (int x = 0; x < dw; x++) {
        for (int y = 0; y < dh; y++) {
            const Taps *vt = &vtaps[y];
            float acc[4] = {0, 0, 0, 0};
            for (int j = 0; j < vt->n; j++)
                accum4(acc, mid + ((size_t)vt->idx[j] * (size_t)dw + (size_t)x) * 4, vt->w[j]);
            float a = acc[3];
            unsigned char *dst = out->px + ((size_t)y * (size_t)dw + (size_t)x) * 4;
            if (a <= 0.0f) {
                dst[0] = dst[1] = dst[2] = dst[3] = 0;
            } else {
                float inv = 255.0f / a;
                float r = acc[0] * inv, g = acc[1] * inv, b = acc[2] * inv;
                dst[0] = (unsigned char)(r < 0 ? 0 : r > 255 ? 255 : (int)(r + 0.5f));
                dst[1] = (unsigned char)(g < 0 ? 0 : g > 255 ? 255 : (int)(g + 0.5f));
                dst[2] = (unsigned char)(b < 0 ? 0 : b > 255 ? 255 : (int)(b + 0.5f));
                dst[3] = (unsigned char)(a > 255 ? 255 : (int)(a + 0.5f));
            }
        }
    }
    free(row);
    free(mid);
    taps_free(htaps, dw);
    taps_free(vtaps, dh);
    return out;
}
