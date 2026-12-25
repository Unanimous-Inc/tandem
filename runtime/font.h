// Tandem runtime: the font layer's interface to canvas.c and image.c.
#ifndef TANDEM_FONT_H
#define TANDEM_FONT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Font Font;
typedef struct FontList FontList;

// One outline segment in font units. `op` is 0 move-to, 1 line-to, 2 quadratic
// (control x1,y1 then end x2,y2), 3 cubic (x1,y1 x2,y2 then x3,y3), 4 close.
typedef struct {
    unsigned char op;
    float x1, y1, x2, y2, x3, y3;
} FontSeg;

Font *font_load(const unsigned char *data, size_t len);
void font_free(Font *f);
const char *font_family(const Font *f);
int font_units_per_em(const Font *f);
int font_ascender(const Font *f);
int font_descender(const Font *f);
int font_line_gap(const Font *f);
int font_num_glyphs(const Font *f);
bool font_is_cff(const Font *f);

int font_glyph_index(const Font *f, uint32_t cp);
double font_advance(const Font *f, int gid);
double font_kern(const Font *f, int g1, int g2);
int font_glyph_segments(Font *f, int gid, FontSeg **out, int *count);

FontList *font_list_system(void);
int font_list_count(void);
const char *font_list_family(int i);
const char *font_list_path(int i);
const char *font_find_family(const char *name);
const char *font_default_path(void);

#endif
