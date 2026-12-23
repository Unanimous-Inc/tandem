// Tandem runtime: the `image` and `canvas` namespaces -- the door a program
// reaches the codecs, the resampler and the 2D drawing layer through.
//
// An image is an opaque positive handle; a canvas is another; a font is a
// third. Handles can be stored, passed around and used in any order, and the
// tables here are small and static (the same shape stream.c uses). Reads of a
// handle that was never opened are a thrown RangeError in a sentence that names
// the call, not a crash.
//
// Nothing in this file does pixels: it parses arguments, dispatches into
// png.c / jpeg.c / gif.c / resize.c / canvas.c / font.c, and turns the results
// back into tandem values.

#include "tandem.h"
#include "img.h"
#include "font.h"
#include "canvas.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- handle tables ------------------------------------------------------

#define MAX_IMAGES 256
#define MAX_CANVASES 64
#define MAX_FONTS 32

static Image *g_images[MAX_IMAGES];
static Canvas *g_canvases[MAX_CANVASES];
static Font *g_fonts[MAX_FONTS];
static char g_font_paths[MAX_FONTS][512];
static Gradient *g_gradients[MAX_CANVASES][8];
static int g_gradient_count[MAX_CANVASES];

// The runtime spells these two as bare comparisons; the handlers below read
// better with the names the rest of the tree uses.
static bool is_undefined(Value v) { return v == V_UNDEF; }
static bool is_null(Value v) { return v == V_NULL; }

static Value img_fail(const char *op, const char *why) {
    char buf[320];
    snprintf(buf, sizeof buf, "%s: %s", op, why);
    tandem_throw(tandem_error_new(buf));
    return V_UNDEF;
}

static Value img_type_error(const char *op, const char *what) {
    char buf[320];
    snprintf(buf, sizeof buf, "Type error: %s %s", op, what);
    tandem_throw(tandem_error_new(buf));
    return V_UNDEF;
}

static Image *image_of(Value v, const char *op) {
    if (!is_num(v)) {
        img_type_error(op, "expects an image handle");
        return NULL;
    }
    double d = to_double(v);
    int h = (d >= 1 && d <= MAX_IMAGES) ? (int)d : 0;
    if (h == 0 || (double)h != d || !g_images[h - 1]) {
        img_type_error(op, "got a handle that is not an open image");
        return NULL;
    }
    return g_images[h - 1];
}

static Canvas *canvas_of(Value v, const char *op, int *index_out) {
    if (!is_num(v)) {
        img_type_error(op, "expects a canvas handle");
        return NULL;
    }
    double d = to_double(v);
    int h = (d >= 1 && d <= MAX_CANVASES) ? (int)d : 0;
    if (h == 0 || (double)h != d || !g_canvases[h - 1]) {
        img_type_error(op, "got a handle that is not an open canvas");
        return NULL;
    }
    if (index_out) *index_out = h - 1;
    return g_canvases[h - 1];
}

static Font *font_of(Value v, const char *op) {
    if (!is_num(v)) {
        img_type_error(op, "expects a font handle");
        return NULL;
    }
    double d = to_double(v);
    int h = (d >= 1 && d <= MAX_FONTS) ? (int)d : 0;
    if (h == 0 || (double)h != d || !g_fonts[h - 1]) {
        img_type_error(op, "got a handle that is not a loaded font");
        return NULL;
    }
    return g_fonts[h - 1];
}

static double num(Value v, double dflt, const char *op) {
    if (is_undefined(v)) return dflt;
    if (!is_num(v)) {
        img_type_error(op, "expects a number");
        return dflt;
    }
    return to_double(v);
}

static int int_arg(Value v, int dflt, const char *op) {
    if (is_undefined(v)) return dflt;
    return (int)num(v, (double)dflt, op);
}

static Value str_arg(Value v, const char *dflt, const char *op) {
    if (is_undefined(v) || is_null(v)) return tandem_str_new(dflt, strlen(dflt));
    if (!is_str(v)) {
        img_type_error(op, "expects a string");
        return V_UNDEF;
    }
    return v;
}

static void str_copy(Value v, char *dst, size_t cap) {
    if (!is_str(v)) {
        dst[0] = 0;
        return;
    }
    Str *s = as_str(v);
    size_t n = s->len < cap - 1 ? s->len : cap - 1;
    memcpy(dst, s->data, n);
    dst[n] = 0;
}

// Reads a list of numbers from an array argument, for the calls whose
// parameter count exceeds the six-value calling convention.
static bool num_list(Value v, double *out, int count) {
    if (!is_arr(v)) return false;
    if ((int)tandem_array_length(v) < count) return false;
    for (int i = 0; i < count; i++) {
        Value e = tandem_array_get(v, (double)i);
        if (!is_num(e)) return false;
        out[i] = to_double(e);
    }
    return true;
}

static Value new_image_handle(Image *im) {
    if (!im) return V_UNDEF;
    for (int i = 0; i < MAX_IMAGES; i++) {
        if (!g_images[i]) {
            g_images[i] = im;
            return from_double((double)(i + 1));
        }
    }
    img_free(im);
    return img_fail("image", "no free image handles (256 are open)");
}

static Value new_canvas_handle(Canvas *c) {
    if (!c) return V_UNDEF;
    for (int i = 0; i < MAX_CANVASES; i++) {
        if (!g_canvases[i]) {
            g_canvases[i] = c;
            g_gradient_count[i] = 0;
            return from_double((double)(i + 1));
        }
    }
    canvas_free(c);
    return img_fail("canvas", "no free canvas handles");
}

static Value new_font_handle(Font *f, const char *path) {
    for (int i = 0; i < MAX_FONTS; i++) {
        if (!g_fonts[i]) {
            g_fonts[i] = f;
            snprintf(g_font_paths[i], sizeof g_font_paths[i], "%s", path ? path : "");
            return from_double((double)(i + 1));
        }
    }
    font_free(f);
    return img_fail("canvas", "no free font handles");
}

static unsigned char *read_file(const char *path, size_t *len, char *err, size_t errcap) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        snprintf(err, errcap, "cannot open %s", path);
        return NULL;
    }
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    if (n < 0) {
        fclose(fp);
        snprintf(err, errcap, "cannot size %s", path);
        return NULL;
    }
    rewind(fp);
    unsigned char *buf = (unsigned char *)malloc((size_t)n + 1);
    if (!buf) {
        fclose(fp);
        snprintf(err, errcap, "out of memory reading %s", path);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)n, fp);
    fclose(fp);
    if (got != (size_t)n) {
        free(buf);
        snprintf(err, errcap, "short read on %s", path);
        return NULL;
    }
    buf[got] = 0;
    *len = got;
    return buf;
}

// ---- format sniffing ----------------------------------------------------

typedef enum { FMT_UNKNOWN = 0, FMT_PNG, FMT_JPEG, FMT_GIF, FMT_WEBP, FMT_BMP } ImgFormat;

static ImgFormat sniff(const unsigned char *d, size_t n) {
    if (n >= 8 && memcmp(d, "\x89PNG\r\n\x1a\n", 8) == 0) return FMT_PNG;
    if (n >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return FMT_JPEG;
    if (n >= 6 && (memcmp(d, "GIF87a", 6) == 0 || memcmp(d, "GIF89a", 6) == 0)) return FMT_GIF;
    if (n >= 12 && memcmp(d, "RIFF", 4) == 0 && memcmp(d + 8, "WEBP", 4) == 0) return FMT_WEBP;
    if (n >= 2 && d[0] == 'B' && d[1] == 'M') return FMT_BMP;
    return FMT_UNKNOWN;
}

static const char *format_name(ImgFormat f) {
    switch (f) {
        case FMT_PNG: return "png";
        case FMT_JPEG: return "jpeg";
        case FMT_GIF: return "gif";
        case FMT_WEBP: return "webp";
        case FMT_BMP: return "bmp";
        default: return "unknown";
    }
}

// Decodes with the codec the magic bytes name. WebP and BMP are refused in a
// sentence rather than silently mis-decoded: there is no detection without a
// decoder to back it.
static Image *decode_bytes(const unsigned char *data, size_t len, const char *op,
                           char *why, size_t whycap) {
    ImgErr err;
    memset(&err, 0, sizeof err);
    ImgFormat f = sniff(data, len);
    Image *im = NULL;
    switch (f) {
        case FMT_PNG:
            im = img_png_decode(data, len, &err);
            break;
        case FMT_JPEG:
            im = img_jpeg_decode(data, len, &err);
            break;
        case FMT_GIF:
            im = img_gif_decode(data, len, &err);
            break;
        case FMT_WEBP:
            snprintf(why, whycap, "%s: WebP is recognised but not decoded in this tree", op);
            return NULL;
        case FMT_BMP:
            snprintf(why, whycap, "%s: BMP is recognised but not decoded in this tree", op);
            return NULL;
        default:
            snprintf(why, whycap, "%s: the bytes are not a PNG, JPEG or GIF", op);
            return NULL;
    }
    if (!im) {
        snprintf(why, whycap, "%s: %s", op, err.msg[0] ? err.msg : "decode failed");
        return NULL;
    }
    return im;
}

// ---- image namespace ----------------------------------------------------

static Value image_decode(Value bytes) {
    if (!is_str(bytes)) return img_type_error("image.decode", "expects a string of bytes");
    Str *s = as_str(bytes);
    char why[256];
    Image *im = decode_bytes((const unsigned char *)s->data, s->len, "image.decode", why,
                             sizeof why);
    if (!im) return img_fail(why, "");
    return new_image_handle(im);
}

static Value image_decode_file(Value pathv) {
    if (!is_str(pathv)) return img_type_error("image.decodeFile", "expects a path string");
    char path[1024];
    str_copy(pathv, path, sizeof path);
    size_t len = 0;
    char err[256];
    unsigned char *buf = read_file(path, &len, err, sizeof err);
    if (!buf) return img_fail("image.decodeFile", err);
    char why[256];
    Image *im = decode_bytes(buf, len, "image.decodeFile", why, sizeof why);
    free(buf);
    if (!im) return img_fail(why, "");
    return new_image_handle(im);
}

static Value image_format(Value bytes) {
    if (!is_str(bytes)) return img_type_error("image.format", "expects a string of bytes");
    Str *s = as_str(bytes);
    const char *name = format_name(sniff((const unsigned char *)s->data, s->len));
    return tandem_str_new(name, strlen(name));
}

static Value image_info(Value bytes) {
    if (!is_str(bytes)) return img_type_error("image.info", "expects a string of bytes");
    Str *s = as_str(bytes);
    const unsigned char *d = (const unsigned char *)s->data;
    size_t n = s->len;
    ImgFormat f = sniff(d, n);
    int w = 0, h = 0;
    if (f == FMT_PNG && n >= 24) {
        w = ((int)d[16] << 24) | ((int)d[17] << 16) | ((int)d[18] << 8) | d[19];
        h = ((int)d[20] << 24) | ((int)d[21] << 16) | ((int)d[22] << 8) | d[23];
    } else if (f == FMT_GIF && n >= 10) {
        w = d[6] | (d[7] << 8);
        h = d[8] | (d[9] << 8);
    } else if (f == FMT_JPEG) {
        size_t i = 2;
        while (i + 9 < n) {
            if (d[i] != 0xFF) {
                i++;
                continue;
            }
            unsigned m = d[i + 1];
            if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7)) {
                i += 2;
                continue;
            }
            if (m == 0xC0 || m == 0xC1 || m == 0xC2) {
                h = (d[i + 5] << 8) | d[i + 6];
                w = (d[i + 7] << 8) | d[i + 8];
                break;
            }
            size_t seglen = ((size_t)d[i + 2] << 8) | d[i + 3];
            if (seglen < 2) break;
            i += 2 + seglen;
        }
    }
    Value obj = tandem_objmap_new();
    const char *name = format_name(f);
    tandem_objmap_set(obj, "format", tandem_str_new(name, strlen(name)));
    tandem_objmap_set(obj, "width", from_double((double)w));
    tandem_objmap_set(obj, "height", from_double((double)h));
    return obj;
}

static Value image_size(Value hv) {
    Image *im = image_of(hv, "image.size");
    if (!im) return V_UNDEF;
    Value arr = tandem_array_new(2);
    tandem_array_push(arr, from_double((double)im->w));
    tandem_array_push(arr, from_double((double)im->h));
    return arr;
}

static Value image_width(Value hv) {
    Image *im = image_of(hv, "image.width");
    if (!im) return V_UNDEF;
    return from_double((double)im->w);
}

static Value image_height(Value hv) {
    Image *im = image_of(hv, "image.height");
    if (!im) return V_UNDEF;
    return from_double((double)im->h);
}

static Value image_create(Value wv, Value hv) {
    int w = int_arg(wv, 0, "image.create");
    int h = int_arg(hv, 0, "image.create");
    ImgErr err;
    if (!img_alloc_ok(w, h, &err)) return img_fail("image.create", err.msg);
    Image *im = img_new(w, h);
    if (!im) return img_fail("image.create", "out of memory");
    return new_image_handle(im);
}

static Value image_from_rgba(Value wv, Value hv, Value bytes) {
    int w = int_arg(wv, 0, "image.fromRGBA");
    int h = int_arg(hv, 0, "image.fromRGBA");
    if (!is_str(bytes)) return img_type_error("image.fromRGBA", "expects a string of bytes");
    Str *s = as_str(bytes);
    ImgErr err;
    if (!img_alloc_ok(w, h, &err)) return img_fail("image.fromRGBA", err.msg);
    if (s->len != (size_t)w * (size_t)h * 4)
        return img_fail("image.fromRGBA", "the byte count is not width * height * 4");
    Image *im = img_new(w, h);
    if (!im) return img_fail("image.fromRGBA", "out of memory");
    memcpy(im->px, s->data, s->len);
    return new_image_handle(im);
}

static Value image_to_rgba(Value hv) {
    Image *im = image_of(hv, "image.toRGBA");
    if (!im) return V_UNDEF;
    return tandem_str_new((const char *)im->px, (size_t)im->w * (size_t)im->h * 4);
}

static Value image_get_pixel(Value hv, Value xv, Value yv) {
    Image *im = image_of(hv, "image.getPixel");
    if (!im) return V_UNDEF;
    int x = int_arg(xv, 0, "image.getPixel"), y = int_arg(yv, 0, "image.getPixel");
    if (x < 0 || y < 0 || x >= im->w || y >= im->h)
        return img_fail("image.getPixel", "the pixel is outside the image");
    Value arr = tandem_array_new(4);
    const unsigned char *p = im->px + ((size_t)y * (size_t)im->w + (size_t)x) * 4;
    for (int i = 0; i < 4; i++) tandem_array_push(arr, from_double((double)p[i]));
    return arr;
}

static Value image_set_pixel(Value hv, Value xv, Value yv, Value rg) {
    Image *im = image_of(hv, "image.setPixel");
    if (!im) return V_UNDEF;
    int x = int_arg(xv, 0, "image.setPixel"), y = int_arg(yv, 0, "image.setPixel");
    if (x < 0 || y < 0 || x >= im->w || y >= im->h)
        return img_fail("image.setPixel", "the pixel is outside the image");
    // The colour is [r, g, b] or [r, g, b, a]: four numbers plus the handle
    // would be a seventh argument, which this calling convention does not carry.
    if (!is_arr(rg) || tandem_array_length(rg) < 3)
        return img_type_error("image.setPixel", "expects [r, g, b] or [r, g, b, a]");
    int r = (int)num(tandem_array_get(rg, 0), 0, "image.setPixel");
    int g = (int)num(tandem_array_get(rg, 1), 0, "image.setPixel");
    int b = (int)num(tandem_array_get(rg, 2), 0, "image.setPixel");
    int a = tandem_array_length(rg) > 3 ? (int)num(tandem_array_get(rg, 3), 255, "image.setPixel") : 255;
    unsigned char *p = im->px + ((size_t)y * (size_t)im->w + (size_t)x) * 4;
    p[0] = (unsigned char)(r < 0 ? 0 : r > 255 ? 255 : r);
    p[1] = (unsigned char)(g < 0 ? 0 : g > 255 ? 255 : g);
    p[2] = (unsigned char)(b < 0 ? 0 : b > 255 ? 255 : b);
    p[3] = (unsigned char)(a < 0 ? 0 : a > 255 ? 255 : a);
    return V_UNDEF;
}

static Value image_fill(Value hv, Value rv, Value gv, Value bv, Value av) {
    Image *im = image_of(hv, "image.fill");
    if (!im) return V_UNDEF;
    int r = (int)num(rv, 0, "image.fill"), g = (int)num(gv, 0, "image.fill");
    int b = (int)num(bv, 0, "image.fill"), a = (int)num(av, 255, "image.fill");
    img_fill(im, (unsigned char)(r < 0 ? 0 : r > 255 ? 255 : r),
             (unsigned char)(g < 0 ? 0 : g > 255 ? 255 : g),
             (unsigned char)(b < 0 ? 0 : b > 255 ? 255 : b),
             (unsigned char)(a < 0 ? 0 : a > 255 ? 255 : a));
    return V_UNDEF;
}

static Value image_resize(Value hv, Value wv, Value hv2, Value filterv) {
    Image *im = image_of(hv, "image.resize");
    if (!im) return V_UNDEF;
    int w = int_arg(wv, 0, "image.resize");
    int h = int_arg(hv2, 0, "image.resize");
    ImgFilter filter = IMG_FILTER_LANCZOS;
    if (!is_undefined(filterv)) {
        char name[32];
        if (!is_str(filterv)) return img_type_error("image.resize", "expects a filter name");
        str_copy(filterv, name, sizeof name);
        if (strcmp(name, "box") == 0) filter = IMG_FILTER_BOX;
        else if (strcmp(name, "bilinear") == 0) filter = IMG_FILTER_BILINEAR;
        else if (strcmp(name, "lanczos") == 0 || strcmp(name, "lanczos3") == 0)
            filter = IMG_FILTER_LANCZOS;
        else return img_fail("image.resize", "the filter is one of box, bilinear, lanczos");
    }
    ImgErr err;
    Image *out = img_resize(im, w, h, filter, &err);
    if (!out) return img_fail("image.resize", err.msg);
    return new_image_handle(out);
}

static Value image_crop(Value hv, Value xv, Value yv, Value wv, Value hv2) {
    Image *im = image_of(hv, "image.crop");
    if (!im) return V_UNDEF;
    int x = int_arg(xv, 0, "image.crop"), y = int_arg(yv, 0, "image.crop");
    int w = int_arg(wv, 0, "image.crop"), h = int_arg(hv2, 0, "image.crop");
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > im->w || y + h > im->h)
        return img_fail("image.crop", "the rectangle is not inside the image");
    Image *out = img_new(w, h);
    if (!out) return img_fail("image.crop", "out of memory");
    for (int row = 0; row < h; row++)
        memcpy(out->px + (size_t)row * (size_t)w * 4,
               im->px + ((size_t)(y + row) * (size_t)im->w + (size_t)x) * 4, (size_t)w * 4);
    return new_image_handle(out);
}

static Value image_encode(Value hv, Value fmtv, Value qualityv, Value subsamplev,
                          Value orientv) {
    Image *im = image_of(hv, "image.encode");
    if (!im) return V_UNDEF;
    if (!is_str(fmtv)) return img_type_error("image.encode", "expects a format name");
    char fmt[32];
    str_copy(fmtv, fmt, sizeof fmt);
    ImgErr err;
    unsigned char *out = NULL;
    size_t olen = 0;
    if (strcmp(fmt, "png") == 0) {
        int level = int_arg(qualityv, 6, "image.encode");
        out = img_png_encode(im, level, &olen, &err);
    } else if (strcmp(fmt, "jpeg") == 0 || strcmp(fmt, "jpg") == 0) {
        int quality = int_arg(qualityv, 85, "image.encode");
        int subsample = int_arg(subsamplev, 2, "image.encode");
        int orientation = int_arg(orientv, 0, "image.encode");
        if (subsample != 1 && subsample != 2)
            return img_fail("image.encode", "the subsampling is 1 (4:4:4) or 2 (4:2:0)");
        out = img_jpeg_encode(im, quality, subsample, orientation, &olen, &err);
    } else if (strcmp(fmt, "gif") == 0) {
        out = img_gif_encode(im, &olen, &err);
    } else {
        return img_fail("image.encode", "the format is one of png, jpeg or gif");
    }
    if (!out) return img_fail("image.encode", err.msg);
    Value res = tandem_str_new((const char *)out, olen);
    free(out);
    return res;
}

static Value image_save(Value hv, Value pathv, Value fmtv, Value qualityv) {
    Image *im = image_of(hv, "image.save");
    if (!im) return V_UNDEF;
    if (!is_str(pathv)) return img_type_error("image.save", "expects a path string");
    char path[1024];
    str_copy(pathv, path, sizeof path);
    char fmt[32];
    if (is_str(fmtv)) {
        str_copy(fmtv, fmt, sizeof fmt);
    } else {
        const char *dot = strrchr(path, '.');
        snprintf(fmt, sizeof fmt, "%s", dot ? dot + 1 : "png");
    }
    Value enc = image_encode(hv, tandem_str_new(fmt, strlen(fmt)), qualityv, V_UNDEF, V_UNDEF);
    if (!is_str(enc)) return V_UNDEF;
    Str *s = as_str(enc);
    FILE *fp = fopen(path, "wb");
    if (!fp) return img_fail("image.save", "the file could not be opened for writing");
    size_t wrote = fwrite(s->data, 1, s->len, fp);
    fclose(fp);
    if (wrote != s->len) return img_fail("image.save", "the write did not complete");
    return from_double((double)s->len);
}

// ---- canvas namespace ---------------------------------------------------

static Value canvas_create(Value wv, Value hv) {
    int w = int_arg(wv, 0, "canvas.new");
    int h = int_arg(hv, 0, "canvas.new");
    if (w <= 0 || h <= 0) return img_fail("canvas.new", "a canvas needs a positive size");
    if ((size_t)w * (size_t)h > IMG_MAX_PIXELS)
        return img_fail("canvas.new", "the canvas is larger than the image limit");
    Canvas *c = canvas_new(w, h);
    if (!c) return img_fail("canvas.new", "out of memory for the canvas");
    return new_canvas_handle(c);
}

static Value canvas_dim(Value hv, bool width) {
    int idx = 0;
    Canvas *c = canvas_of(hv, width ? "canvas.width" : "canvas.height", &idx);
    if (!c) return V_UNDEF;
    return from_double((double)(width ? canvas_width(c) : canvas_height(c)));
}

static Value canvas_to_image_fn(Value hv) {
    Canvas *c = canvas_of(hv, "canvas.toImage", NULL);
    if (!c) return V_UNDEF;
    Image *im = canvas_to_image(c);
    if (!im) return img_fail("canvas.toImage", "out of memory");
    return new_image_handle(im);
}

static Value canvas_encode_fn(Value hv, Value fmtv, Value qualityv) {
    Canvas *c = canvas_of(hv, "canvas.encode", NULL);
    if (!c) return V_UNDEF;
    Image *im = canvas_to_image(c);
    if (!im) return img_fail("canvas.encode", "out of memory");
    Value h = new_image_handle(im);
    if (!is_str(h)) return h;
    return image_encode(h, fmtv, qualityv, V_UNDEF, V_UNDEF);
}

static Value canvas_pixel_get(Value hv, Value xv, Value yv) {
    Canvas *c = canvas_of(hv, "canvas.getPixel", NULL);
    if (!c) return V_UNDEF;
    int x = int_arg(xv, 0, "canvas.getPixel"), y = int_arg(yv, 0, "canvas.getPixel");
    if (x < 0 || y < 0 || x >= canvas_width(c) || y >= canvas_height(c))
        return img_fail("canvas.getPixel", "the pixel is outside the canvas");
    unsigned char px[4];
    canvas_get_pixel(c, x, y, px);
    Value arr = tandem_array_new(4);
    for (int i = 0; i < 4; i++) tandem_array_push(arr, from_double((double)px[i]));
    return arr;
}

static Value canvas_pixel_set(Value hv, Value xv, Value yv, Value rg) {
    Canvas *c = canvas_of(hv, "canvas.setPixel", NULL);
    if (!c) return V_UNDEF;
    int x = int_arg(xv, 0, "canvas.setPixel"), y = int_arg(yv, 0, "canvas.setPixel");
    if (x < 0 || y < 0 || x >= canvas_width(c) || y >= canvas_height(c))
        return img_fail("canvas.setPixel", "the pixel is outside the canvas");
    if (!is_arr(rg) || tandem_array_length(rg) < 3)
        return img_type_error("canvas.setPixel", "expects [r, g, b] or [r, g, b, a]");
    int r = (int)num(tandem_array_get(rg, 0), 0, "canvas.setPixel");
    int g = (int)num(tandem_array_get(rg, 1), 0, "canvas.setPixel");
    int b = (int)num(tandem_array_get(rg, 2), 0, "canvas.setPixel");
    int a = tandem_array_length(rg) > 3 ? (int)num(tandem_array_get(rg, 3), 255, "canvas.setPixel") : 255;
    canvas_set_pixel(c, x, y, (unsigned char)(r < 0 ? 0 : r > 255 ? 255 : r),
                     (unsigned char)(g < 0 ? 0 : g > 255 ? 255 : g),
                     (unsigned char)(b < 0 ? 0 : b > 255 ? 255 : b),
                     (unsigned char)(a < 0 ? 0 : a > 255 ? 255 : a));
    return V_UNDEF;
}

static Value canvas_color(Value hv, Value rv, Value gv, Value bv, Value av, bool fill) {
    int idx = 0;
    Canvas *c = canvas_of(hv, fill ? "canvas.setFill" : "canvas.setStroke", &idx);
    if (!c) return V_UNDEF;
    float r = (float)num(rv, 0, "canvas.setFill") / 255.0f;
    float g = (float)num(gv, 0, "canvas.setFill") / 255.0f;
    float b = (float)num(bv, 0, "canvas.setFill") / 255.0f;
    float a = (float)num(av, 255, "canvas.setFill") / 255.0f;
    if (fill) canvas_set_fill(c, r, g, b, a);
    else canvas_set_stroke(c, r, g, b, a);
    return V_UNDEF;
}

// stops is an array of [offset, r, g, b, a] rows, or an array of flat numbers.
static bool parse_stops(Canvas *c, int canvas_index, Value stops, Gradient *g, const char *op) {
    if (!is_arr(stops)) {
        img_type_error(op, "expects an array of stops");
        return false;
    }
    Arr *arr = as_arr(stops);
    size_t n = (size_t)tandem_array_length(stops);
    for (size_t i = 0; i < n; i++) {
        Value row = tandem_array_get(stops, (double)i);
        if (is_arr(row)) {
            double off = to_double(tandem_array_get(row, 0));
            double r = to_double(tandem_array_get(row, 1));
            double gg = to_double(tandem_array_get(row, 2));
            double b = to_double(tandem_array_get(row, 3));
            double a = tandem_array_length(row) > 4 ? to_double(tandem_array_get(row, 4)) : 255.0;
            gradient_add_stop(g, (float)off, (float)r / 255.0f, (float)gg / 255.0f,
                              (float)b / 255.0f, (float)a / 255.0f);
        } else {
            // Flat rows of five.
            if (i + 4 >= n) break;
            double off = to_double(tandem_array_get(stops, (double)i));
            double r = to_double(tandem_array_get(stops, (double)(i + 1)));
            double gg = to_double(tandem_array_get(stops, (double)(i + 2)));
            double b = to_double(tandem_array_get(stops, (double)(i + 3)));
            double a = to_double(tandem_array_get(stops, (double)(i + 4)));
            gradient_add_stop(g, (float)off, (float)r / 255.0f, (float)gg / 255.0f,
                              (float)b / 255.0f, (float)a / 255.0f);
            i += 4;
        }
    }
    (void)c;
    (void)canvas_index;
    (void)arr;
    return true;
}

static void store_gradient(Canvas *c, int idx, Gradient *g) {
    if (!g) return;
    if (g_gradient_count[idx] < 8) {
        g_gradients[idx][g_gradient_count[idx]++] = g;
    } else {
        // Replace the oldest rather than leak it: a canvas that sets more than
        // eight gradients in a row keeps only what its paints reference, and
        // the paints hold the pointer, so drop the first and shift.
        gradient_free(g_gradients[idx][0]);
        for (int i = 1; i < 8; i++) g_gradients[idx][i - 1] = g_gradients[idx][i];
        g_gradients[idx][7] = g;
    }
    (void)c;
}

static Value canvas_linear_gradient(Value hv, Value x0v, Value y0v, Value x1v, Value y1v,
                                    Value stops) {
    int idx = 0;
    Canvas *c = canvas_of(hv, "canvas.linearGradient", &idx);
    if (!c) return V_UNDEF;
    Gradient *g = gradient_linear((float)num(x0v, 0, "canvas.linearGradient"),
                                  (float)num(y0v, 0, "canvas.linearGradient"),
                                  (float)num(x1v, 0, "canvas.linearGradient"),
                                  (float)num(y1v, 0, "canvas.linearGradient"));
    if (!g) return img_fail("canvas.linearGradient", "out of memory");
    if (!parse_stops(c, idx, stops, g, "canvas.linearGradient")) {
        gradient_free(g);
        return V_UNDEF;
    }
    store_gradient(c, idx, g);
    canvas_set_fill_gradient(c, g);
    return V_UNDEF;
}

// A radial gradient centred on (x, y) running from radius r0 to r1: the outer
// circle shares the centre, which is what a glow or a spotlight uses and what
// fits in the six-value call.
static Value canvas_radial_gradient(Value hv, Value x0v, Value y0v, Value r0v, Value r1v,
                                    Value stops) {
    int idx = 0;
    Canvas *c = canvas_of(hv, "canvas.radialGradient", &idx);
    if (!c) return V_UNDEF;
    float cx = (float)num(x0v, 0, "canvas.radialGradient");
    float cy = (float)num(y0v, 0, "canvas.radialGradient");
    Gradient *g = gradient_radial(cx, cy, (float)num(r0v, 0, "canvas.radialGradient"), cx, cy,
                                  (float)num(r1v, 0, "canvas.radialGradient"));
    if (!g) return img_fail("canvas.radialGradient", "out of memory");
    if (!parse_stops(c, idx, stops, g, "canvas.radialGradient")) {
        gradient_free(g);
        return V_UNDEF;
    }
    store_gradient(c, idx, g);
    canvas_set_fill_gradient(c, g);
    return V_UNDEF;
}

static Value canvas_load_font(Value namev) {
    char path[1024];
    char err[256];
    const char *chosen = NULL;
    if (is_undefined(namev) || is_null(namev)) {
        chosen = font_default_path();
        if (!chosen) return img_fail("canvas.loadFont", "no system font was found");
    } else {
        if (!is_str(namev)) return img_type_error("canvas.loadFont", "expects a path or family name");
        str_copy(namev, path, sizeof path);
        if (strchr(path, '/')) {
            chosen = path;
        } else {
            const char *found = font_find_family(path);
            if (!found)
                return img_fail("canvas.loadFont",
                                "no installed font carries that family name (see canvas.fonts)");
            snprintf(path, sizeof path, "%s", found);
            chosen = path;
        }
    }
    size_t len = 0;
    unsigned char *buf = read_file(chosen, &len, err, sizeof err);
    if (!buf) return img_fail("canvas.loadFont", err);
    Font *f = font_load(buf, len);
    free(buf);
    if (!f) return img_fail("canvas.loadFont", "the file is not a font this reader understands");
    return new_font_handle(f, chosen);
}

static Value canvas_font_info(Value fv) {
    Font *f = font_of(fv, "canvas.fontInfo");
    if (!f) return V_UNDEF;
    Value obj = tandem_objmap_new();
    tandem_objmap_set(obj, "family", tandem_str_new(font_family(f), strlen(font_family(f))));
    tandem_objmap_set(obj, "unitsPerEm", from_double((double)font_units_per_em(f)));
    tandem_objmap_set(obj, "glyphs", from_double((double)font_num_glyphs(f)));
    tandem_objmap_set(obj, "ascender", from_double((double)font_ascender(f)));
    tandem_objmap_set(obj, "descender", from_double((double)font_descender(f)));
    tandem_objmap_set(obj, "cff", from_double(font_is_cff(f) ? 1.0 : 0.0));
    return obj;
}

static Value canvas_fonts(void) {
    int n = font_list_count();
    Value arr = tandem_array_new((size_t)(n > 0 ? n : 1));
    for (int i = 0; i < n; i++) {
        const char *fam = font_list_family(i);
        if (fam) tandem_array_push(arr, tandem_str_new(fam, strlen(fam)));
    }
    return arr;
}

static Value canvas_op_set_font(Value hv, Value fv, Value sizev) {
    Canvas *c = canvas_of(hv, "canvas.setFont", NULL);
    if (!c) return V_UNDEF;
    Font *f = font_of(fv, "canvas.setFont");
    if (!f) return V_UNDEF;
    double size = num(sizev, 16, "canvas.setFont");
    canvas_set_font(c, f, (float)size);
    return V_UNDEF;
}

static Value canvas_text_align(Value hv, Value namev) {
    Canvas *c = canvas_of(hv, "canvas.setTextAlign", NULL);
    if (!c) return V_UNDEF;
    char name[32];
    if (!is_str(namev)) return img_type_error("canvas.setTextAlign", "expects a name");
    str_copy(namev, name, sizeof name);
    if (strcmp(name, "left") == 0) canvas_set_text_align(c, 0);
    else if (strcmp(name, "center") == 0) canvas_set_text_align(c, 1);
    else if (strcmp(name, "right") == 0) canvas_set_text_align(c, 2);
    else return img_fail("canvas.setTextAlign", "the alignment is left, center or right");
    return V_UNDEF;
}

static Value canvas_text_baseline(Value hv, Value namev) {
    Canvas *c = canvas_of(hv, "canvas.setTextBaseline", NULL);
    if (!c) return V_UNDEF;
    char name[32];
    if (!is_str(namev)) return img_type_error("canvas.setTextBaseline", "expects a name");
    str_copy(namev, name, sizeof name);
    if (strcmp(name, "alphabetic") == 0) canvas_set_text_baseline(c, 0);
    else if (strcmp(name, "top") == 0) canvas_set_text_baseline(c, 1);
    else if (strcmp(name, "middle") == 0) canvas_set_text_baseline(c, 2);
    else if (strcmp(name, "bottom") == 0) canvas_set_text_baseline(c, 3);
    else
        return img_fail("canvas.setTextBaseline",
                        "the baseline is alphabetic, top, middle or bottom");
    return V_UNDEF;
}

static Value canvas_op_measure_text(Value hv, Value textv) {
    Canvas *c = canvas_of(hv, "canvas.measureText", NULL);
    if (!c) return V_UNDEF;
    if (!is_str(textv)) return img_type_error("canvas.measureText", "expects a string");
    Str *s = as_str(textv);
    char *text = (char *)malloc(s->len + 1);
    if (!text) return img_fail("canvas.measureText", "out of memory");
    memcpy(text, s->data, s->len);
    text[s->len] = 0;
    double asc = 0, desc = 0;
    double w = canvas_measure_text(c, text, &asc, &desc);
    free(text);
    Value obj = tandem_objmap_new();
    tandem_objmap_set(obj, "width", from_double(w));
    tandem_objmap_set(obj, "ascent", from_double(asc));
    tandem_objmap_set(obj, "descent", from_double(desc));
    return obj;
}

static Value canvas_text_draw(Value hv, Value textv, Value xv, Value yv, bool stroke) {
    Canvas *c = canvas_of(hv, stroke ? "canvas.strokeText" : "canvas.fillText", NULL);
    if (!c) return V_UNDEF;
    if (!is_str(textv)) return img_type_error("canvas.fillText", "expects a string");
    Str *s = as_str(textv);
    char *text = (char *)malloc(s->len + 1);
    if (!text) return img_fail("canvas.fillText", "out of memory");
    memcpy(text, s->data, s->len);
    text[s->len] = 0;
    float x = (float)num(xv, 0, "canvas.fillText"), y = (float)num(yv, 0, "canvas.fillText");
    if (stroke) canvas_stroke_text(c, text, x, y);
    else canvas_fill_text(c, text, x, y);
    free(text);
    return V_UNDEF;
}

// ---- dispatch -----------------------------------------------------------

Value tandem_image_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3,
                          Value a4, Value a5) {
    (void)argc;
    switch (id) {
        case M_IMAGE_DECODE: return image_decode(a0);
        case M_IMAGE_DECODE_FILE: return image_decode_file(a0);
        case M_IMAGE_FORMAT: return image_format(a0);
        case M_IMAGE_INFO: return image_info(a0);
        case M_IMAGE_SIZE: return image_size(a0);
        case M_IMAGE_WIDTH: return image_width(a0);
        case M_IMAGE_HEIGHT: return image_height(a0);
        case M_IMAGE_CREATE: return image_create(a0, a1);
        case M_IMAGE_FROM_RGBA: return image_from_rgba(a0, a1, a2);
        case M_IMAGE_TO_RGBA: return image_to_rgba(a0);
        case M_IMAGE_GET_PIXEL: return image_get_pixel(a0, a1, a2);
        case M_IMAGE_SET_PIXEL: return image_set_pixel(a0, a1, a2, a3);
        case M_IMAGE_FILL: return image_fill(a0, a1, a2, a3, a4);
        case M_IMAGE_RESIZE: return image_resize(a0, a1, a2, a3);
        case M_IMAGE_CROP: return image_crop(a0, a1, a2, a3, a4);
        case M_IMAGE_ENCODE: return image_encode(a0, a1, a2, a3, a4);
        case M_IMAGE_SAVE: return image_save(a0, a1, a2, a3);
        default:
            tandem_panic("Type error: unknown image method", 0, 0);
            return V_UNDEF;
    }
}

Value tandem_canvas_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3,
                           Value a4, Value a5) {
    (void)argc;
    switch (id) {
        case M_CANVAS_NEW: return canvas_create(a0, a1);
        case M_CANVAS_WIDTH: return canvas_dim(a0, true);
        case M_CANVAS_HEIGHT: return canvas_dim(a0, false);
        case M_CANVAS_TO_IMAGE: return canvas_to_image_fn(a0);
        case M_CANVAS_ENCODE: return canvas_encode_fn(a0, a1, a2);
        case M_CANVAS_GET_PIXEL: return canvas_pixel_get(a0, a1, a2);
        case M_CANVAS_SET_PIXEL: return canvas_pixel_set(a0, a1, a2, a3);
        case M_CANVAS_SAVE: {
            Canvas *c = canvas_of(a0, "canvas.save", NULL);
            if (c) canvas_save(c);
            return V_UNDEF;
        }
        case M_CANVAS_RESTORE: {
            Canvas *c = canvas_of(a0, "canvas.restore", NULL);
            if (c) canvas_restore(c);
            return V_UNDEF;
        }
        case M_CANVAS_TRANSLATE: {
            Canvas *c = canvas_of(a0, "canvas.translate", NULL);
            if (c) canvas_translate(c, (float)num(a1, 0, "canvas.translate"),
                                    (float)num(a2, 0, "canvas.translate"));
            return V_UNDEF;
        }
        case M_CANVAS_SCALE: {
            Canvas *c = canvas_of(a0, "canvas.scale", NULL);
            if (c) canvas_scale(c, (float)num(a1, 1, "canvas.scale"),
                                (float)num(a2, 1, "canvas.scale"));
            return V_UNDEF;
        }
        case M_CANVAS_ROTATE: {
            Canvas *c = canvas_of(a0, "canvas.rotate", NULL);
            if (c) canvas_rotate(c, (float)num(a1, 0, "canvas.rotate"));
            return V_UNDEF;
        }
        case M_CANVAS_TRANSFORM: {
            Canvas *c = canvas_of(a0, "canvas.transform", NULL);
            if (!c) return V_UNDEF;
            double m[6];
            if (!num_list(a1, m, 6))
                return img_type_error("canvas.transform", "expects [a, b, c, d, e, f]");
            canvas_transform(c, (float)m[0], (float)m[1], (float)m[2], (float)m[3], (float)m[4],
                             (float)m[5]);
            return V_UNDEF;
        }
        case M_CANVAS_SET_TRANSFORM: {
            Canvas *c = canvas_of(a0, "canvas.setTransform", NULL);
            if (!c) return V_UNDEF;
            double m[6];
            if (!num_list(a1, m, 6))
                return img_type_error("canvas.setTransform", "expects [a, b, c, d, e, f]");
            canvas_set_transform(c, (float)m[0], (float)m[1], (float)m[2], (float)m[3], (float)m[4],
                                 (float)m[5]);
            return V_UNDEF;
        }
        case M_CANVAS_SET_FILL: return canvas_color(a0, a1, a2, a3, a4, true);
        case M_CANVAS_SET_STROKE: return canvas_color(a0, a1, a2, a3, a4, false);
        case M_CANVAS_LINEAR_GRADIENT: return canvas_linear_gradient(a0, a1, a2, a3, a4, a5);
        case M_CANVAS_RADIAL_GRADIENT: return canvas_radial_gradient(a0, a1, a2, a3, a4, a5);
        case M_CANVAS_SET_LINE_WIDTH: {
            Canvas *c = canvas_of(a0, "canvas.setLineWidth", NULL);
            if (c) canvas_set_line_width(c, (float)num(a1, 1, "canvas.setLineWidth"));
            return V_UNDEF;
        }
        case M_CANVAS_SET_LINE_JOIN: {
            Canvas *c = canvas_of(a0, "canvas.setLineJoin", NULL);
            if (!c) return V_UNDEF;
            char name[24];
            if (!is_str(a1)) return img_type_error("canvas.setLineJoin", "expects a name");
            str_copy(a1, name, sizeof name);
            if (strcmp(name, "miter") == 0) canvas_set_line_join(c, 0);
            else if (strcmp(name, "round") == 0) canvas_set_line_join(c, 1);
            else if (strcmp(name, "bevel") == 0) canvas_set_line_join(c, 2);
            else return img_fail("canvas.setLineJoin", "the join is miter, round or bevel");
            return V_UNDEF;
        }
        case M_CANVAS_SET_LINE_CAP: {
            Canvas *c = canvas_of(a0, "canvas.setLineCap", NULL);
            if (!c) return V_UNDEF;
            char name[24];
            if (!is_str(a1)) return img_type_error("canvas.setLineCap", "expects a name");
            str_copy(a1, name, sizeof name);
            if (strcmp(name, "butt") == 0) canvas_set_line_cap(c, 0);
            else if (strcmp(name, "round") == 0) canvas_set_line_cap(c, 1);
            else if (strcmp(name, "square") == 0) canvas_set_line_cap(c, 2);
            else return img_fail("canvas.setLineCap", "the cap is butt, round or square");
            return V_UNDEF;
        }
        case M_CANVAS_SET_MITER_LIMIT: {
            Canvas *c = canvas_of(a0, "canvas.setMiterLimit", NULL);
            if (c) canvas_set_miter_limit(c, (float)num(a1, 10, "canvas.setMiterLimit"));
            return V_UNDEF;
        }
        case M_CANVAS_SET_GLOBAL_ALPHA: {
            Canvas *c = canvas_of(a0, "canvas.setGlobalAlpha", NULL);
            if (c) canvas_set_global_alpha(c, (float)num(a1, 1, "canvas.setGlobalAlpha"));
            return V_UNDEF;
        }
        case M_CANVAS_BEGIN_PATH: {
            Canvas *c = canvas_of(a0, "canvas.beginPath", NULL);
            if (c) canvas_begin_path(c);
            return V_UNDEF;
        }
        case M_CANVAS_MOVE_TO: {
            Canvas *c = canvas_of(a0, "canvas.moveTo", NULL);
            if (c) canvas_move_to(c, (float)num(a1, 0, "canvas.moveTo"),
                                  (float)num(a2, 0, "canvas.moveTo"));
            return V_UNDEF;
        }
        case M_CANVAS_LINE_TO: {
            Canvas *c = canvas_of(a0, "canvas.lineTo", NULL);
            if (c) canvas_line_to(c, (float)num(a1, 0, "canvas.lineTo"),
                                  (float)num(a2, 0, "canvas.lineTo"));
            return V_UNDEF;
        }
        case M_CANVAS_QUAD_TO: {
            Canvas *c = canvas_of(a0, "canvas.quadTo", NULL);
            if (c)
                canvas_quad_to(c, (float)num(a1, 0, "canvas.quadTo"),
                               (float)num(a2, 0, "canvas.quadTo"),
                               (float)num(a3, 0, "canvas.quadTo"),
                               (float)num(a4, 0, "canvas.quadTo"));
            return V_UNDEF;
        }
        case M_CANVAS_CUBIC_TO: {
            Canvas *c = canvas_of(a0, "canvas.cubicTo", NULL);
            if (!c) return V_UNDEF;
            double p[6];
            if (!num_list(a1, p, 6))
                return img_type_error("canvas.cubicTo", "expects [cx1, cy1, cx2, cy2, x, y]");
            canvas_cubic_to(c, (float)p[0], (float)p[1], (float)p[2], (float)p[3], (float)p[4],
                            (float)p[5]);
            return V_UNDEF;
        }
        case M_CANVAS_ARC: {
            Canvas *c = canvas_of(a0, "canvas.arc", NULL);
            if (c)
                canvas_arc(c, (float)num(a1, 0, "canvas.arc"), (float)num(a2, 0, "canvas.arc"),
                           (float)num(a3, 0, "canvas.arc"), (float)num(a4, 0, "canvas.arc"),
                           (float)num(a5, 6.2831853, "canvas.arc"), 0);
            return V_UNDEF;
        }
        case M_CANVAS_ELLIPSE: {
            Canvas *c = canvas_of(a0, "canvas.ellipse", NULL);
            if (c)
                canvas_ellipse(c, (float)num(a1, 0, "canvas.ellipse"),
                               (float)num(a2, 0, "canvas.ellipse"),
                               (float)num(a3, 1, "canvas.ellipse"),
                               (float)num(a4, 1, "canvas.ellipse"),
                               (float)num(a5, 0, "canvas.ellipse"), 0.0f, 6.2831853f, 0);
            return V_UNDEF;
        }
        case M_CANVAS_CLOSE_PATH: {
            Canvas *c = canvas_of(a0, "canvas.closePath", NULL);
            if (c) canvas_close_path(c);
            return V_UNDEF;
        }
        case M_CANVAS_RECT: {
            Canvas *c = canvas_of(a0, "canvas.rect", NULL);
            if (c)
                canvas_rect(c, (float)num(a1, 0, "canvas.rect"), (float)num(a2, 0, "canvas.rect"),
                            (float)num(a3, 0, "canvas.rect"), (float)num(a4, 0, "canvas.rect"));
            return V_UNDEF;
        }
        case M_CANVAS_ROUND_RECT: {
            Canvas *c = canvas_of(a0, "canvas.roundRect", NULL);
            if (c)
                canvas_round_rect(c, (float)num(a1, 0, "canvas.roundRect"),
                                  (float)num(a2, 0, "canvas.roundRect"),
                                  (float)num(a3, 0, "canvas.roundRect"),
                                  (float)num(a4, 0, "canvas.roundRect"),
                                  (float)num(a5, 0, "canvas.roundRect"));
            return V_UNDEF;
        }
        case M_CANVAS_FILL: {
            Canvas *c = canvas_of(a0, "canvas.fill", NULL);
            if (c) canvas_fill(c);
            return V_UNDEF;
        }
        case M_CANVAS_STROKE: {
            Canvas *c = canvas_of(a0, "canvas.stroke", NULL);
            if (c) canvas_stroke(c);
            return V_UNDEF;
        }
        case M_CANVAS_CLIP: {
            Canvas *c = canvas_of(a0, "canvas.clip", NULL);
            if (c) canvas_clip(c);
            return V_UNDEF;
        }
        case M_CANVAS_FILL_RECT: {
            Canvas *c = canvas_of(a0, "canvas.fillRect", NULL);
            if (c)
                canvas_fill_rect(c, (float)num(a1, 0, "canvas.fillRect"),
                                 (float)num(a2, 0, "canvas.fillRect"),
                                 (float)num(a3, 0, "canvas.fillRect"),
                                 (float)num(a4, 0, "canvas.fillRect"));
            return V_UNDEF;
        }
        case M_CANVAS_STROKE_RECT: {
            Canvas *c = canvas_of(a0, "canvas.strokeRect", NULL);
            if (c)
                canvas_stroke_rect(c, (float)num(a1, 0, "canvas.strokeRect"),
                                   (float)num(a2, 0, "canvas.strokeRect"),
                                   (float)num(a3, 0, "canvas.strokeRect"),
                                   (float)num(a4, 0, "canvas.strokeRect"));
            return V_UNDEF;
        }
        case M_CANVAS_CLEAR_RECT: {
            Canvas *c = canvas_of(a0, "canvas.clearRect", NULL);
            if (c)
                canvas_clear_rect(c, (float)num(a1, 0, "canvas.clearRect"),
                                  (float)num(a2, 0, "canvas.clearRect"),
                                  (float)num(a3, 0, "canvas.clearRect"),
                                  (float)num(a4, 0, "canvas.clearRect"));
            return V_UNDEF;
        }
        case M_CANVAS_DRAW_IMAGE: {
            Canvas *c = canvas_of(a0, "canvas.drawImage", NULL);
            if (!c) return V_UNDEF;
            Image *im = image_of(a1, "canvas.drawImage");
            if (!im) return V_UNDEF;
            // Blits the whole image into the rectangle (x, y, w, h): four
            // numbers plus the handle and the image is the six the call
            // carries. The rectangle is in the canvas's current transform.
            canvas_draw_image(c, im, 0, 0, (float)im->w, (float)im->h,
                              (float)num(a2, 0, "canvas.drawImage"),
                              (float)num(a3, 0, "canvas.drawImage"),
                              (float)num(a4, (double)im->w, "canvas.drawImage"),
                              (float)num(a5, (double)im->h, "canvas.drawImage"));
            return V_UNDEF;
        }
        case M_CANVAS_LOAD_FONT: return canvas_load_font(a0);
        case M_CANVAS_FONT_INFO: return canvas_font_info(a0);
        case M_CANVAS_FONTS: return canvas_fonts();
        case M_CANVAS_SET_FONT: return canvas_op_set_font(a0, a1, a2);
        case M_CANVAS_SET_TEXT_ALIGN: return canvas_text_align(a0, a1);
        case M_CANVAS_SET_TEXT_BASELINE: return canvas_text_baseline(a0, a1);
        case M_CANVAS_MEASURE_TEXT: return canvas_op_measure_text(a0, a1);
        case M_CANVAS_FILL_TEXT: return canvas_text_draw(a0, a1, a2, a3, false);
        case M_CANVAS_STROKE_TEXT: return canvas_text_draw(a0, a1, a2, a3, true);
        default:
            tandem_panic("Type error: unknown canvas method", 0, 0);
            return V_UNDEF;
    }
}
