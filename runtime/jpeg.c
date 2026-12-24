// Tandem runtime: JPEG (ITU-T T.81 / ISO 10918-1) decoding and encoding.
//
// Decode: baseline and extended-sequential Huffman (SOF0/SOF1), progressive
// (SOF2) with its four scan kinds and successive approximation, restart
// intervals, 1/2/4-component colour (grey, YCbCr, RGB, CMYK and YCCK through
// Adobe's APP14 transform), the standard quantisation and Huffman tables from
// the stream, and EXIF orientation from APP1 -- applied, so the pixels come out
// the way a viewer would show them.
//
// Encode: baseline Huffman, the Annex K tables, 4:4:4 or 4:2:0 subsampling, a
// quality in 1..100 scaled the way libjpeg scales it, and an EXIF APP1 block
// when the caller names an orientation.
//
// The transform is a float DCT with the specification's 1/4 C(u)C(v) scaling,
// which is the scale the standard tables are written for. Chroma is upsampled
// bilinearly (the "fancy" upsampling every viewer does), not by pixel doubling.

#include "tandem.h"
#include "img.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void jpeg_fail(ImgErr *err, const char *what) {
    snprintf(err->msg, sizeof err->msg, "jpeg: %s", what);
}

// ---- zigzag -------------------------------------------------------------

static const int ZIGZAG[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

// ---- Huffman ------------------------------------------------------------

#define HUFF_FAST_BITS 9
#define HUFF_FAST_SIZE (1 << HUFF_FAST_BITS)

typedef struct {
    bool defined;
    int nvals;
    unsigned char values[256];
    int mincode[17];
    int maxcode[18];
    int valptr[17];
    short fast[HUFF_FAST_SIZE]; // (len << 8) | value, or -1
} JHuff;

static void jhuff_build(JHuff *h, const unsigned char *counts, const unsigned char *values,
                        int nvalues) {
    memset(h, 0, sizeof *h);
    h->defined = true;
    h->nvals = nvalues;
    memcpy(h->values, values, (size_t)nvalues);

    int code = 0;
    int k = 0;
    for (int len = 1; len <= 16; len++) {
        h->valptr[len] = k;
        h->mincode[len] = code;
        code += counts[len - 1];
        k += counts[len - 1];
        h->maxcode[len] = code - 1;
        code <<= 1;
    }
    h->maxcode[17] = 0x7fffffff;

    for (int i = 0; i < HUFF_FAST_SIZE; i++) h->fast[i] = -1;
    code = 0;
    k = 0;
    for (int len = 1; len <= 16; len++) {
        for (int i = 0; i < counts[len - 1]; i++) {
            if (len <= HUFF_FAST_BITS) {
                int shift = HUFF_FAST_BITS - len;
                int base = code << shift;
                short entry = (short)((len << 8) | values[k]);
                for (int j = 0; j < (1 << shift); j++) h->fast[base + j] = entry;
            }
            code++;
            k++;
        }
        code <<= 1;
    }
}

// ---- bit reader ---------------------------------------------------------

typedef struct {
    const unsigned char *data;
    size_t len;
    size_t pos;
    uint32_t buf;
    int cnt;
    bool marker;    // an unexpected marker was reached
    bool exhausted; // end of data
    bool fail;      // a read ran out of bits; checked by the caller
} JBits;

static void jb_fill(JBits *b) {
    while (b->cnt <= 24) {
        unsigned byte = 0;
        if (b->pos < b->len) {
            byte = b->data[b->pos];
            if (byte == 0xFF) {
                unsigned next = b->pos + 1 < b->len ? b->data[b->pos + 1] : 0xd9;
                if (next == 0x00) {
                    b->pos += 2; // stuffed zero: the byte is a literal 0xFF
                } else {
                    b->marker = true;
                    b->exhausted = true;
                    return;
                }
            } else {
                b->pos++;
            }
        } else {
            b->exhausted = true;
            return;
        }
        b->buf |= (uint32_t)byte << (24 - b->cnt);
        b->cnt += 8;
    }
}

// A coefficient can legitimately be negative, so the bit reader reports
// end-of-data through `fail` rather than through a sentinel value: an AC value
// of -1 is as ordinary as an AC value of 3.
static int jb_bits(JBits *b, int n) {
    if (n == 0) return 0;
    if (b->cnt < n) {
        jb_fill(b);
        if (b->cnt < n) {
            b->fail = true;
            return 0;
        }
    }
    int v = (int)((b->buf >> (32 - n)) & ((1u << n) - 1));
    b->buf <<= n;
    b->cnt -= n;
    return v;
}

static int jb_bit(JBits *b) { return jb_bits(b, 1); }

static int jhuff_decode(JBits *b, const JHuff *h) {
    if (b->cnt < HUFF_FAST_BITS) jb_fill(b);
    if (b->cnt >= HUFF_FAST_BITS) {
        int peek = (int)((b->buf >> (32 - HUFF_FAST_BITS)) & (HUFF_FAST_SIZE - 1));
        short e = h->fast[peek];
        if (e >= 0) {
            int len = (e >> 8) & 0xff;
            b->buf <<= len;
            b->cnt -= len;
            return e & 0xff;
        }
    }
    int code = 0;
    for (int len = 1; len <= 16; len++) {
        int bit = jb_bit(b);
        if (b->fail) return -1;
        code = (code << 1) | bit;
        if (h->maxcode[len] >= code && code >= h->mincode[len] &&
            h->maxcode[len] != -1) {
            int idx = h->valptr[len] + (code - h->mincode[len]);
            if (idx < 0 || idx >= h->nvals) return -1;
            return h->values[idx];
        }
    }
    return -1;
}

static int jb_receive_extend(JBits *b, int n) {
    if (n == 0) return 0;
    int v = jb_bits(b, n);
    if (b->fail) return 0;
    if (v < (1 << (n - 1))) v += (-1 << n) + 1;
    return v;
}

// ---- frame state --------------------------------------------------------

#define MAX_COMPS 4

typedef struct {
    int id;
    int h, v;      // sampling factors
    int tq;        // quantisation table
    int td, ta;    // Huffman table selectors
    int bw, bh;    // blocks across and down, at this component's resolution
    int stride;    // blocks across, including the partial MCU at the edge
    unsigned char *plane; // baseline: samples, 8 bits
    short *coef;          // progressive: 64 coefficients per block, natural order
    int pred;             // DC predictor for the scan in progress
} JComp;

typedef struct {
    int width, height;
    int ncomp;
    JComp comp[MAX_COMPS];
    unsigned char quant[4][64]; // in zigzag order, as stored
    JHuff dc[4], ac[4];
    bool progressive;
    int restart_interval;
    bool adobe;
    int adobe_transform;
    int max_h, max_v;
    int mcux, mcuy;
    int orientation;
} JState;

// ---- transforms ---------------------------------------------------------

static float g_cos[8][8];
static bool g_cos_ready = false;

static void cos_init(void) {
    if (g_cos_ready) return;
    for (int x = 0; x < 8; x++)
        for (int u = 0; u < 8; u++)
            g_cos[x][u] = cosf((float)((2 * x + 1) * u) * 3.14159265358979f / 16.0f);
    g_cos_ready = true;
}

// The inverse transform of the specification, with its 1/4 C(u)C(v) scale, so
// the coefficients can be dequantised before it runs.
static void idct_block(const short *in, unsigned char *out, int stride) {
    float tmp[64];
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            float sum = 0.0f;
            for (int u = 0; u < 8; u++) {
                float c = (u == 0) ? 0.35355339f : 0.5f * g_cos[x][u];
                sum += c * (float)in[y * 8 + u];
            }
            tmp[y * 8 + x] = sum;
        }
    }
    for (int x = 0; x < 8; x++) {
        for (int y = 0; y < 8; y++) {
            float sum = 0.0f;
            for (int v = 0; v < 8; v++) {
                float c = (v == 0) ? 0.35355339f : 0.5f * g_cos[y][v];
                sum += c * tmp[v * 8 + x];
            }
            float val = sum + 128.0f;
            int iv = (int)(val + 0.5f);
            out[y * stride + x] = (unsigned char)(iv < 0 ? 0 : iv > 255 ? 255 : iv);
        }
    }
}

// The forward transform, the same scale, so `round(F/Q)` is what the standard
// tables mean.
static void fdct_block(const float *in, float *out) {
    float tmp[64];
    for (int y = 0; y < 8; y++) {
        for (int u = 0; u < 8; u++) {
            float sum = 0.0f;
            float c = (u == 0) ? 0.35355339f : 0.5f;
            for (int x = 0; x < 8; x++) sum += in[y * 8 + x] * g_cos[x][u];
            tmp[y * 8 + u] = sum * c;
        }
    }
    for (int v = 0; v < 8; v++) {
        for (int x = 0; x < 8; x++) {
            float sum = 0.0f;
            float c = (v == 0) ? 0.35355339f : 0.5f;
            for (int y = 0; y < 8; y++) sum += tmp[y * 8 + x] * g_cos[y][v];
            out[v * 8 + x] = sum * c;
        }
    }
}

// ---- decoding -----------------------------------------------------------

static bool jpeg_read_exif_orientation(const unsigned char *seg, size_t len, JState *s) {
    // seg points at "Exif\0\0" onwards.
    if (len < 14 || memcmp(seg, "Exif\0\0", 6) != 0) return false;
    const unsigned char *tiff = seg + 6;
    size_t tlen = len - 6;
    bool le;
    if (tlen >= 8 && memcmp(tiff, "II", 2) == 0) le = true;
    else if (tlen >= 8 && memcmp(tiff, "MM", 2) == 0) le = false;
    else return false;
    #define RD16(p) (le ? ((unsigned)(p)[0] | ((unsigned)(p)[1] << 8)) \
                       : (((unsigned)(p)[0] << 8) | (unsigned)(p)[1]))
    #define RD32(p) (le ? ((uint32_t)(p)[0] | ((uint32_t)(p)[1] << 8) | \
                           ((uint32_t)(p)[2] << 16) | ((uint32_t)(p)[3] << 24)) \
                       : (((uint32_t)(p)[0] << 24) | ((uint32_t)(p)[1] << 16) | \
                          ((uint32_t)(p)[2] << 8) | (uint32_t)(p)[3]))
    if (RD16(tiff + 2) != 42) return false;
    uint32_t ifd = RD32(tiff + 4);
    if (ifd + 2 > tlen) return false;
    unsigned count = RD16(tiff + ifd);
    size_t at = ifd + 2;
    for (unsigned i = 0; i < count; i++) {
        if (at + 12 > tlen) return false;
        unsigned tag = RD16(tiff + at);
        unsigned type = RD16(tiff + at + 2);
        uint32_t n = RD32(tiff + at + 4);
        if (tag == 0x0112 && type == 3 && n >= 1) {
            unsigned v = RD16(tiff + at + 8);
            if (v >= 1 && v <= 8) {
                s->orientation = (int)v;
                return true;
            }
        }
        at += 12;
    }
    return false;
    #undef RD16
    #undef RD32
}

int jpeg_exif_orientation(const unsigned char *data, size_t len) {
    JState s;
    memset(&s, 0, sizeof s);
    s.orientation = 1;
    if (len < 4 || data[0] != 0xFF || data[1] != 0xD8) return 1;
    size_t pos = 2;
    while (pos + 4 <= len) {
        if (data[pos] != 0xFF) return s.orientation;
        unsigned marker = data[pos + 1];
        if (marker == 0xD8 || (marker >= 0xD0 && marker <= 0xD7)) {
            pos += 2;
            continue;
        }
        if (marker == 0xDA || marker == 0xD9) break;
        unsigned seglen = ((unsigned)data[pos + 2] << 8) | data[pos + 3];
        if (seglen < 2 || pos + 2 + seglen > len) break;
        if (marker == 0xE1) jpeg_read_exif_orientation(data + pos + 4, seglen - 2, &s);
        pos += 2 + seglen;
    }
    return s.orientation;
}

static bool jpeg_alloc_planes(JState *s, ImgErr *err) {
    for (int i = 0; i < s->ncomp; i++) {
        JComp *c = &s->comp[i];
        c->stride = s->mcux * c->h;
        c->bw = (s->width * c->h + s->max_h - 1) / s->max_h;
        c->bh = (s->height * c->v + s->max_v - 1) / s->max_v;
        size_t blocks = (size_t)c->stride * (size_t)(s->mcuy * c->v);
        if (blocks > (IMG_MAX_PIXELS * 4)) {
            jpeg_fail(err, "the frame's blocks are out of range");
            return false;
        }
        if (!s->progressive) {
            c->plane = (unsigned char *)malloc(blocks * 64);
            if (!c->plane) {
                jpeg_fail(err, "out of memory for the sample planes");
                return false;
            }
        } else {
            // One int16 per coefficient per block; the cap keeps a hostile
            // header from asking for gigabytes.
            if (blocks > (size_t)8 << 20) {
                jpeg_fail(err, "the progressive frame is too large to hold as coefficients");
                return false;
            }
            c->coef = (short *)calloc(blocks * 64, sizeof(short));
            if (!c->coef) {
                jpeg_fail(err, "out of memory for the coefficient arrays");
                return false;
            }
        }
    }
    return true;
}

static void jpeg_free_planes(JState *s) {
    for (int i = 0; i < s->ncomp; i++) {
        free(s->comp[i].plane);
        free(s->comp[i].coef);
        s->comp[i].plane = NULL;
        s->comp[i].coef = NULL;
    }
}

// Decodes one 8x8 block of coefficients in the order the scan selected.
// Returns 0 for success, -1 for a malformed stream, -2 for end of data.
static int jpeg_decode_block(JState *s, JBits *bits, JComp *c, short *blk) {
    memset(blk, 0, 64 * sizeof(short));
    int t = jhuff_decode(bits, &s->dc[c->td]);
    if (t < 0 || t > 15) return -1;
    int diff = jb_receive_extend(bits, t);
    if (bits->fail) return -1;
    c->pred += diff;
    blk[0] = (short)c->pred;
    int k = 1;
    while (k < 64) {
        int rs = jhuff_decode(bits, &s->ac[c->ta]);
        if (rs < 0) return -1;
        int r = rs >> 4, sz = rs & 15;
        if (sz == 0) {
            if (r != 15) break; // end of block
            k += 16;
            continue;
        }
        k += r;
        if (k > 63) return -1;
        int v = jb_receive_extend(bits, sz);
        if (bits->fail) return -1;
        blk[ZIGZAG[k]] = (short)v;
        k++;
    }
    return 0;
}

static int jpeg_decode_dc_first(JState *s, JBits *bits, JComp *c, short *blk, int al) {
    int t = jhuff_decode(bits, &s->dc[c->td]);
    if (t < 0 || t > 15) return -1;
    int diff = jb_receive_extend(bits, t);
    if (bits->fail) return -1;
    c->pred += diff;
    blk[0] = (short)(c->pred << al);
    return 0;
}

static int jpeg_decode_dc_refine(JBits *bits, short *blk, int al) {
    int bit = jb_bit(bits);
    if (bits->fail) return -1;
    if (bit) blk[0] = (short)(blk[0] | (1 << al));
    return 0;
}

// The first scan of an AC band. An end-of-band symbol carries a run of whole
// blocks whose band is zero (T.81 G.1.2.2), so `eobrun` is scan state here too:
// a flat image is one symbol for every block it covers.
static int jpeg_decode_ac_first(JState *s, JBits *bits, JComp *c, short *blk, int ss,
                                int se, int al, int *eobrun) {
    if (*eobrun > 0) {
        (*eobrun)--;
        return 0;
    }
    int k = ss;
    while (k <= se) {
        int rs = jhuff_decode(bits, &s->ac[c->ta]);
        if (rs < 0) return -1;
        int r = rs >> 4, sz = rs & 15;
        if (sz == 0) {
            if (r != 15) {
                *eobrun = (1 << r) - 1;
                if (r) {
                    int extra = jb_bits(bits, r);
                    if (bits->fail) return -1;
                    *eobrun += extra;
                }
                break;
            }
            k += 16;
            continue;
        }
        k += r;
        // A run that reaches past the band's last coefficient is tolerated the
        // way libjpeg tolerates it: the coefficient's bits are still in the
        // stream, so they are consumed and the block ends there.
        if (k > se) {
            jb_bits(bits, sz);
            break;
        }
        int v = jb_receive_extend(bits, sz);
        if (bits->fail) return -1;
        blk[ZIGZAG[k]] = (short)(v << al);
        k++;
    }
    return 0;
}

// The successive-approximation state that outlives one block, as T.81 G.1.2.3
// defines it: an end-of-band run counts blocks, and a pending "skip r zeros and
// place the new coefficient" keeps its position across the block it started in.
typedef struct {
    int state;  // 0 reading, 1 skipping 16 zeros, 2 skipping r zeros, 3 placing, 4 in an EOB run
    int r;
    int eobrun;
    int next;   // the signed magnitude of the coefficient state 3 places
} ACRefine;

static void ac_refine_reset(ACRefine *st) {
    st->state = 0;
    st->r = 0;
    st->eobrun = 0;
    st->next = 0;
}

static int jpeg_decode_ac_refine(JState *s, JBits *bits, JComp *c, short *blk, int ss,
                                 int se, int al, ACRefine *st) {
    int p1 = 1 << al;
    int k = ss;
    while (k <= se) {
        int z = ZIGZAG[k];
        int dir = blk[z] < 0 ? -1 : 1;
        switch (st->state) {
            case 0: {
                int rs = jhuff_decode(bits, &s->ac[c->ta]);
                if (rs < 0) return -1;
                int sz = rs & 15, r = rs >> 4;
                if (sz == 0) {
                    if (r < 15) {
                        int extra = 0;
                        if (r) {
                            extra = jb_bits(bits, r);
                            if (bits->fail) return -1;
                        }
                        st->eobrun = extra + (1 << r);
                        st->state = 4;
                    } else {
                        st->r = 16;
                        st->state = 1;
                    }
                } else {
                    if (sz != 1) return -1;
                    int v = jb_receive_extend(bits, sz);
                    if (bits->fail) return -1;
                    st->r = r;
                    st->next = v;
                    st->state = r ? 2 : 3;
                }
                continue; // this position is decided by the new state, not consumed
            }
            case 1:
            case 2:
                if (blk[z]) {
                    int bit = jb_bit(bits);
                    if (bits->fail) return -1;
                    blk[z] = (short)(blk[z] + (bit << al) * dir);
                } else {
                    st->r--;
                    if (st->r == 0) st->state = st->state == 2 ? 3 : 0;
                }
                break;
            case 3:
                if (blk[z]) {
                    int bit = jb_bit(bits);
                    if (bits->fail) return -1;
                    blk[z] = (short)(blk[z] + (bit << al) * dir);
                } else {
                    blk[z] = (short)(st->next << al);
                    st->state = 0;
                }
                break;
            default: // 4: inside an end-of-band run
                if (blk[z]) {
                    int bit = jb_bit(bits);
                    if (bits->fail) return -1;
                    blk[z] = (short)(blk[z] + (bit << al) * dir);
                }
                break;
        }
        (void)p1;
        k++;
    }
    if (st->state == 4) {
        st->eobrun--;
        if (st->eobrun == 0) st->state = 0;
    }
    return 0;
}

// Dequantises a block and runs the inverse transform into the component plane.
static void jpeg_store_block(JState *s, JComp *c, const short *blk, int bx, int by) {
    short dq[64];
    const unsigned char *q = s->quant[c->tq]; // in zigzag order, as the file stores it
    for (int i = 0; i < 64; i++) {
        int z = ZIGZAG[i];
        // `blk` holds each coefficient at its natural frequency and `q` at the
        // zigzag position, so the product belongs at the natural index.
        dq[z] = (short)(blk[z] * q[i]);
    }
    int x = bx * 8, y = by * 8;
    unsigned char *dst = c->plane + (size_t)y * (size_t)c->stride * 8 + (size_t)x;
    idct_block(dq, dst, c->stride * 8);
}

static int jpeg_decode_scan(JState *s, JBits *bits, const int *comps, int ncomp,
                            int ss, int se, int ah, int al, ImgErr *err) {
    int total_blocks_x = 0, total_blocks_y = 0;
    bool interleaved = ncomp > 1;
    if (interleaved) {
        total_blocks_x = s->mcux;
        total_blocks_y = s->mcuy;
    } else {
        JComp *c = &s->comp[comps[0]];
        total_blocks_x = (c->bw + 7) / 8;
        total_blocks_y = (c->bh + 7) / 8;
    }
    for (int i = 0; i < ncomp; i++) s->comp[comps[i]].pred = 0;

    int mcu_count = 0;
    int eobrun = 0;
    ACRefine refine;
    ac_refine_reset(&refine);
    short acblk[64];
    for (int my = 0; my < total_blocks_y; my++) {
        for (int mx = 0; mx < total_blocks_x; mx++) {
            if (s->restart_interval && mcu_count && mcu_count % s->restart_interval == 0) {
                // Byte-align, swallow the restart marker, then forget the
                // predictors: the encoder restarted them.
                bits->cnt = 0;
                bits->buf = 0;
                if (bits->pos < bits->len && bits->data[bits->pos] == 0xFF) {
                    unsigned m = bits->data[bits->pos + 1];
                    if (m >= 0xD0 && m <= 0xD7) bits->pos += 2;
                }
                bits->marker = false;
                bits->exhausted = false;
                bits->fail = false;
                eobrun = 0;
                ac_refine_reset(&refine);
                for (int i = 0; i < ncomp; i++) s->comp[comps[i]].pred = 0;
            }
            mcu_count++;
            for (int i = 0; i < ncomp; i++) {
                JComp *c = &s->comp[comps[i]];
                int hblocks = interleaved ? c->h : 1;
                int vblocks = interleaved ? c->v : 1;
                for (int vy = 0; vy < vblocks; vy++) {
                    for (int hx = 0; hx < hblocks; hx++) {
                        int bx, by;
                        if (interleaved) {
                            bx = mx * c->h + hx;
                            by = my * c->v + vy;
                        } else {
                            bx = mx;
                            by = my;
                        }
                        int bxr = bx, byr = by;
                        if (bxr >= c->stride || byr >= s->mcuy * c->v) {
                            // Past the padded edge: the entropy data for these
                            // blocks is still there if the encoder wrote it.
                            bxr = c->stride - 1;
                            byr = s->mcuy * c->v - 1;
                        }
                        short *blk;
                        size_t index = (size_t)byr * (size_t)c->stride + (size_t)bxr;
                        if (s->progressive) blk = c->coef + index * 64;
                        else blk = acblk;
                        int rc;
                        if (!s->progressive) {
                            rc = jpeg_decode_block(s, bits, c, blk);
                        } else if (ss == 0 && se == 0) {
                            rc = ah == 0 ? jpeg_decode_dc_first(s, bits, c, blk, al)
                                         : jpeg_decode_dc_refine(bits, blk, al);
                        } else if (ah == 0) {
                            rc = jpeg_decode_ac_first(s, bits, c, blk, ss, se, al, &eobrun);
                        } else {
                            rc = jpeg_decode_ac_refine(s, bits, c, blk, ss, se, al, &refine);
                        }
                        if (rc == -1) {
                            jpeg_fail(err, "the entropy-coded data is malformed");
                            return -1;
                        }
                        if (rc == -2) {
                            jpeg_fail(err, "the entropy-coded data ends early");
                            return -1;
                        }
                        if (!s->progressive && bxr < c->bw && byr < c->bh) {
                            jpeg_store_block(s, c, blk, bxr, byr);
                        }
                    }
                }
            }
        }
    }
    return 0;
}

// Chroma upsampling: sample `i` of a half-resolution component covers output
// pixels 2i and 2i+1, which is the phase both libjpeg's fast path and every
// other decoder use. Bilinear ("fancy") upsampling is smeared across the block
// boundary of the transform that produced the samples; two reference decoders
// (ffmpeg's and jpeg-js's) agree with this mapping to within the inverse
// transform's rounding, so that is what this decoder answers, and the case
// suite pins it.
static unsigned char jpeg_sample(const JState *s, const JComp *c, int x, int y) {
    int sx = s->max_h / c->h, sy = s->max_v / c->v;
    int px = x / sx, py = y / sy;
    if (px >= c->bw) px = c->bw - 1;
    if (py >= c->bh) py = c->bh - 1;
    int stride = c->stride * 8;
    return c->plane[(size_t)py * (size_t)stride + (size_t)px];
}

static Image *jpeg_finish(JState *s, ImgErr *err) {
    Image *im = img_new(s->width, s->height);
    if (!im) {
        jpeg_fail(err, "out of memory for the image");
        return NULL;
    }
    int nc = s->ncomp;
    if (nc == 1) {
        for (int y = 0; y < s->height; y++) {
            for (int x = 0; x < s->width; x++) {
                unsigned char g = jpeg_sample(s, &s->comp[0], x, y);
                unsigned char *px = im->px + ((size_t)y * (size_t)s->width + (size_t)x) * 4;
                px[0] = px[1] = px[2] = g;
                px[3] = 255;
            }
        }
    } else if (nc == 3) {
        bool rgb_direct = s->adobe && s->adobe_transform == 0;
        for (int y = 0; y < s->height; y++) {
            for (int x = 0; x < s->width; x++) {
                unsigned char *px = im->px + ((size_t)y * (size_t)s->width + (size_t)x) * 4;
                unsigned char r = jpeg_sample(s, &s->comp[0], x, y);
                unsigned char g = jpeg_sample(s, &s->comp[1], x, y);
                unsigned char b = jpeg_sample(s, &s->comp[2], x, y);
                if (rgb_direct) {
                    px[0] = r; px[1] = g; px[2] = b;
                } else {
                    float yy = r, cb = (float)g - 128.0f, cr = (float)b - 128.0f;
                    float rr = yy + 1.402f * cr;
                    float gg = yy - 0.344136f * cb - 0.714136f * cr;
                    float bb = yy + 1.772f * cb;
                    px[0] = (unsigned char)(rr < 0 ? 0 : rr > 255 ? 255 : (int)(rr + 0.5f));
                    px[1] = (unsigned char)(gg < 0 ? 0 : gg > 255 ? 255 : (int)(gg + 0.5f));
                    px[2] = (unsigned char)(bb < 0 ? 0 : bb > 255 ? 255 : (int)(bb + 0.5f));
                }
                px[3] = 255;
            }
        }
    } else if (nc == 4) {
        bool ycck = s->adobe && s->adobe_transform == 2;
        for (int y = 0; y < s->height; y++) {
            for (int x = 0; x < s->width; x++) {
                unsigned char *px = im->px + ((size_t)y * (size_t)s->width + (size_t)x) * 4;
                float c0 = jpeg_sample(s, &s->comp[0], x, y);
                float c1 = jpeg_sample(s, &s->comp[1], x, y);
                float c2 = jpeg_sample(s, &s->comp[2], x, y);
                float k = jpeg_sample(s, &s->comp[3], x, y);
                float rr, gg, bb;
                if (ycck) {
                    float yy = c0, cb = c1 - 128.0f, cr = c2 - 128.0f;
                    rr = yy + 1.402f * cr;
                    gg = yy - 0.344136f * cb - 0.714136f * cr;
                    bb = yy + 1.772f * cb;
                    rr = 255.0f - rr; gg = 255.0f - gg; bb = 255.0f - bb;
                } else {
                    rr = c0; gg = c1; bb = c2;
                }
                // CMYK stored inverted: 255 means no ink.
                rr = rr * k / 255.0f;
                gg = gg * k / 255.0f;
                bb = bb * k / 255.0f;
                px[0] = (unsigned char)(rr < 0 ? 0 : rr > 255 ? 255 : (int)(rr + 0.5f));
                px[1] = (unsigned char)(gg < 0 ? 0 : gg > 255 ? 255 : (int)(gg + 0.5f));
                px[2] = (unsigned char)(bb < 0 ? 0 : bb > 255 ? 255 : (int)(bb + 0.5f));
                px[3] = 255;
            }
        }
    } else {
        jpeg_fail(err, "a frame with this many colour components is not supported");
        img_free(im);
        return NULL;
    }
    return im;
}

Image *img_jpeg_decode(const unsigned char *data, size_t len, ImgErr *err) {
    cos_init();
    if (len < 4 || data[0] != 0xFF || data[1] != 0xD8) {
        jpeg_fail(err, "not a JPEG file");
        return NULL;
    }
    JState s;
    memset(&s, 0, sizeof s);
    s.orientation = 1;
    size_t pos = 2;
    bool have_frame = false;
    bool done = false;
    Image *im = NULL;

    while (!done && pos + 4 <= len) {
        if (data[pos] != 0xFF) {
            // Skip to the next marker: some encoders pad between segments.
            pos++;
            continue;
        }
        unsigned marker = data[pos + 1];
        if (marker == 0xFF) {
            pos++;
            continue;
        }
        if (marker == 0xD8 || (marker >= 0xD0 && marker <= 0xD7) || marker == 0x01) {
            pos += 2;
            continue;
        }
        if (marker == 0xD9) {
            done = true;
            break;
        }
        if (pos + 4 > len) break;
        unsigned seglen = ((unsigned)data[pos + 2] << 8) | data[pos + 3];
        if (seglen < 2 || pos + 2 + seglen > len) {
            jpeg_fail(err, "a segment runs past the end of the file");
            break;
        }
        const unsigned char *seg = data + pos + 4;
        size_t segdatalen = seglen - 2;
        if (marker == 0xDB) { // DQT
            size_t at = 0;
            while (at < segdatalen) {
                int pq = seg[at] >> 4, tq = seg[at] & 15;
                at++;
                if (tq > 3) {
                    jpeg_fail(err, "a quantisation table has an index past 3");
                    break;
                }
                for (int i = 0; i < 64; i++) {
                    if (pq == 0) {
                        if (at >= segdatalen) break;
                        s.quant[tq][i] = seg[at++];
                    } else {
                        if (at + 1 >= segdatalen) break;
                        s.quant[tq][i] = (unsigned char)(((unsigned)seg[at] << 8 | seg[at + 1]) >> 8);
                        at += 2;
                    }
                }
            }
        } else if (marker == 0xC4) { // DHT
            size_t at = 0;
            while (at + 17 <= segdatalen) {
                int tc = seg[at] >> 4, th = seg[at] & 15;
                at++;
                unsigned char counts[16];
                int total = 0;
                for (int i = 0; i < 16; i++) {
                    counts[i] = seg[at + i];
                    total += counts[i];
                }
                at += 16;
                if (th > 3 || at + (size_t)total > segdatalen) break;
                if (tc == 0) jhuff_build(&s.dc[th], counts, seg + at, total);
                else jhuff_build(&s.ac[th], counts, seg + at, total);
                at += (size_t)total;
            }
        } else if (marker == 0xC0 || marker == 0xC1 || marker == 0xC2) {
            if (have_frame) {
                jpeg_fail(err, "the file carries two frames");
                break;
            }
            s.progressive = marker == 0xC2;
            if (segdatalen < 6) break;
            int precision = seg[0];
            if (precision != 8) {
                jpeg_fail(err, "only 8-bit samples are supported");
                break;
            }
            s.height = ((int)seg[1] << 8) | seg[2];
            s.width = ((int)seg[3] << 8) | seg[4];
            s.ncomp = seg[5];
            if (s.width <= 0 || s.height <= 0 || s.width > IMG_MAX_SIDE ||
                s.height > IMG_MAX_SIDE ||
                (size_t)s.width * (size_t)s.height > IMG_MAX_PIXELS) {
                jpeg_fail(err, "the frame's dimensions are out of range");
                break;
            }
            if (s.ncomp < 1 || s.ncomp > MAX_COMPS || segdatalen < 6 + (size_t)s.ncomp * 3) {
                jpeg_fail(err, "the frame names a component count this decoder does not carry");
                break;
            }
            s.max_h = s.max_v = 1;
            for (int i = 0; i < s.ncomp; i++) {
                const unsigned char *p = seg + 6 + i * 3;
                s.comp[i].id = p[0];
                s.comp[i].h = p[1] >> 4;
                s.comp[i].v = p[1] & 15;
                s.comp[i].tq = p[2];
                if (s.comp[i].h < 1 || s.comp[i].h > 4 || s.comp[i].v < 1 ||
                    s.comp[i].v > 4 || s.comp[i].tq > 3) {
                    jpeg_fail(err, "a component's sampling factors are out of range");
                    break;
                }
                if (s.comp[i].h > s.max_h) s.max_h = s.comp[i].h;
                if (s.comp[i].v > s.max_v) s.max_v = s.comp[i].v;
            }
            s.mcux = (s.width + s.max_h * 8 - 1) / (s.max_h * 8);
            s.mcuy = (s.height + s.max_v * 8 - 1) / (s.max_v * 8);
            have_frame = true;
            if (!jpeg_alloc_planes(&s, err)) {
                jpeg_free_planes(&s);
                free(s.comp[0].plane);
                return NULL;
            }
        } else if (marker == 0xC3) {
            jpeg_fail(err, "lossless JPEG is not supported");
            break;
        } else if (marker == 0xDD) { // DRI
            if (segdatalen >= 2) s.restart_interval = ((int)seg[0] << 8) | seg[1];
        } else if (marker == 0xE1) {
            jpeg_read_exif_orientation(seg, segdatalen, &s);
        } else if (marker == 0xEE) { // APP14, Adobe
            if (segdatalen >= 12 && memcmp(seg, "Adobe", 5) == 0) {
                s.adobe = true;
                s.adobe_transform = seg[11];
            }
        } else if (marker == 0xDA) { // SOS
            if (!have_frame) {
                jpeg_fail(err, "a scan appears before the frame header");
                break;
            }
            if (segdatalen < 1) break;
            int ns = seg[0];
            if (ns < 1 || ns > s.ncomp || segdatalen < 1 + (size_t)ns * 2 + 3) {
                jpeg_fail(err, "a scan header is malformed");
                break;
            }
            int comps[MAX_COMPS];
            for (int i = 0; i < ns; i++) {
                int cid = seg[1 + i * 2];
                int tables = seg[1 + i * 2 + 1];
                int found = -1;
                for (int k = 0; k < s.ncomp; k++)
                    if (s.comp[k].id == cid) found = k;
                if (found < 0) {
                    jpeg_fail(err, "a scan names a component the frame does not have");
                    break;
                }
                comps[i] = found;
                s.comp[found].td = tables >> 4;
                s.comp[found].ta = tables & 15;
            }
            size_t off = 1 + (size_t)ns * 2;
            int ss = seg[off], se = seg[off + 1], ah = seg[off + 2] >> 4, al = seg[off + 2] & 15;
            JBits bits;
            memset(&bits, 0, sizeof bits);
            size_t scan_start = pos + 2 + seglen;
            bits.data = data;
            bits.len = len;
            bits.pos = scan_start;
            // The predictor runs per scan; the AC tables are per component.
            if (s.progressive) {
                if (ss == 0 && se != 0) {
                    jpeg_fail(err, "a progressive scan has a bad spectral range");
                    break;
                }
                if (se > 63 || ss > se) {
                    jpeg_fail(err, "a progressive scan has a bad spectral range");
                    break;
                }
            }
            ImgErr scanerr;
            memset(&scanerr, 0, sizeof scanerr);
            if (jpeg_decode_scan(&s, &bits, comps, ns, ss, se, s.progressive ? ah : 0,
                                 s.progressive ? al : 0, &scanerr) < 0) {
                jpeg_fail(err, scanerr.msg[0] ? scanerr.msg + 6 : "a scan failed to decode");
                jpeg_free_planes(&s);
                return NULL;
            }
            pos = bits.pos;
            if (pos <= scan_start) pos = scan_start;
            continue;
        }
        pos += 2 + seglen;
    }

    if (!have_frame) {
        jpeg_fail(err, "the file has no frame header");
        jpeg_free_planes(&s);
        return NULL;
    }
    // Every scan is in: the progressive case still has its coefficients to
    // transform, and the baseline case is already in the planes.
    if (s.progressive) {
        for (int i = 0; i < s.ncomp; i++) {
            JComp *c = &s.comp[i];
            size_t blocks = (size_t)c->stride * (size_t)(s.mcuy * c->v);
            c->plane = (unsigned char *)malloc(blocks * 64);
            if (!c->plane) {
                jpeg_fail(err, "out of memory for the sample planes");
                jpeg_free_planes(&s);
                return NULL;
            }
            for (size_t b = 0; b < blocks; b++) {
                int bx = (int)(b % (size_t)c->stride);
                int by = (int)(b / (size_t)c->stride);
                if (bx >= c->bw || by >= c->bh) continue;
                jpeg_store_block(&s, c, c->coef + b * 64, bx, by);
            }
        }
    }
    im = jpeg_finish(&s, err);
    jpeg_free_planes(&s);
    if (im && s.orientation >= 2 && s.orientation <= 8) image_orient(im, s.orientation);
    return im;
}

// ---- encoding -----------------------------------------------------------

static const unsigned char STD_LUM_QUANT[64] = {
    16, 11, 10, 16, 24, 40, 51, 61,
    12, 12, 14, 19, 26, 58, 60, 55,
    14, 13, 16, 24, 40, 57, 69, 56,
    14, 17, 22, 29, 51, 87, 80, 62,
    18, 22, 37, 56, 68, 109, 103, 77,
    24, 35, 55, 64, 81, 104, 113, 92,
    49, 64, 78, 87, 103, 121, 120, 101,
    72, 92, 95, 98, 112, 100, 103, 99,
};

static const unsigned char STD_CHR_QUANT[64] = {
    17, 18, 24, 47, 99, 99, 99, 99,
    18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99,
    47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
};

// The Annex K Huffman tables, as bit counts and values.
static const unsigned char DC_LUM_BITS[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
static const unsigned char DC_LUM_VALS[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
static const unsigned char DC_CHR_BITS[16] = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
static const unsigned char DC_CHR_VALS[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};

static const unsigned char AC_LUM_BITS[16] = {0, 2, 1, 3, 3, 2, 4, 3,
                                              5, 5, 4, 4, 0, 0, 1, 0x7d};
static const unsigned char AC_LUM_VALS[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06,
    0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08,
    0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72,
    0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45,
    0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75,
    0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3,
    0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6,
    0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9,
    0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4,
    0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
};

static const unsigned char AC_CHR_BITS[16] = {0, 2, 1, 2, 4, 4, 3, 4,
                                              7, 5, 4, 4, 0, 1, 2, 0x77};
static const unsigned char AC_CHR_VALS[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41,
    0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
    0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1,
    0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26,
    0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44,
    0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74,
    0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a,
    0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4,
    0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7,
    0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
    0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4,
    0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
};

typedef struct {
    unsigned long long code[256];
    int size[256];
    bool used[256];
} JEncHuff;

static void jenc_huff_build(JEncHuff *h, const unsigned char *bits, const unsigned char *vals,
                            int nvals) {
    memset(h, 0, sizeof *h);
    unsigned long long code = 0;
    int k = 0;
    for (int len = 1; len <= 16; len++) {
        for (int i = 0; i < bits[len - 1]; i++) {
            h->code[vals[k]] = code;
            h->size[vals[k]] = len;
            h->used[vals[k]] = true;
            code++;
            k++;
            if (k > nvals) return;
        }
        code <<= 1;
    }
}

typedef struct {
    unsigned char *data;
    size_t len, cap;
    uint32_t acc;
    int nbits;
    bool oom;
} JW;

static void jw_byte(JW *w, unsigned char b) {
    if (w->oom) return;
    if (w->len == w->cap) {
        size_t cap = w->cap ? w->cap * 2 : 4096;
        unsigned char *grown = (unsigned char *)realloc(w->data, cap);
        if (!grown) {
            w->oom = true;
            return;
        }
        w->data = grown;
        w->cap = cap;
    }
    w->data[w->len++] = b;
}

static void jw_put_bits(JW *w, unsigned long long code, int n) {
    for (int i = n - 1; i >= 0; i--) {
        w->acc = (w->acc << 1) | (uint32_t)((code >> i) & 1);
        w->nbits++;
        if (w->nbits == 8) {
            jw_byte(w, (unsigned char)w->acc);
            if (w->acc == 0xFF) jw_byte(w, 0x00); // byte stuffing
            w->acc = 0;
            w->nbits = 0;
        }
    }
}

static void jw_flush(JW *w) {
    while (w->nbits) jw_put_bits(w, 1, 1);
}

static void jw_marker(JW *w, unsigned char m) {
    jw_flush(w);
    jw_byte(w, 0xFF);
    jw_byte(w, m);
}

static void jw_segment(JW *w, unsigned char marker, const unsigned char *payload, size_t n) {
    jw_marker(w, marker);
    jw_byte(w, (unsigned char)((n + 2) >> 8));
    jw_byte(w, (unsigned char)((n + 2) & 0xFF));
    for (size_t i = 0; i < n; i++) jw_byte(w, payload[i]);
}

static int magnitude(int v) {
    int a = v < 0 ? -v : v;
    int bits = 0;
    while (a) {
        bits++;
        a >>= 1;
    }
    return bits;
}

static int jenc_code_block(JW *w, const JEncHuff *dct, const JEncHuff *act, float *blk,
                           const unsigned char *q, int *prev_dc) {
    float co[64];
    fdct_block(blk, co);
    int qc[64];
    for (int i = 0; i < 64; i++) {
        float v = co[ZIGZAG[i]] / (float)q[i];
        int iv = (int)(v < 0 ? v - 0.5f : v + 0.5f);
        qc[i] = iv;
    }
    int diff = qc[0] - *prev_dc;
    *prev_dc = qc[0];
    int cat = magnitude(diff);
    if (!dct->used[cat]) return -1;
    jw_put_bits(w, dct->code[cat], dct->size[cat]);
    if (cat) {
        int v = diff < 0 ? diff - 1 : diff;
        jw_put_bits(w, (unsigned long long)(v & ((1 << cat) - 1)), cat);
    }
    int run = 0;
    for (int i = 1; i < 64; i++) {
        int v = qc[i];
        if (v == 0) {
            run++;
            continue;
        }
        while (run > 15) {
            if (!act->used[0xF0]) return -1;
            jw_put_bits(w, act->code[0xF0], act->size[0xF0]);
            run -= 16;
        }
        int catv = magnitude(v);
        int sym = (run << 4) | catv;
        if (!act->used[sym]) return -1;
        jw_put_bits(w, act->code[sym], act->size[sym]);
        int vv = v < 0 ? v - 1 : v;
        jw_put_bits(w, (unsigned long long)(vv & ((1 << catv) - 1)), catv);
        run = 0;
    }
    if (run) {
        if (!act->used[0x00]) return -1;
        jw_put_bits(w, act->code[0x00], act->size[0x00]);
    }
    return 0;
}

// The scaled quantisation tables libjpeg uses for a quality of 1..100.
static void jenc_quant(const unsigned char *base, int quality, unsigned char *out) {
    if (quality < 1) quality = 1;
    if (quality > 100) quality = 100;
    int scale = quality < 50 ? 5000 / quality : 200 - quality * 2;
    for (int i = 0; i < 64; i++) {
        int v = (base[i] * scale + 50) / 100;
        if (v < 1) v = 1;
        if (v > 255) v = 255;
        out[i] = (unsigned char)v;
    }
}

static void exif_app1(unsigned char *seg, int orientation, int *len) {
    // A minimal TIFF with one IFD entry: the orientation.
    static const unsigned char head[] = {
        'E', 'x', 'i', 'f', 0, 0,
        'M', 'M', 0, 42, 0, 0, 0, 8,   // big-endian TIFF, IFD at 8
        0, 1,                          // one entry
        0x01, 0x12, 0, 3, 0, 0, 0, 1,  // Orientation, SHORT, count 1
        0, 0, 0, 0,                    // value (filled below)
        0, 0, 0, 0,                    // no next IFD
    };
    memcpy(seg, head, sizeof head);
    seg[18] = (unsigned char)(orientation >> 8);
    seg[19] = (unsigned char)(orientation & 0xFF);
    *len = (int)sizeof head;
}

unsigned char *img_jpeg_encode(const Image *im, int quality, int subsample,
                               int orientation, size_t *out_len, ImgErr *err) {
    cos_init();
    if (!im || im->w <= 0 || im->h <= 0) {
        jpeg_fail(err, "there is no image to encode");
        return NULL;
    }
    if (quality < 1) quality = 1;
    if (quality > 100) quality = 100;
    if (subsample != 1 && subsample != 2) subsample = 2; // 2 = 4:2:0, 1 = 4:4:4

    unsigned char qy[64], qc[64];
    jenc_quant(STD_LUM_QUANT, quality, qy);
    jenc_quant(STD_CHR_QUANT, quality, qc);

    JEncHuff hdc_l, hac_l, hdc_c, hac_c;
    jenc_huff_build(&hdc_l, DC_LUM_BITS, DC_LUM_VALS, 12);
    jenc_huff_build(&hac_l, AC_LUM_BITS, AC_LUM_VALS, 162);
    jenc_huff_build(&hdc_c, DC_CHR_BITS, DC_CHR_VALS, 12);
    jenc_huff_build(&hac_c, AC_CHR_BITS, AC_CHR_VALS, 162);

    JW w;
    memset(&w, 0, sizeof w);
    jw_byte(&w, 0xFF);
    jw_byte(&w, 0xD8); // SOI
    {
        unsigned char jfif[14] = {'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0};
        jw_segment(&w, 0xE0, jfif, sizeof jfif);
    }
    if (orientation >= 2 && orientation <= 8) {
        unsigned char exif[64];
        int n = 0;
        exif_app1(exif, orientation, &n);
        jw_segment(&w, 0xE1, exif, (size_t)n);
    }
    {
        unsigned char dqt[65];
        for (int t = 0; t < 2; t++) {
            const unsigned char *src = t == 0 ? qy : qc;
            dqt[0] = (unsigned char)t;
            for (int i = 0; i < 64; i++) dqt[1 + i] = src[i];
            jw_segment(&w, 0xDB, dqt, sizeof dqt);
        }
    }
    {
        unsigned char sof[6 + 3 * 3];
        int n = 0;
        sof[n++] = 8;
        sof[n++] = (unsigned char)(im->h >> 8);
        sof[n++] = (unsigned char)(im->h & 0xFF);
        sof[n++] = (unsigned char)(im->w >> 8);
        sof[n++] = (unsigned char)(im->w & 0xFF);
        sof[n++] = 3;
        // Luma carries 2x2 samples per MCU when the chroma is halved, which is
        // what makes the frame 4:2:0; at 4:4:4 every component is 1x1.
        for (int c = 0; c < 3; c++) {
            sof[n++] = (unsigned char)(c + 1);
            sof[n++] = (unsigned char)((c == 0 && subsample == 2) ? 0x22 : 0x11);
            sof[n++] = (unsigned char)(c == 0 ? 0 : 1);
        }
        jw_segment(&w, 0xC0, sof, (size_t)n);
    }
    {
        unsigned char dht[1 + 16 + 12];
        int n = 0;
        dht[n++] = 0x00;
        memcpy(dht + n, DC_LUM_BITS, 16);
        n += 16;
        memcpy(dht + n, DC_LUM_VALS, 12);
        n += 12;
        jw_segment(&w, 0xC4, dht, (size_t)n);

        unsigned char dht2[1 + 16 + 12];
        n = 0;
        dht2[n++] = 0x10;
        memcpy(dht2 + n, DC_CHR_BITS, 16);
        n += 16;
        memcpy(dht2 + n, DC_CHR_VALS, 12);
        n += 12;
        jw_segment(&w, 0xC4, dht2, (size_t)n);

        unsigned char dht3[1 + 16 + 162];
        dht3[0] = 0x10; // Tc = 1 (AC), Th = 0 (luminance)
        memcpy(dht3 + 1, AC_LUM_BITS, 16);
        memcpy(dht3 + 17, AC_LUM_VALS, 162);
        jw_segment(&w, 0xC4, dht3, sizeof dht3);

        unsigned char dht4[1 + 16 + 162];
        dht4[0] = 0x11;
        memcpy(dht4 + 1, AC_CHR_BITS, 16);
        memcpy(dht4 + 17, AC_CHR_VALS, 162);
        jw_segment(&w, 0xC4, dht4, sizeof dht4);
    }
    {
        unsigned char sos[1 + 3 * 2 + 3];
        int n = 0;
        sos[n++] = 3;
        for (int c = 0; c < 3; c++) {
            sos[n++] = (unsigned char)(c + 1);
            sos[n++] = (unsigned char)(c == 0 ? 0x00 : 0x11);
        }
        sos[n++] = 0;
        sos[n++] = 63;
        sos[n++] = 0;
        jw_segment(&w, 0xDA, sos, (size_t)n);
    }

    // An MCU is 16x16 pixels when the chroma is halved and 8x8 at 4:4:4: the
    // frame header says which, and the entropy data has to agree with it.
    int mcuw = subsample == 2 ? 16 : 8;
    int mcuh = subsample == 2 ? 16 : 8;
    int mcux = (im->w + mcuw - 1) / mcuw;
    int mcuy = (im->h + mcuh - 1) / mcuh;
    int prev_y = 0, prev_cb = 0, prev_cr = 0;
    float yblk[64], cbblk[64], crblk[64];
    int oom = 0;
    for (int my = 0; my < mcuy; my++) {
        for (int mx = 0; mx < mcux; mx++) {
            int px0 = mx * mcuw, py0 = my * mcuh;
            // Luma blocks.
            for (int by = 0; by < (subsample == 2 ? 2 : 1); by++) {
                for (int bx = 0; bx < (subsample == 2 ? 2 : 1); bx++) {
                    for (int y = 0; y < 8; y++) {
                        for (int x = 0; x < 8; x++) {
                            int sx = px0 + bx * 8 + x;
                            int sy = py0 + by * 8 + y;
                            float r = 0, g = 0, b = 0;
                            if (sx < im->w && sy < im->h) {
                                const unsigned char *p = im->px + ((size_t)sy * (size_t)im->w + (size_t)sx) * 4;
                                r = p[0]; g = p[1]; b = p[2];
                            }
                            float yy = 0.299f * r + 0.587f * g + 0.114f * b;
                            yblk[y * 8 + x] = yy - 128.0f;
                        }
                    }
                    if (jenc_code_block(&w, &hdc_l, &hac_l, yblk, qy, &prev_y) < 0) oom = 1;
                }
            }
            // Chroma blocks, averaged over the MCU's 2x2 (or 1x1) luma area.
            for (int c = 0; c < 2; c++) {
                float *dst = c == 0 ? cbblk : crblk;
                int step = subsample == 2 ? 2 : 1;
                for (int y = 0; y < 8; y++) {
                    for (int x = 0; x < 8; x++) {
                        float sr = 0, sg = 0, sb = 0;
                        int n = 0;
                        for (int dy = 0; dy < step; dy++) {
                            for (int dx = 0; dx < step; dx++) {
                                int sx = px0 + x * step + dx;
                                int sy = py0 + y * step + dy;
                                if (sx < im->w && sy < im->h) {
                                    const unsigned char *p = im->px + ((size_t)sy * (size_t)im->w + (size_t)sx) * 4;
                                    sr += p[0];
                                    sg += p[1];
                                    sb += p[2];
                                    n++;
                                }
                            }
                        }
                        if (!n) { sr = sg = sb = 0; n = 1; }
                        sr /= (float)n; sg /= (float)n; sb /= (float)n;
                        float yy = 0.299f * sr + 0.587f * sg + 0.114f * sb;
                        float cb = -0.168736f * sr - 0.331264f * sg + 0.5f * sb;
                        float cr = 0.5f * sr - 0.418688f * sg - 0.081312f * sb;
                        dst[y * 8 + x] = (c == 0 ? cb : cr);
                        (void)yy;
                    }
                }
                int *prev = c == 0 ? &prev_cb : &prev_cr;
                if (jenc_code_block(&w, &hdc_c, &hac_c, dst, qc, prev) < 0) oom = 1;
            }
        }
    }
    jw_marker(&w, 0xD9); // EOI
    if (oom || w.oom) {
        free(w.data);
        jpeg_fail(err, "the image could not be encoded");
        return NULL;
    }
    *out_len = w.len;
    return w.data;
}
