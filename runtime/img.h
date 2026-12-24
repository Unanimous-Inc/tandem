// Tandem runtime: the image layer's internal types.
//
// The codecs (png.c, jpeg.c, gif.c), the resampler (resize.c) and the 2D drawing
// layer (canvas.c, font.c) all work on one pixel format: 8-bit RGBA, four bytes
// per pixel, straight (not premultiplied) alpha, rows top to bottom. Every
// decoder produces it and both encoders
// consume it, so a decoded JPEG can be blitted onto a canvas without a
// conversion pass, and a canvas can be written out as a PNG directly.
//
// Nothing here is visible to a tandem program: runtime/image.c owns the handles
// and the namespace, and these are its implementation.
#ifndef TANDEM_IMG_H
#define TANDEM_IMG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int w;
    int h;
    unsigned char *px; // w*h*4 bytes, RGBA, straight alpha
} Image;

// The largest image any decoder will allocate, in pixels. A malformed header
// naming 100000x100000 must be refused rather than attempted: 40 GB of
// allocation is a denial of service, not a decode.
#define IMG_MAX_PIXELS ((size_t)1 << 26) // 67.1 M pixels, 256 MB at RGBA8
#define IMG_MAX_SIDE 65535

typedef struct {
    char msg[200];
} ImgErr;

Image *img_new(int w, int h);
void img_free(Image *im);
bool img_alloc_ok(int w, int h, ImgErr *err);

// ---- codecs -------------------------------------------------------------
//
// Each decoder sniffs nothing: image.c reads the magic bytes and dispatches.
// A decoder returns a new Image on success, or NULL with `err->msg` filled in.

Image *img_png_decode(const unsigned char *data, size_t len, ImgErr *err);
unsigned char *img_png_encode(const Image *im, int level, size_t *out_len, ImgErr *err);

Image *img_jpeg_decode(const unsigned char *data, size_t len, ImgErr *err);
unsigned char *img_jpeg_encode(const Image *im, int quality, int subsample,
                               int orientation, size_t *out_len, ImgErr *err);

Image *img_gif_decode(const unsigned char *data, size_t len, ImgErr *err);
unsigned char *img_gif_encode(const Image *im, size_t *out_len, ImgErr *err);

// The orientation an EXIF APP1 block in a JPEG names (1..8), or 1 when there is
// none. `jpeg_exif_apply` rewrites the pixels so that the image reads the way
// the camera meant it to, which is what every other consumer does.
int jpeg_exif_orientation(const unsigned char *data, size_t len);
void image_orient(Image *im, int orientation);

// ---- resample -----------------------------------------------------------
typedef enum {
    IMG_FILTER_BOX = 0,
    IMG_FILTER_BILINEAR = 1,
    IMG_FILTER_LANCZOS = 2,
} ImgFilter;

Image *img_resize(const Image *src, int dw, int dh, ImgFilter filter, ImgErr *err);

// ---- shared helpers -----------------------------------------------------
void img_fill(Image *im, unsigned char r, unsigned char g, unsigned char b,
              unsigned char a);
// Applies an EXIF orientation to pixel data (1..8; 1 is the identity).

#endif
