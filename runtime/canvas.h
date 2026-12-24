// Tandem runtime: the 2D drawing layer's interface to the image namespace.
#ifndef TANDEM_CANVAS_H
#define TANDEM_CANVAS_H

#include "img.h"
#include "font.h"

typedef struct Canvas Canvas;
typedef struct Gradient Gradient;

Canvas *canvas_new(int w, int h);
void canvas_free(Canvas *c);
int canvas_width(const Canvas *c);
int canvas_height(const Canvas *c);
Image *canvas_to_image(const Canvas *c);

// Pixels in straight RGBA, for tests and for blitting pieces back.
void canvas_set_pixel(Canvas *c, int x, int y, unsigned char r, unsigned char g,
                      unsigned char b, unsigned char a);
void canvas_get_pixel(const Canvas *c, int x, int y, unsigned char out[4]);

// State stack and transforms.
void canvas_save(Canvas *c);
void canvas_restore(Canvas *c);
void canvas_set_transform(Canvas *c, float a, float b, float cc, float d, float e, float f);
void canvas_transform(Canvas *c, float a, float b, float cc, float d, float e, float f);
void canvas_translate(Canvas *c, float tx, float ty);
void canvas_scale(Canvas *c, float sx, float sy);
void canvas_rotate(Canvas *c, float radians);

// Style.
void canvas_set_fill(Canvas *c, float r, float g, float b, float a);
void canvas_set_stroke(Canvas *c, float r, float g, float b, float a);
void canvas_set_line_width(Canvas *c, float w);
void canvas_set_line_join(Canvas *c, int join); // 0 miter, 1 round, 2 bevel
void canvas_set_line_cap(Canvas *c, int cap);   // 0 butt, 1 round, 2 square
void canvas_set_miter_limit(Canvas *c, float limit);
void canvas_set_global_alpha(Canvas *c, float alpha);
void canvas_set_fill_gradient(Canvas *c, Gradient *g);
void canvas_set_stroke_gradient(Canvas *c, Gradient *g);

Gradient *gradient_linear(float x0, float y0, float x1, float y1);
Gradient *gradient_radial(float x0, float y0, float r0, float x1, float y1, float r1);
void gradient_add_stop(Gradient *g, float offset, float r, float g_, float b, float a);
void gradient_free(Gradient *g);

// Path.
void canvas_begin_path(Canvas *c);
void canvas_move_to(Canvas *c, float x, float y);
void canvas_line_to(Canvas *c, float x, float y);
void canvas_quad_to(Canvas *c, float cx, float cy, float x, float y);
void canvas_cubic_to(Canvas *c, float cx1, float cy1, float cx2, float cy2, float x, float y);
void canvas_arc(Canvas *c, float cx, float cy, float r, float a0, float a1, int ccw);
void canvas_ellipse(Canvas *c, float cx, float cy, float rx, float ry, float rotation,
                    float a0, float a1, int ccw);
void canvas_close_path(Canvas *c);
void canvas_rect(Canvas *c, float x, float y, float w, float h);
void canvas_round_rect(Canvas *c, float x, float y, float w, float h, float r);
void canvas_fill(Canvas *c);
void canvas_stroke(Canvas *c);
void canvas_clip(Canvas *c);
void canvas_fill_rect(Canvas *c, float x, float y, float w, float h);
void canvas_stroke_rect(Canvas *c, float x, float y, float w, float h);
void canvas_clear_rect(Canvas *c, float x, float y, float w, float h);
void canvas_draw_image(Canvas *c, const Image *im, float sx, float sy, float sw, float sh,
                       float dx, float dy, float dw, float dh);

// Text.
void canvas_set_font(Canvas *c, Font *f, float size);
void canvas_set_text_align(Canvas *c, int align);    // 0 left, 1 center, 2 right
void canvas_set_text_baseline(Canvas *c, int base);  // 0 alphabetic, 1 top, 2 middle, 3 bottom
double canvas_measure_text(Canvas *c, const char *text, double *ascent, double *descent);
void canvas_fill_text(Canvas *c, const char *text, float x, float y);
void canvas_stroke_text(Canvas *c, const char *text, float x, float y);

#endif
