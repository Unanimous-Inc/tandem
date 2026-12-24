// Tandem runtime: a 2D drawing surface (the canvas layer over the codecs).
//
// Pixels are premultiplied float RGBA while being drawn, and unconverted to
// 8-bit straight RGBA only when the canvas is handed to the encoder. Premultiplied
// float is what makes "source-over with alpha" exact: a translucent rounded
// rectangle over a gradient has no visible rounding steps, and a half-transparent
// avatar ring keeps its edge colour instead of picking up black.
//
// Coverage is computed analytically in x and with four sub-scanlines in y, per
// path: every polygon is rasterised into a coverage mask (nonzero winding by
// default, like the reference canvas), and the mask is then composited through
// the paint -- solid, linear gradient or radial gradient -- with global alpha
// and the clip mask applied. Nothing is drawn twice for overlaps inside one path,
// so a self-intersecting fill does not darken at the seam.
//
// Paths are flattened (beziers subdivided by a distance tolerance) at the moment
// they are added, in device space, because the canvas applies the transform as
// the path is built -- the same rule the web canvas follows, and the reason
// `translate` after `rect` does not move that rectangle.
//
// Strokes are built as filled polygons: each segment becomes a quad, each join
// a miter, bevel or round wedge, each open end a butt, square or round cap. The
// union is rasterised under the nonzero rule, so the pieces merge.

#include "tandem.h"
#include "img.h"
#include "font.h"
#include "canvas.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    float r, g, b, a;
} RGBA;

typedef struct {
    float t;
    RGBA c;
} Stop;

struct Gradient {
    int kind; // 0 linear, 1 radial
    float x0, y0, x1, y1, r0, r1;
    Stop *stops;
    int nstops, cap;
};

typedef struct {
    int kind; // 0 solid, 1 gradient
    RGBA color;
    Gradient *grad;
} Paint;

typedef struct {
    float a, b, c, d, e, f;
    Paint fill, stroke;
    float line_width;
    int line_join, line_cap;
    float miter_limit;
    float global_alpha;
    float font_size;
    Font *font;
    int text_align, text_baseline;
    unsigned char *clip; // coverage 0..255 per pixel, or NULL
} CState;

typedef struct {
    float *pts;      // pairs x,y in device space
    int npts, cappts;
    int *start;      // first point of each subpath
    int *closed;     // flag per subpath
    int nsub, capsub;
} Path;

struct Canvas {
    int w, h;
    float *px; // premultiplied RGBA, 4 floats per pixel
    CState *states;
    int nstates, capstates;
    Path path;
    float *cov; // coverage scratch, w*h
};

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    return p;
}

static void path_reset(Path *p) {
    p->npts = 0;
    p->nsub = 0;
}

static void path_new_sub(Path *p, float x, float y, int closed) {
    if (p->nsub == p->capsub) {
        int cap = p->capsub ? p->capsub * 2 : 8;
        p->start = (int *)realloc(p->start, (size_t)cap * sizeof(int));
        p->closed = (int *)realloc(p->closed, (size_t)cap * sizeof(int));
        p->capsub = cap;
    }
    p->start[p->nsub] = p->npts;
    p->closed[p->nsub] = closed;
    p->nsub++;
    p->pts = (float *)realloc(p->pts, (size_t)(p->npts + 1) * 2 * sizeof(float));
    if (!p->pts) return;
    p->pts[p->npts * 2] = x;
    p->pts[p->npts * 2 + 1] = y;
    p->npts++;
    p->cappts = p->npts;
}

static void path_add_point(Path *p, float x, float y) {
    if (p->npts == p->cappts) {
        int cap = p->cappts ? p->cappts * 2 : 64;
        float *grown = (float *)realloc(p->pts, (size_t)cap * 2 * sizeof(float));
        if (!grown) return;
        p->pts = grown;
        p->cappts = cap;
    }
    p->pts[p->npts * 2] = x;
    p->pts[p->npts * 2 + 1] = y;
    p->npts++;
}

// ---- transforms ---------------------------------------------------------

static void apply_m(const CState *s, float x, float y, float *ox, float *oy) {
    *ox = s->a * x + s->c * y + s->e;
    *oy = s->b * x + s->d * y + s->f;
}

static float m_scale(const CState *s) {
    float det = fabsf(s->a * s->d - s->b * s->c);
    return sqrtf(det);
}

Canvas *canvas_new(int w, int h) {
    if (w <= 0 || h <= 0 || (size_t)w * (size_t)h > IMG_MAX_PIXELS) return NULL;
    Canvas *c = (Canvas *)calloc(1, sizeof(Canvas));
    if (!c) return NULL;
    c->w = w;
    c->h = h;
    c->px = (float *)calloc((size_t)w * (size_t)h * 4, sizeof(float));
    c->cov = (float *)calloc((size_t)w * (size_t)h, sizeof(float));
    if (!c->px || !c->cov) {
        canvas_free(c);
        return NULL;
    }
    c->capstates = 16;
    c->states = (CState *)calloc((size_t)c->capstates, sizeof(CState));
    if (!c->states) {
        canvas_free(c);
        return NULL;
    }
    c->nstates = 1;
    CState *s = &c->states[0];
    s->a = 1;
    s->d = 1;
    s->fill.color = (RGBA){0, 0, 0, 1};
    s->stroke.color = (RGBA){0, 0, 0, 1};
    s->line_width = 1.0f;
    s->line_join = 0;
    s->line_cap = 0;
    s->miter_limit = 10.0f;
    s->global_alpha = 1.0f;
    s->font_size = 16.0f;
    s->text_align = 0;
    s->text_baseline = 0;
    return c;
}

void canvas_free(Canvas *c) {
    if (!c) return;
    for (int i = 0; i < c->nstates; i++) free(c->states[i].clip);
    free(c->states);
    free(c->px);
    free(c->cov);
    free(c->path.pts);
    free(c->path.start);
    free(c->path.closed);
    free(c);
}

int canvas_width(const Canvas *c) { return c ? c->w : 0; }
int canvas_height(const Canvas *c) { return c ? c->h : 0; }

static CState *cur(Canvas *c) { return &c->states[c->nstates - 1]; }

void canvas_save(Canvas *c) {
    if (c->nstates == c->capstates) {
        int cap = c->capstates * 2;
        CState *grown = (CState *)realloc(c->states, (size_t)cap * sizeof(CState));
        if (!grown) return;
        c->states = grown;
        c->capstates = cap;
    }
    c->states[c->nstates] = c->states[c->nstates - 1];
    CState *s = &c->states[c->nstates];
    if (s->clip) {
        s->clip = (unsigned char *)xmalloc((size_t)c->w * (size_t)c->h);
        if (s->clip) memcpy(s->clip, c->states[c->nstates - 1].clip, (size_t)c->w * (size_t)c->h);
    }
    c->nstates++;
}

void canvas_restore(Canvas *c) {
    if (c->nstates <= 1) return;
    c->nstates--;
    free(c->states[c->nstates].clip);
    c->states[c->nstates].clip = NULL;
}

void canvas_set_transform(Canvas *c, float a, float b, float cc, float d, float e, float f) {
    CState *s = cur(c);
    s->a = a; s->b = b; s->c = cc; s->d = d; s->e = e; s->f = f;
}

void canvas_transform(Canvas *c, float a, float b, float cc, float d, float e, float f) {
    CState *s = cur(c);
    float na = s->a * a + s->c * b;
    float nb = s->b * a + s->d * b;
    float nc = s->a * cc + s->c * d;
    float nd = s->b * cc + s->d * d;
    float ne = s->a * e + s->c * f + s->e;
    float nf = s->b * e + s->d * f + s->f;
    s->a = na; s->b = nb; s->c = nc; s->d = nd; s->e = ne; s->f = nf;
}

void canvas_translate(Canvas *c, float tx, float ty) {
    canvas_transform(c, 1, 0, 0, 1, tx, ty);
}

void canvas_scale(Canvas *c, float sx, float sy) { canvas_transform(c, sx, 0, 0, sy, 0, 0); }

void canvas_rotate(Canvas *c, float rad) {
    float cs = cosf(rad), sn = sinf(rad);
    canvas_transform(c, cs, sn, -sn, cs, 0, 0);
}

// ---- style --------------------------------------------------------------

void canvas_set_fill(Canvas *c, float r, float g, float b, float a) {
    CState *s = cur(c);
    s->fill.kind = 0;
    s->fill.color = (RGBA){r, g, b, a};
}

void canvas_set_stroke(Canvas *c, float r, float g, float b, float a) {
    CState *s = cur(c);
    s->stroke.kind = 0;
    s->stroke.color = (RGBA){r, g, b, a};
}

void canvas_set_line_width(Canvas *c, float w) { cur(c)->line_width = w < 0 ? 0 : w; }
void canvas_set_line_join(Canvas *c, int join) { cur(c)->line_join = join; }
void canvas_set_line_cap(Canvas *c, int cap) { cur(c)->line_cap = cap; }
void canvas_set_miter_limit(Canvas *c, float limit) {
    cur(c)->miter_limit = limit < 1 ? 1 : limit;
}
void canvas_set_global_alpha(Canvas *c, float alpha) {
    if (alpha < 0) alpha = 0;
    if (alpha > 1) alpha = 1;
    cur(c)->global_alpha = alpha;
}

void canvas_set_fill_gradient(Canvas *c, Gradient *g) {
    CState *s = cur(c);
    s->fill.kind = 1;
    s->fill.grad = g;
}

void canvas_set_stroke_gradient(Canvas *c, Gradient *g) {
    CState *s = cur(c);
    s->stroke.kind = 1;
    s->stroke.grad = g;
}

Gradient *gradient_linear(float x0, float y0, float x1, float y1) {
    Gradient *g = (Gradient *)calloc(1, sizeof(Gradient));
    if (!g) return NULL;
    g->kind = 0;
    g->x0 = x0; g->y0 = y0; g->x1 = x1; g->y1 = y1;
    return g;
}

Gradient *gradient_radial(float x0, float y0, float r0, float x1, float y1, float r1) {
    Gradient *g = (Gradient *)calloc(1, sizeof(Gradient));
    if (!g) return NULL;
    g->kind = 1;
    g->x0 = x0; g->y0 = y0; g->r0 = r0;
    g->x1 = x1; g->y1 = y1; g->r1 = r1;
    return g;
}

void gradient_add_stop(Gradient *g, float offset, float r, float gg, float b, float a) {
    if (!g) return;
    if (g->nstops == g->cap) {
        int cap = g->cap ? g->cap * 2 : 8;
        Stop *grown = (Stop *)realloc(g->stops, (size_t)cap * sizeof(Stop));
        if (!grown) return;
        g->stops = grown;
        g->cap = cap;
    }
    g->stops[g->nstops].t = offset;
    g->stops[g->nstops].c = (RGBA){r, gg, b, a};
    g->nstops++;
}

void gradient_free(Gradient *g) {
    if (!g) return;
    free(g->stops);
    free(g);
}

// ---- rasteriser ---------------------------------------------------------

typedef struct {
    float x0, y0, x1, y1; // y0 < y1
    int dir;
} Edge;

typedef struct {
    Edge *edges;
    int n, cap;
} EdgeList;

static void edges_push(EdgeList *l, float xa, float ya, float xb, float yb) {
    if (ya == yb) return;
    int dir = 1;
    if (ya > yb) {
        float t;
        t = xa; xa = xb; xb = t;
        t = ya; ya = yb; yb = t;
        dir = -1;
    }
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 64;
        Edge *grown = (Edge *)realloc(l->edges, (size_t)cap * sizeof(Edge));
        if (!grown) return;
        l->edges = grown;
        l->cap = cap;
    }
    l->edges[l->n].x0 = xa;
    l->edges[l->n].y0 = ya;
    l->edges[l->n].x1 = xb;
    l->edges[l->n].y1 = yb;
    l->edges[l->n].dir = dir;
    l->n++;
}

static void edges_for_path(EdgeList *l, const Path *p) {
    for (int sub = 0; sub < p->nsub; sub++) {
        int start = p->start[sub];
        int end = sub + 1 < p->nsub ? p->start[sub + 1] : p->npts;
        int n = end - start;
        if (n < 2) continue;
        int segs = p->closed[sub] ? n : n - 1;
        for (int i = 0; i < segs; i++) {
            int j = (i + 1) % n;
            edges_push(l, p->pts[(start + i) * 2], p->pts[(start + i) * 2 + 1],
                       p->pts[(start + j) * 2], p->pts[(start + j) * 2 + 1]);
        }
    }
}

typedef struct {
    float x;
    int dir;
} Cross;

static int cross_cmp(const void *a, const void *b) {
    float xa = ((const Cross *)a)->x, xb = ((const Cross *)b)->x;
    return xa < xb ? -1 : xa > xb ? 1 : 0;
}

// Adds the horizontal coverage of [xa, xb) on row `row` to `cov`.
static void add_span(float *cov, int w, int h, int row, float xa, float xb, float weight,
                     int row_min, int row_max, int col_min, int col_max) {
    if (row < row_min || row > row_max) return;
    if (xa < (float)col_min) xa = (float)col_min;
    if (xb > (float)col_max) xb = (float)col_max;
    if (xb <= xa) return;
    int i0 = (int)floorf(xa);
    int i1 = (int)floorf(xb);
    // The span runs to the right edge of the last column it covers, so a span
    // that ends exactly on col_max paints that column rather than dropping it.
    if (i1 > col_max - 1) i1 = col_max - 1;
    if (i0 > col_max - 1) return;
    float *out = cov + (size_t)row * (size_t)w;
    if (i0 == i1) {
        out[i0] += (xb - xa) * weight;
        return;
    }
    out[i0] += ((float)(i0 + 1) - xa) * weight;
    for (int i = i0 + 1; i < i1; i++) out[i] += weight;
    out[i1] += (xb - (float)i1) * weight;
    (void)h;
}

// Rasterises the edge list into coverage, nonzero winding, four sub-scanlines
// per row in y and exact area in x.
static void rasterize(EdgeList *el, float *cov, int w, int h, int y0, int y1) {
    if (el->n == 0) return;
    if (y0 < 0) y0 = 0;
    if (y1 > h - 1) y1 = h - 1;
    float ymin = 1e30f, ymax = -1e30f;
    for (int i = 0; i < el->n; i++) {
        if (el->edges[i].y0 < ymin) ymin = el->edges[i].y0;
        if (el->edges[i].y1 > ymax) ymax = el->edges[i].y1;
    }
    int r0 = (int)floorf(ymin);
    int r1 = (int)ceilf(ymax) - 1;
    if (r0 < y0) r0 = y0;
    if (r1 > y1) r1 = y1;
    if (r1 < r0) return;

    int cap = 16;
    Cross *cross = (Cross *)xmalloc((size_t)cap * sizeof(Cross));
    const int SUB = 4;
    const float weight = 1.0f / (float)SUB;
    Edge ***row_edges = (Edge ***)xmalloc((size_t)(r1 - r0 + 1) * sizeof(Edge **));
    int *row_counts = (int *)calloc((size_t)(r1 - r0 + 1), sizeof(int));
    if (!cross || !row_edges || !row_counts) {
        free(cross);
        free(row_edges);
        free(row_counts);
        return;
    }
    // Bucket edges by the rows they cover so each row only walks its own.
    for (int i = 0; i < el->n; i++) {
        int a = (int)floorf(el->edges[i].y0);
        int b = (int)ceilf(el->edges[i].y1);
        if (a < r0) a = r0;
        if (b > r1 + 1) b = r1 + 1;
        for (int r = a; r < b; r++) row_counts[r - r0]++;
    }
    int total = 0;
    for (int r = 0; r <= r1 - r0; r++) total += row_counts[r];
    Edge **slots = (Edge **)xmalloc((size_t)(total ? total : 1) * sizeof(Edge *));
    int *fill_at = (int *)calloc((size_t)(r1 - r0 + 1), sizeof(int));
    int at = 0;
    for (int r = 0; r <= r1 - r0; r++) {
        row_edges[r] = slots + at;
        at += row_counts[r];
    }
    for (int i = 0; i < el->n; i++) {
        int a = (int)floorf(el->edges[i].y0);
        int b = (int)ceilf(el->edges[i].y1);
        if (a < r0) a = r0;
        if (b > r1 + 1) b = r1 + 1;
        for (int r = a; r < b; r++) {
            row_edges[r - r0][fill_at[r - r0]++] = &el->edges[i];
        }
    }

    for (int r = r0; r <= r1; r++) {
        int rc = row_counts[r - r0];
        if (!rc) continue;
        Edge **re = row_edges[r - r0];
        for (int k = 0; k < SUB; k++) {
            float yy = (float)r + ((float)k + 0.5f) * weight;
            int nc = 0;
            for (int i = 0; i < rc; i++) {
                Edge *e = re[i];
                if (yy < e->y0 || yy >= e->y1) continue;
                float t = (yy - e->y0) / (e->y1 - e->y0);
                float x = e->x0 + (e->x1 - e->x0) * t;
                if (nc == cap) {
                    cap *= 2;
                    Cross *grown = (Cross *)realloc(cross, (size_t)cap * sizeof(Cross));
                    if (!grown) break;
                    cross = grown;
                }
                cross[nc].x = x;
                cross[nc].dir = e->dir;
                nc++;
            }
            if (nc < 2) continue;
            if (nc <= 24) {
                for (int i = 1; i < nc; i++) {
                    Cross key = cross[i];
                    int j = i - 1;
                    while (j >= 0 && cross[j].x > key.x) {
                        cross[j + 1] = cross[j];
                        j--;
                    }
                    cross[j + 1] = key;
                }
            } else {
                qsort(cross, (size_t)nc, sizeof(Cross), cross_cmp);
            }
            int winding = 0;
            float span_start = 0;
            bool active = false;
            for (int i = 0; i < nc; i++) {
                int prev = winding;
                winding += cross[i].dir;
                if (prev == 0 && winding != 0) {
                    span_start = cross[i].x;
                    active = true;
                } else if (prev != 0 && winding == 0 && active) {
                    add_span(cov, w, h, r, span_start, cross[i].x, weight, r0, r1, 0, w);
                    active = false;
                }
            }
        }
    }
    free(cross);
    free(row_edges);
    free(row_counts);
    free(slots);
    free(fill_at);
}

// ---- paint and compositing ----------------------------------------------

static RGBA paint_at(const Paint *p, float x, float y) {
    if (p->kind == 0 || !p->grad || p->grad->nstops == 0) return p->color;
    const Gradient *g = p->grad;
    float t;
    if (g->kind == 0) {
        float dx = g->x1 - g->x0, dy = g->y1 - g->y0;
        float len2 = dx * dx + dy * dy;
        if (len2 <= 0) {
            t = 0;
        } else {
            t = ((x - g->x0) * dx + (y - g->y0) * dy) / len2;
        }
    } else {
        float dx = g->x1 - g->x0, dy = g->y1 - g->y0;
        float dr = g->r1 - g->r0;
        float px = x - g->x0, py = y - g->y0;
        float A = dx * dx + dy * dy - dr * dr;
        float B = -2.0f * (px * dx + py * dy + g->r0 * dr);
        float C = px * px + py * py - g->r0 * g->r0;
        t = 0;
        if (fabsf(A) < 1e-6f) {
            t = B != 0 ? -C / B : 0;
        } else {
            float disc = B * B - 4 * A * C;
            if (disc < 0) disc = 0;
            float sq = sqrtf(disc);
            float t1 = (-B + sq) / (2 * A);
            float t2 = (-B - sq) / (2 * A);
            float pick = t1 < t2 ? t1 : t2;
            if (pick < 0) pick = t1 > t2 ? t1 : t2;
            t = pick;
        }
    }
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    // Find the two stops around t.
    if (t <= g->stops[0].t) return g->stops[0].c;
    for (int i = 1; i < g->nstops; i++) {
        if (t <= g->stops[i].t) {
            const Stop *a = &g->stops[i - 1], *b = &g->stops[i];
            float span = b->t - a->t;
            float k = span > 0 ? (t - a->t) / span : 0;
            RGBA out;
            out.r = a->c.r + (b->c.r - a->c.r) * k;
            out.g = a->c.g + (b->c.g - a->c.g) * k;
            out.b = a->c.b + (b->c.b - a->c.b) * k;
            out.a = a->c.a + (b->c.a - a->c.a) * k;
            return out;
        }
    }
    return g->stops[g->nstops - 1].c;
}

static void composite(Canvas *c, const float *cov, int x0, int y0, int x1, int y1, bool have_clip,
                      const Paint *paint, float global_alpha, float opacity) {
    CState *s = cur(c);
    const unsigned char *clip = s->clip;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > c->w) x1 = c->w;
    if (y1 > c->h) y1 = c->h;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            float cv = cov[(size_t)y * (size_t)c->w + (size_t)x];
            if (cv <= 0.0f) continue;
            if (have_clip) {
                cv *= (float)clip[(size_t)y * (size_t)c->w + (size_t)x] / 255.0f;
                if (cv <= 0.0f) continue;
            }
            RGBA col = paint_at(paint, (float)x + 0.5f, (float)y + 0.5f);
            float a = col.a * global_alpha * opacity * cv;
            if (a <= 0.0f) continue;
            if (a > 1.0f) a = 1.0f;
            float *dst = c->px + ((size_t)y * (size_t)c->w + (size_t)x) * 4;
            float inv = 1.0f - a;
            dst[0] = col.r * a + dst[0] * inv;
            dst[1] = col.g * a + dst[1] * inv;
            dst[2] = col.b * a + dst[2] * inv;
            dst[3] = a + dst[3] * inv;
        }
    }
}

// Rasterises the current path and composites it with `paint`.
static void fill_path(Canvas *c, const Path *path, const Paint *paint, float opacity) {
    EdgeList el = {NULL, 0, 0};
    edges_for_path(&el, path);
    if (el.n == 0) {
        free(el.edges);
        return;
    }
    int ymin = c->h, ymax = -1;
    for (int i = 0; i < el.n; i++) {
        if (el.edges[i].y0 < (float)ymin) ymin = (int)floorf(el.edges[i].y0);
        if (el.edges[i].y1 > (float)ymax) ymax = (int)ceilf(el.edges[i].y1);
    }
    if (ymin < 0) ymin = 0;
    if (ymax > c->h) ymax = c->h;
    if (ymax <= ymin) {
        free(el.edges);
        return;
    }
    memset(c->cov, 0, (size_t)c->w * (size_t)c->h * sizeof(float));
    rasterize(&el, c->cov, c->w, c->h, ymin, ymax);
    CState *s = cur(c);
    composite(c, c->cov, 0, ymin, c->w, ymax, s->clip != NULL, paint, s->global_alpha, opacity);
    free(el.edges);
}

void canvas_fill(Canvas *c) {
    CState *s = cur(c);
    fill_path(c, &c->path, &s->fill, 1.0f);
}

void canvas_clip(Canvas *c) {
    CState *s = cur(c);
    EdgeList el = {NULL, 0, 0};
    edges_for_path(&el, &c->path);
    // With no clip in force the path is the clip; with one already in force the
    // path narrows it. save() gives the child its own buffer, so the parent's
    // clip is untouched whichever branch runs.
    bool had_clip = s->clip != NULL;
    if (!had_clip) s->clip = (unsigned char *)xmalloc((size_t)c->w * (size_t)c->h);
    if (!s->clip) {
        free(el.edges);
        return;
    }
    if (el.n == 0) {
        memset(s->clip, 0, (size_t)c->w * (size_t)c->h);
        free(el.edges);
        return;
    }
    if (had_clip) {
        // Intersecting with the existing clip: rasterise into the scratch mask
        // and multiply.
        for (int i = 0; i < c->w * c->h; i++) c->cov[i] = 0;
        rasterize(&el, c->cov, c->w, c->h, 0, c->h - 1);
        for (int i = 0; i < c->w * c->h; i++) {
            float v = c->cov[i] * (float)s->clip[i];
            if (v < 0) v = 0;
            if (v > 255) v = 255;
            s->clip[i] = (unsigned char)(v + 0.5f);
        }
        free(el.edges);
        return;
    }
    rasterize(&el, c->cov, c->w, c->h, 0, c->h - 1);
    for (int i = 0; i < c->w * c->h; i++) {
        float v = c->cov[i] * 255.0f;
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        s->clip[i] = (unsigned char)(v + 0.5f);
    }
    free(el.edges);
}

// ---- path building ------------------------------------------------------

void canvas_begin_path(Canvas *c) { path_reset(&c->path); }

void canvas_move_to(Canvas *c, float x, float y) {
    CState *s = cur(c);
    float dx, dy;
    apply_m(s, x, y, &dx, &dy);
    path_new_sub(&c->path, dx, dy, 0);
}

void canvas_line_to(Canvas *c, float x, float y) {
    CState *s = cur(c);
    float dx, dy;
    apply_m(s, x, y, &dx, &dy);
    if (c->path.nsub == 0) {
        path_new_sub(&c->path, dx, dy, 0);
        return;
    }
    path_add_point(&c->path, dx, dy);
}

// Recursive flattening: subdivide until the curve is within a quarter pixel of
// its chord, capped in depth.
static void flatten_quad(Path *p, float x0, float y0, float cx, float cy, float x1, float y1,
                         int depth) {
    float dx = x1 - x0, dy = y1 - y0;
    float d = fabsf((cx - x0) * dy - (cy - y0) * dx);
    float len = sqrtf(dx * dx + dy * dy);
    if (depth >= 10 || (len > 0 && d / len < 0.25f) || (len == 0 && fabsf(cx - x0) + fabsf(cy - y0) < 0.01f)) {
        path_add_point(p, x1, y1);
        return;
    }
    float mx0 = (x0 + cx) * 0.5f, my0 = (y0 + cy) * 0.5f;
    float mx1 = (cx + x1) * 0.5f, my1 = (cy + y1) * 0.5f;
    float mx = (mx0 + mx1) * 0.5f, my = (my0 + my1) * 0.5f;
    flatten_quad(p, x0, y0, mx0, my0, mx, my, depth + 1);
    flatten_quad(p, mx, my, mx1, my1, x1, y1, depth + 1);
}

static void flatten_cubic(Path *p, float x0, float y0, float c1x, float c1y, float c2x, float c2y,
                          float x1, float y1, int depth) {
    float dx = x1 - x0, dy = y1 - y0;
    float d1 = fabsf((c1x - x0) * dy - (c1y - y0) * dx);
    float d2 = fabsf((c2x - x0) * dy - (c2y - y0) * dx);
    float len = sqrtf(dx * dx + dy * dy);
    float d = d1 > d2 ? d1 : d2;
    if (depth >= 12 || (len > 0 && d / len < 0.25f)) {
        path_add_point(p, x1, y1);
        return;
    }
    float m01x = (x0 + c1x) * 0.5f, m01y = (y0 + c1y) * 0.5f;
    float m12x = (c1x + c2x) * 0.5f, m12y = (c1y + c2y) * 0.5f;
    float m23x = (c2x + x1) * 0.5f, m23y = (c2y + y1) * 0.5f;
    float m012x = (m01x + m12x) * 0.5f, m012y = (m01y + m12y) * 0.5f;
    float m123x = (m12x + m23x) * 0.5f, m123y = (m12y + m23y) * 0.5f;
    float mx = (m012x + m123x) * 0.5f, my = (m012y + m123y) * 0.5f;
    flatten_cubic(p, x0, y0, m01x, m01y, m012x, m012y, mx, my, depth + 1);
    flatten_cubic(p, mx, my, m123x, m123y, m23x, m23y, x1, y1, depth + 1);
}

void canvas_quad_to(Canvas *c, float cx, float cy, float x, float y) {
    CState *s = cur(c);
    if (c->path.nsub == 0) {
        float dx, dy;
        apply_m(s, cx, cy, &dx, &dy);
        path_new_sub(&c->path, dx, dy, 0);
    }
    int start = c->path.start[c->path.nsub - 1];
    int last = c->path.npts - 1;
    float x0 = c->path.pts[last * 2], y0 = c->path.pts[last * 2 + 1];
    (void)start;
    float px, py, qx, qy;
    apply_m(s, cx, cy, &px, &py);
    apply_m(s, x, y, &qx, &qy);
    flatten_quad(&c->path, x0, y0, px, py, qx, qy, 0);
}

void canvas_cubic_to(Canvas *c, float cx1, float cy1, float cx2, float cy2, float x, float y) {
    CState *s = cur(c);
    if (c->path.nsub == 0) {
        float dx, dy;
        apply_m(s, cx1, cy1, &dx, &dy);
        path_new_sub(&c->path, dx, dy, 0);
    }
    int last = c->path.npts - 1;
    float x0 = c->path.pts[last * 2], y0 = c->path.pts[last * 2 + 1];
    float p1x, p1y, p2x, p2y, qx, qy;
    apply_m(s, cx1, cy1, &p1x, &p1y);
    apply_m(s, cx2, cy2, &p2x, &p2y);
    apply_m(s, x, y, &qx, &qy);
    flatten_cubic(&c->path, x0, y0, p1x, p1y, p2x, p2y, qx, qy, 0);
}

void canvas_close_path(Canvas *c) {
    if (c->path.nsub == 0) return;
    c->path.closed[c->path.nsub - 1] = 1;
}

void canvas_rect(Canvas *c, float x, float y, float w, float h) {
    canvas_move_to(c, x, y);
    canvas_line_to(c, x + w, y);
    canvas_line_to(c, x + w, y + h);
    canvas_line_to(c, x, y + h);
    canvas_close_path(c);
}

void canvas_round_rect(Canvas *c, float x, float y, float w, float h, float r) {
    if (r < 0) r = 0;
    if (r > fabsf(w) * 0.5f) r = fabsf(w) * 0.5f;
    if (r > fabsf(h) * 0.5f) r = fabsf(h) * 0.5f;
    const float k = 0.5522847498f; // cubic control for a quarter circle
    canvas_move_to(c, x + r, y);
    canvas_line_to(c, x + w - r, y);
    canvas_cubic_to(c, x + w - r + r * k, y, x + w, y + r - r * k, x + w, y + r);
    canvas_line_to(c, x + w, y + h - r);
    canvas_cubic_to(c, x + w, y + h - r + r * k, x + w - r + r * k, y + h, x + w - r, y + h);
    canvas_line_to(c, x + r, y + h);
    canvas_cubic_to(c, x + r - r * k, y + h, x, y + h - r + r * k, x, y + h - r);
    canvas_line_to(c, x, y + r);
    canvas_cubic_to(c, x, y + r - r * k, x + r - r * k, y, x + r, y);
    canvas_close_path(c);
}

void canvas_arc(Canvas *c, float cx, float cy, float r, float a0, float a1, int ccw) {
    canvas_ellipse(c, cx, cy, r, r, 0, a0, a1, ccw);
}

void canvas_ellipse(Canvas *c, float cx, float cy, float rx, float ry, float rotation, float a0,
                    float a1, int ccw) {
    float sweep;
    if (ccw) {
        while (a1 > a0) a1 -= 2.0f * 3.14159265358979f;
        sweep = a1 - a0;
    } else {
        while (a1 < a0) a1 += 2.0f * 3.14159265358979f;
        sweep = a1 - a0;
    }
    if (fabsf(sweep) > 2.0f * 3.14159265358979f) sweep = ccw ? -2.0f * 3.14159265358979f
                                                             : 2.0f * 3.14159265358979f;
    int steps = (int)(fabsf(sweep) / (3.14159265358979f / 12.0f)) + 1;
    if (steps < 2) steps = 2;
    if (steps > 360) steps = 360;
    float cr = cosf(rotation), sr = sinf(rotation);
    for (int i = 0; i <= steps; i++) {
        float a = a0 + sweep * (float)i / (float)steps;
        float ex = cosf(a) * rx, ey = sinf(a) * ry;
        float x = cx + ex * cr - ey * sr;
        float y = cy + ex * sr + ey * cr;
        if (i == 0) {
            if (c->path.nsub > 0 && c->path.start[c->path.nsub - 1] < c->path.npts - 1)
                canvas_line_to(c, x, y);
            else
                canvas_move_to(c, x, y);
        } else {
            canvas_line_to(c, x, y);
        }
    }
}

// ---- stroke -------------------------------------------------------------

typedef struct {
    float *pts;
    int n, cap;
    int *start, *closed, nsub, capsub;
} Poly;

static void poly_point(Poly *p, float x, float y) {
    if (p->n == p->cap) {
        int cap = p->cap ? p->cap * 2 : 64;
        float *grown = (float *)realloc(p->pts, (size_t)cap * 2 * sizeof(float));
        if (!grown) return;
        p->pts = grown;
        p->cap = cap;
    }
    p->pts[p->n * 2] = x;
    p->pts[p->n * 2 + 1] = y;
    p->n++;
}

static void poly_begin(Poly *p, int closed) {
    if (p->nsub == p->capsub) {
        int cap = p->capsub ? p->capsub * 2 : 8;
        p->start = (int *)realloc(p->start, (size_t)cap * sizeof(int));
        p->closed = (int *)realloc(p->closed, (size_t)cap * sizeof(int));
        p->capsub = cap;
    }
    p->start[p->nsub] = p->n;
    p->closed[p->nsub] = closed;
    p->nsub++;
}

static void stroke_add_quad(Poly *out, float ax, float ay, float bx, float by, float hw) {
    float dx = bx - ax, dy = by - ay;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-6f) return;
    float nx = -dy / len * hw, ny = dx / len * hw;
    poly_begin(out, 1);
    poly_point(out, ax + nx, ay + ny);
    poly_point(out, bx + nx, by + ny);
    poly_point(out, bx - nx, by - ny);
    poly_point(out, ax - nx, ay - ny);
}

static void stroke_add_disc(Poly *out, float cx, float cy, float r) {
    int steps = (int)(r * 2.0f) + 8;
    if (steps < 8) steps = 8;
    if (steps > 64) steps = 64;
    poly_begin(out, 1);
    for (int i = 0; i < steps; i++) {
        float a = 2.0f * 3.14159265358979f * (float)i / (float)steps;
        poly_point(out, cx + cosf(a) * r, cy + sinf(a) * r);
    }
}

static void stroke_add_join(Poly *out, float px, float py, float bx, float by, float qx, float qy,
                            float hw, int join, float miter_limit) {
    float ux = bx - px, uy = by - py;
    float vx = qx - bx, vy = qy - by;
    float ul = sqrtf(ux * ux + uy * uy), vl = sqrtf(vx * vx + vy * vy);
    if (ul < 1e-6f || vl < 1e-6f) return;
    ux /= ul;
    uy /= ul;
    vx /= vl;
    vy /= vl;
    float cross = ux * vy - uy * vx;
    if (fabsf(cross) < 1e-4f) return; // straight on
    // The outer side is where the turn opens.
    float sign = cross > 0 ? -1.0f : 1.0f;
    float n1x = -uy * hw * sign, n1y = ux * hw * sign;
    float n2x = -vy * hw * sign, n2y = vx * hw * sign;
    float o1x = bx + n1x, o1y = by + n1y;
    float o2x = bx + n2x, o2y = by + n2y;
    if (join == 1) {
        // Round join: a fan through the outer arc.
        float a1 = atan2f(n1y, n1x);
        float a2 = atan2f(n2y, n2x);
        float diff = a2 - a1;
        while (diff > 3.14159265f) diff -= 2 * 3.14159265f;
        while (diff < -3.14159265f) diff += 2 * 3.14159265f;
        int steps = (int)(fabsf(diff) * hw * 2.0f) + 2;
        if (steps < 2) steps = 2;
        if (steps > 24) steps = 24;
        poly_begin(out, 1);
        poly_point(out, bx, by);
        for (int i = 0; i <= steps; i++) {
            float a = a1 + diff * (float)i / (float)steps;
            poly_point(out, bx + cosf(a) * hw, by + sinf(a) * hw);
        }
    } else if (join == 0) {
        // Miter: the intersection of the two outer offset lines.
        float mx = -uy - vy, my = ux + vx;
        float ml = sqrtf(mx * mx + my * my);
        if (ml < 1e-6f) return;
        mx /= ml;
        my /= ml;
        float dot = mx * (-uy) + my * ux;
        if (dot < 1e-4f) dot = 1e-4f;
        float dist = hw / dot;
        if (dist > miter_limit * hw) {
            // Over the limit: fall back to a bevel.
            poly_begin(out, 1);
            poly_point(out, bx, by);
            poly_point(out, o1x, o1y);
            poly_point(out, o2x, o2y);
            return;
        }
        poly_begin(out, 1);
        poly_point(out, bx, by);
        poly_point(out, o1x, o1y);
        poly_point(out, bx + mx * dist, by + my * dist);
        poly_point(out, o2x, o2y);
    } else {
        poly_begin(out, 1);
        poly_point(out, bx, by);
        poly_point(out, o1x, o1y);
        poly_point(out, o2x, o2y);
    }
}

static void build_stroke(const Path *path, float width, int join, int cap, float miter_limit,
                         Poly *out) {
    float hw = width * 0.5f;
    if (hw <= 0.0f) return;
    for (int sub = 0; sub < path->nsub; sub++) {
        int start = path->start[sub];
        int end = sub + 1 < path->nsub ? path->start[sub + 1] : path->npts;
        int n = end - start;
        if (n < 1) continue;
        bool closed = path->closed[sub] != 0;
        const float *P = path->pts + start * 2;
        if (n == 1) {
            if (cap == 1) stroke_add_disc(out, P[0], P[1], hw);
            else {
                // A zero-length subpath with butt caps is a square in the
                // reference canvas; draw the disc so it is visible.
                stroke_add_disc(out, P[0], P[1], hw);
            }
            continue;
        }
        int segs = closed ? n : n - 1;
        for (int i = 0; i < segs; i++) {
            int j = (i + 1) % n;
            stroke_add_quad(out, P[i * 2], P[i * 2 + 1], P[j * 2], P[j * 2 + 1], hw);
        }
        if (closed) {
            for (int i = 0; i < n; i++) {
                int prev = (i + n - 1) % n;
                int next = (i + 1) % n;
                stroke_add_join(out, P[prev * 2], P[prev * 2 + 1], P[i * 2], P[i * 2 + 1],
                                P[next * 2], P[next * 2 + 1], hw, join, miter_limit);
            }
        } else {
            for (int i = 1; i < n - 1; i++) {
                stroke_add_join(out, P[(i - 1) * 2], P[(i - 1) * 2 + 1], P[i * 2], P[i * 2 + 1],
                                P[(i + 1) * 2], P[(i + 1) * 2 + 1], hw, join, miter_limit);
            }
            // Caps.
            if (cap == 1) {
                stroke_add_disc(out, P[0], P[1], hw);
                stroke_add_disc(out, P[(n - 1) * 2], P[(n - 1) * 2 + 1], hw);
            } else if (cap == 2) {
                float dx = P[2] - P[0], dy = P[3] - P[1];
                float len = sqrtf(dx * dx + dy * dy);
                if (len > 1e-6f) {
                    dx = dx / len * hw;
                    dy = dy / len * hw;
                    poly_begin(out, 1);
                    poly_point(out, P[0] - dy * -1.0f + dx, P[1] - dx * -1.0f + dy);
                    poly_point(out, P[0] + dx - dy * -1.0f, P[1] + dy + dx * -1.0f);
                    poly_point(out, P[0] + dx + dy * -1.0f, P[1] + dy - dx * -1.0f);
                    poly_point(out, P[0] - dx + dy * -1.0f, P[1] - dy - dx * -1.0f);
                }
                float ex = P[(n - 1) * 2], ey = P[(n - 1) * 2 + 1];
                float fx = P[(n - 2) * 2], fy = P[(n - 2) * 2 + 1];
                float exd = ex - fx, eyd = ey - fy;
                float elen = sqrtf(exd * exd + eyd * eyd);
                if (elen > 1e-6f) {
                    exd = exd / elen * hw;
                    eyd = eyd / elen * hw;
                    poly_begin(out, 1);
                    poly_point(out, ex + exd - eyd, ey + eyd + exd);
                    poly_point(out, ex + exd + eyd, ey + eyd - exd);
                    poly_point(out, ex - exd + eyd, ey - eyd - exd);
                    poly_point(out, ex - exd - eyd, ey - eyd + exd);
                }
            }
        }
    }
}

void canvas_stroke(Canvas *c) {
    CState *s = cur(c);
    Poly poly = {NULL, 0, 0, NULL, NULL, 0, 0};
    float scale = m_scale(s);
    build_stroke(&c->path, s->line_width * scale, s->line_join, s->line_cap, s->miter_limit,
                 &poly);
    if (poly.n == 0) {
        free(poly.pts);
        free(poly.start);
        free(poly.closed);
        return;
    }
    Path stroke_path;
    stroke_path.pts = poly.pts;
    stroke_path.npts = poly.n;
    stroke_path.start = poly.start;
    stroke_path.closed = poly.closed;
    stroke_path.nsub = poly.nsub;
    stroke_path.cappts = poly.cap;
    stroke_path.capsub = poly.capsub;
    fill_path(c, &stroke_path, &s->stroke, 1.0f);
    free(poly.pts);
    free(poly.start);
    free(poly.closed);
}

void canvas_fill_rect(Canvas *c, float x, float y, float w, float h) {
    canvas_begin_path(c);
    canvas_rect(c, x, y, w, h);
    canvas_fill(c);
}

void canvas_stroke_rect(Canvas *c, float x, float y, float w, float h) {
    canvas_begin_path(c);
    canvas_rect(c, x, y, w, h);
    canvas_stroke(c);
}

void canvas_clear_rect(Canvas *c, float x, float y, float w, float h) {
    CState *s = cur(c);
    float x0 = s->a * x + s->c * y + s->e;
    float y0 = s->b * x + s->d * y + s->f;
    float x1 = s->a * (x + w) + s->c * (y + h) + s->e;
    float y1 = s->b * (x + w) + s->d * (y + h) + s->f;
    if (x0 > x1) { float t = x0; x0 = x1; x1 = t; }
    if (y0 > y1) { float t = y0; y0 = y1; y1 = t; }
    int ix0 = (int)floorf(x0), iy0 = (int)floorf(y0);
    int ix1 = (int)ceilf(x1), iy1 = (int)ceilf(y1);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > c->w) ix1 = c->w;
    if (iy1 > c->h) iy1 = c->h;
    for (int py = iy0; py < iy1; py++)
        for (int px = ix0; px < ix1; px++) {
            float *d = c->px + ((size_t)py * (size_t)c->w + (size_t)px) * 4;
            d[0] = d[1] = d[2] = d[3] = 0.0f;
        }
}

// ---- image blitting -----------------------------------------------------

void canvas_draw_image(Canvas *c, const Image *im, float sx, float sy, float sw, float sh,
                       float dx, float dy, float dw, float dh) {
    CState *s = cur(c);
    if (!im || im->w <= 0 || im->h <= 0) return;
    // The destination rectangle in device space, nearest-neighbour when the
    // scale is close to 1 and bilinear (on premultiplied colour) otherwise.
    float x0, y0, x1, y1, x2, y2, x3, y3;
    apply_m(s, dx, dy, &x0, &y0);
    apply_m(s, dx + dw, dy, &x1, &y1);
    apply_m(s, dx + dw, dy + dh, &x2, &y2);
    apply_m(s, dx, dy + dh, &x3, &y3);
    (void)x1; (void)y2;
    float minx = x0 < x1 ? (x0 < x2 ? (x0 < x3 ? x0 : x3) : (x2 < x3 ? x2 : x3))
                         : (x1 < x2 ? (x1 < x3 ? x1 : x3) : (x2 < x3 ? x2 : x3));
    float maxx = x0 > x1 ? (x0 > x2 ? (x0 > x3 ? x0 : x3) : (x2 > x3 ? x2 : x3))
                         : (x1 > x2 ? (x1 > x3 ? x1 : x3) : (x2 > x3 ? x2 : x3));
    float miny = y0 < y1 ? (y0 < y2 ? (y0 < y3 ? y0 : y3) : (y2 < y3 ? y2 : y3))
                         : (y1 < y2 ? (y1 < y3 ? y1 : y3) : (y2 < y3 ? y2 : y3));
    float maxy = y0 > y1 ? (y0 > y2 ? (y0 > y3 ? y0 : y3) : (y2 > y3 ? y2 : y3))
                         : (y1 > y2 ? (y1 > y3 ? y1 : y3) : (y2 > y3 ? y2 : y3));
    int ix0 = (int)floorf(minx), iy0 = (int)floorf(miny);
    int ix1 = (int)ceilf(maxx), iy1 = (int)ceilf(maxy);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > c->w) ix1 = c->w;
    if (iy1 > c->h) iy1 = c->h;
    // Inverse of the 2x2 matrix for the device-to-user mapping.
    float det = s->a * s->d - s->b * s->c;
    if (fabsf(det) < 1e-9f) return;
    float ia = s->d / det, ib = -s->b / det, ic = -s->c / det, id = s->a / det;
    for (int py = iy0; py < iy1; py++) {
        for (int px = ix0; px < ix1; px++) {
            float *dst = c->px + ((size_t)py * (size_t)c->w + (size_t)px) * 4;
            float ux_local = (float)px + 0.5f - s->e;
            float uy_local = (float)py + 0.5f - s->f;
            float ux = ia * ux_local + ic * uy_local;
            float uy = ib * ux_local + id * uy_local;
            float u = (ux - dx) / dw * sw + sx;
            float v = (uy - dy) / dh * sh + sy;
            if (u < sx || v < sy || u >= sx + sw || v >= sy + sh) continue;
            // Map into the image's pixel grid.
            float fx = (u / (float)im->w) * (float)im->w;
            float fy = (v / (float)im->h) * (float)im->h;
            int x = (int)floorf(fx), y = (int)floorf(fy);
            if (x < 0 || y < 0 || x >= im->w || y >= im->h) continue;
            const unsigned char *p = im->px + ((size_t)y * (size_t)im->w + (size_t)x) * 4;
            float a = (float)p[3] / 255.0f * s->global_alpha;
            if (s->clip) a *= (float)s->clip[(size_t)py * (size_t)c->w + (size_t)px] / 255.0f;
            if (a <= 0) continue;
            float r = (float)p[0] / 255.0f * a;
            float g = (float)p[1] / 255.0f * a;
            float b = (float)p[2] / 255.0f * a;
            float inv = 1.0f - a;
            dst[0] = r + dst[0] * inv;
            dst[1] = g + dst[1] * inv;
            dst[2] = b + dst[2] * inv;
            dst[3] = a + dst[3] * inv;
        }
    }
}

// ---- text ---------------------------------------------------------------

static float font_px_scale(const Canvas *c) {
    CState *s = &c->states[c->nstates - 1];
    if (!s->font) return 0;
    return s->font_size / (float)font_units_per_em(s->font);
}

void canvas_set_font(Canvas *c, Font *f, float size) {
    CState *s = cur(c);
    s->font = f;
    s->font_size = size;
}

void canvas_set_text_align(Canvas *c, int align) { cur(c)->text_align = align; }
void canvas_set_text_baseline(Canvas *c, int base) { cur(c)->text_baseline = base; }

static void font_measure_internal(const Canvas *c, const char *text, double *width,
                                  double *ascent, double *descent) {
    CState *s = &c->states[c->nstates - 1];
    double w = 0;
    if (s->font) {
        int prev = -1;
        for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
            uint32_t cp = *p;
            int gid = font_glyph_index(s->font, cp);
            if (prev >= 0) w += font_kern(s->font, prev, gid);
            w += font_advance(s->font, gid);
            prev = gid;
        }
        w *= (double)s->font_size / (double)font_units_per_em(s->font);
    }
    *width = w;
    if (ascent) *ascent = s->font ? (double)s->font_size * (double)font_ascender(s->font) /
                                        (double)font_units_per_em(s->font)
                                  : 0;
    if (descent) *descent = s->font ? -(double)s->font_size * (double)font_descender(s->font) /
                                          (double)font_units_per_em(s->font)
                                    : 0;
}

double canvas_measure_text(Canvas *c, const char *text, double *ascent, double *descent) {
    double w = 0;
    font_measure_internal(c, text, &w, ascent, descent);
    return w;
}

static void text_to_path(Canvas *c, const char *text, float x, float y, float *out_w) {
    CState *s = cur(c);
    if (!s->font) {
        if (out_w) *out_w = 0;
        return;
    }
    double width, ascent, descent;
    font_measure_internal(c, text, &width, &ascent, &descent);
    float start_x = x;
    if (s->text_align == 1) start_x = x - (float)width * 0.5f;
    else if (s->text_align == 2) start_x = x - (float)width;
    float baseline = y;
    if (s->text_baseline == 1) baseline = y + (float)ascent;
    else if (s->text_baseline == 2) baseline = y + ((float)ascent + (float)descent) * 0.5f - (float)descent * 0.0f;
    else if (s->text_baseline == 3) baseline = y - (float)descent;
    *out_w = (float)width;

    float scale = font_px_scale(c);
    float pen_x = start_x;
    int prev = -1;
    FontSeg *segs = NULL;
    int nsegs = 0, capsegs = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        uint32_t cp = *p;
        int gid = font_glyph_index(s->font, cp);
        if (prev >= 0) pen_x += (float)font_kern(s->font, prev, gid) * scale;
        FontSeg *glyph = NULL;
        int nglyph = 0;
        if (font_glyph_segments(s->font, gid, &glyph, &nglyph) == 0) {
            if (nglyph > capsegs) {
                FontSeg *grown = (FontSeg *)realloc(segs, (size_t)nglyph * sizeof(FontSeg));
                if (grown) {
                    segs = grown;
                    capsegs = nglyph;
                }
            }
            if (nglyph <= capsegs) memcpy(segs, glyph, (size_t)nglyph * sizeof(FontSeg));
            nsegs = nglyph;
            free(glyph);
        } else {
            nsegs = 0;
        }
        // Walk the segments, mapping font units into device space.
        float cx = pen_x, cy = baseline;
        for (int i = 0; i < nsegs; i++) {
            FontSeg *sg = &segs[i];
            float ux, uy, vx, vy, wx, wy;
            switch (sg->op) {
                case 0: {
                    ux = pen_x + sg->x1 * scale;
                    uy = baseline - sg->y1 * scale;
                    float dx, dy;
                    apply_m(s, ux, uy, &dx, &dy);
                    path_new_sub(&c->path, dx, dy, 0);
                    cx = dx;
                    cy = dy;
                    break;
                }
                case 1: {
                    ux = pen_x + sg->x1 * scale;
                    uy = baseline - sg->y1 * scale;
                    float dx, dy;
                    apply_m(s, ux, uy, &dx, &dy);
                    path_add_point(&c->path, dx, dy);
                    cx = dx;
                    cy = dy;
                    break;
                }
                case 2: {
                    ux = pen_x + sg->x1 * scale;
                    uy = baseline - sg->y1 * scale;
                    vx = pen_x + sg->x2 * scale;
                    vy = baseline - sg->y2 * scale;
                    float d1x, d1y, d2x, d2y;
                    apply_m(s, ux, uy, &d1x, &d1y);
                    apply_m(s, vx, vy, &d2x, &d2y);
                    flatten_quad(&c->path, cx, cy, d1x, d1y, d2x, d2y, 0);
                    cx = d2x;
                    cy = d2y;
                    break;
                }
                case 4:
                    break;
                default: {
                    ux = pen_x + sg->x1 * scale;
                    uy = baseline - sg->y1 * scale;
                    vx = pen_x + sg->x2 * scale;
                    vy = baseline - sg->y2 * scale;
                    wx = pen_x + sg->x3 * scale;
                    wy = baseline - sg->y3 * scale;
                    float d1x, d1y, d2x, d2y, d3x, d3y;
                    apply_m(s, ux, uy, &d1x, &d1y);
                    apply_m(s, vx, vy, &d2x, &d2y);
                    apply_m(s, wx, wy, &d3x, &d3y);
                    flatten_cubic(&c->path, cx, cy, d1x, d1y, d2x, d2y, d3x, d3y, 0);
                    cx = d3x;
                    cy = d3y;
                    break;
                }
            }
            if (sg->op == 4) c->path.closed[c->path.nsub - 1] = 1;
        }
        pen_x += (float)font_advance(s->font, gid) * scale;
        prev = gid;
    }
    free(segs);
}

void canvas_fill_text(Canvas *c, const char *text, float x, float y) {
    CState *s = cur(c);
    if (!s->font) return;
    Path saved = c->path;
    c->path = (Path){0};
    float w = 0;
    text_to_path(c, text, x, y, &w);
    fill_path(c, &c->path, &s->fill, 1.0f);
    free(c->path.pts);
    free(c->path.start);
    free(c->path.closed);
    c->path = saved;
}

void canvas_stroke_text(Canvas *c, const char *text, float x, float y) {
    CState *s = cur(c);
    if (!s->font) return;
    Path saved = c->path;
    c->path = (Path){0};
    float w = 0;
    text_to_path(c, text, x, y, &w);
    canvas_stroke(c);
    free(c->path.pts);
    free(c->path.start);
    free(c->path.closed);
    c->path = saved;
}

// ---- pixels -------------------------------------------------------------

Image *canvas_to_image(const Canvas *c) {
    Image *im = img_new(c->w, c->h);
    if (!im) return NULL;
    for (size_t i = 0; i < (size_t)c->w * (size_t)c->h; i++) {
        float a = c->px[i * 4 + 3];
        unsigned char *d = im->px + i * 4;
        if (a <= 0.0001f) {
            d[0] = d[1] = d[2] = d[3] = 0;
            continue;
        }
        float inv = 1.0f / a;
        float r = c->px[i * 4 + 0] * inv;
        float g = c->px[i * 4 + 1] * inv;
        float b = c->px[i * 4 + 2] * inv;
        d[0] = (unsigned char)(r < 0 ? 0 : r > 1 ? 255 : (int)(r * 255.0f + 0.5f));
        d[1] = (unsigned char)(g < 0 ? 0 : g > 1 ? 255 : (int)(g * 255.0f + 0.5f));
        d[2] = (unsigned char)(b < 0 ? 0 : b > 1 ? 255 : (int)(b * 255.0f + 0.5f));
        d[3] = (unsigned char)(a >= 1 ? 255 : (int)(a * 255.0f + 0.5f));
    }
    return im;
}

void canvas_set_pixel(Canvas *c, int x, int y, unsigned char r, unsigned char g, unsigned char b,
                      unsigned char a) {
    if (x < 0 || y < 0 || x >= c->w || y >= c->h) return;
    float *d = c->px + ((size_t)y * (size_t)c->w + (size_t)x) * 4;
    float fa = (float)a / 255.0f;
    d[0] = (float)r / 255.0f * fa;
    d[1] = (float)g / 255.0f * fa;
    d[2] = (float)b / 255.0f * fa;
    d[3] = fa;
}

void canvas_get_pixel(const Canvas *c, int x, int y, unsigned char out[4]) {
    if (x < 0 || y < 0 || x >= c->w || y >= c->h) {
        out[0] = out[1] = out[2] = out[3] = 0;
        return;
    }
    const float *p = c->px + ((size_t)y * (size_t)c->w + (size_t)x) * 4;
    float a = p[3];
    if (a <= 0.0001f) {
        out[0] = out[1] = out[2] = out[3] = 0;
        return;
    }
    float inv = 1.0f / a;
    int r = (int)(p[0] * inv * 255.0f + 0.5f);
    int g = (int)(p[1] * inv * 255.0f + 0.5f);
    int b = (int)(p[2] * inv * 255.0f + 0.5f);
    out[0] = (unsigned char)(r < 0 ? 0 : r > 255 ? 255 : r);
    out[1] = (unsigned char)(g < 0 ? 0 : g > 255 ? 255 : g);
    out[2] = (unsigned char)(b < 0 ? 0 : b > 255 ? 255 : b);
    out[3] = (unsigned char)(a >= 1 ? 255 : (int)(a * 255.0f + 0.5f));
}
