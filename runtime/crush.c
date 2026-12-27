// Crush: the .cr container v1 and its LZ engine, inside the runtime.
//
// The format is the one crush's docs/FORMAT.md freezes: a 12-byte header
// ("CRUSH" 0x01, flags, log2 of the block size, CRC-32C of the first 8 bytes),
// self-describing block records, an index at the end, and a 32-byte trailer
// ("CRZE", index offset, index length, index CRC-32C, content length and
// content CRC-32C). Every block carries the CRC-32C of its original bytes and
// the index carries its own checksum, so a damaged archive is refused instead
// of decoded to the wrong bytes.
//
// Blocks are 256 KiB fixed here, like the tandem implementation in crush, and
// identical blocks are stored once and referenced (kind 4). One archive can
// hold many files: `crush.compressDir` walks a tree (files, directories and
// symlinks, sorted so the file table is deterministic) and deduplicates blocks
// across every file, while `crush.list` and `crush.extract` read that index
// back by kind. Each other block
// is either stored (kind 1) or coded by the LZ engine (kind 2): a price-driven
// optimal parse (hash-chain match finder with a 3-byte head, four repeat
// distances, literals) and an adaptive binary range coder over the token
// grammar the Rust oracle and the tandem port share, so the bytes this writes
// are the bytes the crush CLI reads and the bytes it writes are decoded here.

#include "tandem.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CRUSH_BLOCK_SIZE 262144u
#define CRUSH_BLOCK_LOG2 18
#define CRUSH_PROB_TOTAL 2048u
#define CRUSH_MOVE_BITS 5
#define CRUSH_TOP (1u << 24)

#define CRUSH_KIND_STORED 1
#define CRUSH_KIND_LZ 2
#define CRUSH_KIND_BWT 3
#define CRUSH_KIND_REF 4

#define CRUSH_STATES 12
#define CRUSH_POS_STATES 4
#define CRUSH_MAX_MATCH 273u

// ------------------------------------------------------------------ CRC-32C

static uint32_t crush_crc_table[256];
static bool crush_crc_ready;

static void crush_crc_init(void) {
    if (crush_crc_ready) return;
    for (unsigned i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1u) ? (c >> 1) ^ 0x82F63B78u : c >> 1;
        crush_crc_table[i] = c;
    }
    crush_crc_ready = true;
}

static uint32_t crush_crc_update(uint32_t s, const unsigned char *p, size_t n) {
    for (size_t i = 0; i < n; i++)
        s = crush_crc_table[(s ^ p[i]) & 0xFFu] ^ (s >> 8);
    return s;
}

static uint32_t crush_crc32c(const unsigned char *p, size_t n) {
    crush_crc_init();
    return crush_crc_update(0xFFFFFFFFu, p, n) ^ 0xFFFFFFFFu;
}

// ------------------------------------------------------------- byte buffers

typedef struct {
    unsigned char *data;
    size_t len, cap;
    bool ok;
} CBuf;

static bool cbuf_put(CBuf *b, const void *p, size_t n) {
    if (!b->ok) return false;
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->len + n) cap *= 2;
        unsigned char *d = (unsigned char *)realloc(b->data, cap);
        if (!d) {
            b->ok = false;
            return false;
        }
        b->data = d;
        b->cap = cap;
    }
    if (n) memcpy(b->data + b->len, p, n);
    b->len += n;
    return true;
}

static void cbuf_byte(CBuf *b, unsigned v) {
    unsigned char c = (unsigned char)v;
    cbuf_put(b, &c, 1);
}

static void cbuf_varint(CBuf *b, uint64_t v) {
    while (v >= 0x80) {
        cbuf_byte(b, (unsigned)(v | 0x80u));
        v >>= 7;
    }
    cbuf_byte(b, (unsigned)v);
}

static void cbuf_u32(CBuf *b, uint32_t v) {
    unsigned char t[4];
    t[0] = (unsigned char)v;
    t[1] = (unsigned char)(v >> 8);
    t[2] = (unsigned char)(v >> 16);
    t[3] = (unsigned char)(v >> 24);
    cbuf_put(b, t, 4);
}

static void cbuf_u64(CBuf *b, uint64_t v) {
    unsigned char t[8];
    for (int i = 0; i < 8; i++) t[i] = (unsigned char)(v >> (8 * i));
    cbuf_put(b, t, 8);
}

// A bounded reader over bytes: the first overrun marks it bad and every later
// read answers zero, so a malformed archive cannot walk past its buffer.
typedef struct {
    const unsigned char *p;
    size_t len, pos;
    bool bad;
} Cur;

static unsigned cur_u8(Cur *c) {
    if (c->bad || c->pos >= c->len) {
        c->bad = true;
        return 0;
    }
    return c->p[c->pos++];
}

static uint64_t cur_varint(Cur *c) {
    uint64_t v = 0;
    int shift = 0;
    for (;;) {
        unsigned b = cur_u8(c);
        if (c->bad) return 0;
        if (shift >= 64) {
            c->bad = true;
            return 0;
        }
        v |= (uint64_t)(b & 0x7Fu) << shift;
        if (!(b & 0x80u)) return v;
        shift += 7;
    }
}

static uint32_t cur_u32(Cur *c) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) v |= (uint32_t)cur_u8(c) << (8 * i);
    return v;
}

static void cur_skip(Cur *c, uint64_t n) {
    if (c->bad || n > (uint64_t)(c->len - c->pos)) {
        c->bad = true;
        return;
    }
    c->pos += (size_t)n;
}

static uint64_t load_u64_le(const unsigned char *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)p[i] << (8 * i);
    return v;
}

static uint32_t store_u32_le(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

// ------------------------------------------------------------- range coder

typedef struct {
    uint64_t low;
    uint32_t range;
    unsigned char cache;
    uint64_t cache_size;
    CBuf out;
} RangeEnc;

static void rc_shift_low(RangeEnc *e) {
    if ((uint32_t)e->low < 0xFF000000u || (e->low >> 32) != 0) {
        unsigned carry = (unsigned)((e->low >> 32) & 0xFFu);
        unsigned temp = e->cache;
        for (;;) {
            cbuf_byte(&e->out, (unsigned)((temp + carry) & 0xFFu));
            temp = 0xFFu;
            e->cache_size--;
            if (e->cache_size == 0) break;
        }
        e->cache = (unsigned char)((e->low >> 24) & 0xFFu);
    }
    e->cache_size++;
    e->low = (uint32_t)(e->low << 8);
}

static void rc_enc_bit(RangeEnc *e, uint16_t *p, int bit) {
    uint32_t prob = *p;
    uint32_t bound = (e->range >> 11) * prob;
    if (bit == 0) {
        e->range = bound;
        *p = (uint16_t)(prob + ((CRUSH_PROB_TOTAL - prob) >> CRUSH_MOVE_BITS));
    } else {
        e->low += bound;
        e->range -= bound;
        *p = (uint16_t)(prob - (prob >> CRUSH_MOVE_BITS));
    }
    while (e->range < CRUSH_TOP) {
        e->range <<= 8;
        rc_shift_low(e);
    }
}

static void rc_enc_direct(RangeEnc *e, uint32_t value, int nbits) {
    for (int i = nbits - 1; i >= 0; i--) {
        e->range >>= 1;
        if ((value >> i) & 1u) e->low += e->range;
        while (e->range < CRUSH_TOP) {
            e->range <<= 8;
            rc_shift_low(e);
        }
    }
}

typedef struct {
    uint32_t code;
    uint32_t range;
    const unsigned char *buf;
    size_t len, pos;
} RangeDec;

static unsigned rd_next(RangeDec *d) {
    if (d->pos >= d->len) return 0;
    return d->buf[d->pos++];
}

static int rd_bit(RangeDec *d, uint16_t *p) {
    uint32_t prob = *p;
    uint32_t bound = (d->range >> 11) * prob;
    int bit;
    if (d->code < bound) {
        d->range = bound;
        *p = (uint16_t)(prob + ((CRUSH_PROB_TOTAL - prob) >> CRUSH_MOVE_BITS));
        bit = 0;
    } else {
        d->code -= bound;
        d->range -= bound;
        *p = (uint16_t)(prob - (prob >> CRUSH_MOVE_BITS));
        bit = 1;
    }
    while (d->range < CRUSH_TOP) {
        d->range <<= 8;
        d->code = (d->code << 8) | rd_next(d);
    }
    return bit;
}

static uint32_t rd_direct(RangeDec *d, int nbits) {
    uint32_t v = 0;
    for (int i = 0; i < nbits; i++) {
        d->range >>= 1;
        uint32_t bit = 0;
        if (d->code >= d->range) {
            d->code -= d->range;
            bit = 1;
        }
        v = (v << 1) | bit;
        while (d->range < CRUSH_TOP) {
            d->range <<= 8;
            d->code = (d->code << 8) | rd_next(d);
        }
    }
    return v;
}

// ------------------------------------------------------------------ models

typedef struct {
    uint16_t choice, choice2;
    uint16_t low[CRUSH_POS_STATES * 8];
    uint16_t mid[CRUSH_POS_STATES * 8];
    uint16_t high[256];
} LenModel;

typedef struct {
    uint16_t is_match[CRUSH_STATES * CRUSH_POS_STATES];
    uint16_t is_rep[CRUSH_STATES];
    uint16_t is_rep0[CRUSH_STATES];
    uint16_t is_rep1[CRUSH_STATES];
    uint16_t is_rep2[CRUSH_STATES];
    LenModel len;
    LenModel rlen;
    uint16_t lit[16 * 256];
    uint16_t pos_slot[CRUSH_POS_STATES * 64];
    uint16_t spec_pos[128];
    uint16_t align[16];
} LzModels;

static void fill_probs(uint16_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) p[i] = CRUSH_PROB_TOTAL / 2;
}

static void models_init(LzModels *m) {
    fill_probs(m->is_match, sizeof m->is_match / sizeof m->is_match[0]);
    fill_probs(m->is_rep, CRUSH_STATES);
    fill_probs(m->is_rep0, CRUSH_STATES);
    fill_probs(m->is_rep1, CRUSH_STATES);
    fill_probs(m->is_rep2, CRUSH_STATES);
    m->len.choice = m->len.choice2 = CRUSH_PROB_TOTAL / 2;
    fill_probs(m->len.low, sizeof m->len.low / sizeof m->len.low[0]);
    fill_probs(m->len.mid, sizeof m->len.mid / sizeof m->len.mid[0]);
    fill_probs(m->len.high, 256);
    m->rlen.choice = m->rlen.choice2 = CRUSH_PROB_TOTAL / 2;
    fill_probs(m->rlen.low, sizeof m->rlen.low / sizeof m->rlen.low[0]);
    fill_probs(m->rlen.mid, sizeof m->rlen.mid / sizeof m->rlen.mid[0]);
    fill_probs(m->rlen.high, 256);
    fill_probs(m->lit, sizeof m->lit / sizeof m->lit[0]);
    fill_probs(m->pos_slot, sizeof m->pos_slot / sizeof m->pos_slot[0]);
    fill_probs(m->spec_pos, sizeof m->spec_pos / sizeof m->spec_pos[0]);
    fill_probs(m->align, 16);
}

static void enc_tree(RangeEnc *e, uint16_t *p, uint32_t sym, int nbits) {
    uint32_t m = 1;
    for (int i = nbits - 1; i >= 0; i--) {
        int b = (int)((sym >> i) & 1u);
        rc_enc_bit(e, &p[m], b);
        m = (m << 1) | (uint32_t)b;
    }
}

static uint32_t dec_tree(RangeDec *d, uint16_t *p, int nbits) {
    uint32_t m = 1;
    for (int i = 0; i < nbits; i++) {
        int b = rd_bit(d, &p[m]);
        m = (m << 1) | (uint32_t)b;
    }
    return m - (1u << nbits);
}

static void enc_rev(RangeEnc *e, uint16_t *p, uint32_t sym, int nbits) {
    uint32_t m = 1;
    for (int i = 0; i < nbits; i++) {
        int b = (int)((sym >> i) & 1u);
        rc_enc_bit(e, &p[m], b);
        m = (m << 1) | (uint32_t)b;
    }
}

static uint32_t dec_rev(RangeDec *d, uint16_t *p, int nbits) {
    uint32_t m = 1;
    uint32_t sym = 0;
    for (int i = 0; i < nbits; i++) {
        int b = rd_bit(d, &p[m]);
        m = (m << 1) | (uint32_t)b;
        sym |= (uint32_t)b << i;
    }
    return sym;
}

static void enc_len(RangeEnc *e, LenModel *lm, int pos_base, uint32_t len) {
    uint32_t v = len - 2;
    if (v < 8) {
        rc_enc_bit(e, &lm->choice, 0);
        enc_tree(e, lm->low + pos_base * 8, v, 3);
        return;
    }
    rc_enc_bit(e, &lm->choice, 1);
    v -= 8;
    if (v < 8) {
        rc_enc_bit(e, &lm->choice2, 0);
        enc_tree(e, lm->mid + pos_base * 8, v, 3);
        return;
    }
    rc_enc_bit(e, &lm->choice2, 1);
    v -= 8;
    enc_tree(e, lm->high, v, 8);
}

static uint32_t dec_len(RangeDec *d, LenModel *lm, int pos_base) {
    if (rd_bit(d, &lm->choice) == 0)
        return 2 + dec_tree(d, lm->low + pos_base * 8, 3);
    if (rd_bit(d, &lm->choice2) == 0)
        return 10 + dec_tree(d, lm->mid + pos_base * 8, 3);
    return 18 + dec_tree(d, lm->high, 8);
}

static uint32_t pos_slot_of(uint32_t dist) {
    if (dist < 4) return dist;
    uint32_t n = 0;
    uint32_t v = dist;
    while (v >= 2) {
        v >>= 1;
        n++;
    }
    return (n << 1) | ((dist >> (n - 1)) & 1u);
}

static int len_pos_state(uint32_t len) {
    uint32_t v = len - 2;
    return v < CRUSH_POS_STATES ? (int)v : CRUSH_POS_STATES - 1;
}

static void enc_dist(RangeEnc *e, LzModels *m, uint32_t dist, uint32_t len) {
    uint32_t slot = pos_slot_of(dist);
    int ls = len_pos_state(len);
    enc_tree(e, m->pos_slot + ls * 64, slot, 6);
    if (slot < 4) return;
    uint32_t footer = (slot >> 1) - 1;
    uint32_t base = (2u | (slot & 1u)) << footer;
    uint32_t reduced = dist - base;
    if (slot < 14) {
        enc_rev(e, m->spec_pos + (base - slot), reduced, (int)footer);
    } else {
        rc_enc_direct(e, reduced >> 4, (int)footer - 4);
        enc_rev(e, m->align, reduced & 15u, 4);
    }
}

static uint32_t dec_dist(RangeDec *d, LzModels *m, uint32_t len) {
    int ls = len_pos_state(len);
    uint32_t slot = dec_tree(d, m->pos_slot + ls * 64, 6);
    if (slot < 4) return slot;
    uint32_t footer = (slot >> 1) - 1;
    uint32_t base = (2u | (slot & 1u)) << footer;
    uint32_t reduced;
    if (slot < 14) {
        reduced = dec_rev(d, m->spec_pos + (base - slot), (int)footer);
    } else {
        uint32_t high = rd_direct(d, (int)footer - 4);
        uint32_t low = dec_rev(d, m->align, 4);
        reduced = (high << 4) | low;
    }
    return base + reduced;
}

static int state_lit(int s) {
    if (s < 4) return 0;
    if (s < 10) return s - 3;
    return s - 6;
}

static int state_match(int s) { return s < 7 ? 7 : 10; }
static int state_rep(int s) { return s < 7 ? 8 : 11; }

static int lit_ctx(const unsigned char *data, size_t p) {
    return p == 0 ? 0 : (int)(data[p - 1] >> 4);
}

// --------------------------------------------------------------- LZ engine

#define CRUSH_HASH_BITS 17
#define CRUSH_HASH_SIZE (1u << CRUSH_HASH_BITS)
#define CRUSH_HASH3_BITS 16
#define CRUSH_HASH3_SIZE (1u << CRUSH_HASH3_BITS)
#define CRUSH_LZ_INF 0x7FFFFFFFu
#define CRUSH_OPT_DEPTH 64
#define CRUSH_OPT_NICE 64

typedef struct {
    const unsigned char *data;
    size_t n;
    int32_t *head;
    int32_t *head3;
    int32_t *prev;
    size_t ins;
} Finder;

static uint32_t finder_hash(const unsigned char *d, size_t n, size_t i) {
    if (i + 4 > n) return 0;
    uint32_t h = (uint32_t)d[i] | ((uint32_t)d[i + 1] << 8) |
                 ((uint32_t)d[i + 2] << 16) | ((uint32_t)d[i + 3] << 24);
    h *= 2654435761u;
    return (h >> 9) & (CRUSH_HASH_SIZE - 1);
}

static uint32_t finder_hash3(const unsigned char *d, size_t n, size_t i) {
    if (i + 3 > n) return 0;
    uint32_t h = (uint32_t)d[i] | ((uint32_t)d[i + 1] << 8) | ((uint32_t)d[i + 2] << 16);
    h *= 2654435761u;
    return h >> (32 - CRUSH_HASH3_BITS);
}

static void finder_insert_upto(Finder *f, size_t target) {
    while (f->ins < target) {
        size_t p = f->ins;
        if (p + 4 <= f->n) {
            uint32_t h = finder_hash(f->data, f->n, p);
            f->prev[p] = f->head[h];
            f->head[h] = (int32_t)p;
        }
        if (p + 3 <= f->n) f->head3[finder_hash3(f->data, f->n, p)] = (int32_t)p;
        f->ins++;
    }
}

static size_t finder_match_len(const unsigned char *d, size_t a, size_t b, size_t limit) {
    size_t l = 0;
    while (l < limit && d[a + l] == d[b + l]) l++;
    return l;
}

typedef struct {
    uint16_t len;
    uint32_t dist;
} LzStep;

static int lz_encode_steps(const unsigned char *data, const LzStep *steps, size_t nsteps, CBuf *out) {
    RangeEnc e;
    memset(&e, 0, sizeof e);
    e.range = 0xFFFFFFFFu;
    e.cache_size = 1;
    e.out.ok = true;
    LzModels *m = (LzModels *)malloc(sizeof(LzModels));
    if (!m) return 0;
    models_init(m);
    uint32_t reps[4] = {1, 1, 1, 1};
    int state = 0;
    size_t p = 0;
    for (size_t si = 0; si < nsteps; si++) {
        uint32_t len = steps[si].len;
        uint32_t dist = steps[si].dist;
        int pos_state = (int)(p & 3u);
        if (len == 1 && dist == 0) {
            rc_enc_bit(&e, &m->is_match[state * CRUSH_POS_STATES + pos_state], 0);
            int ctx = lit_ctx(data, p);
            enc_tree(&e, m->lit + ctx * 256, data[p], 8);
            state = state_lit(state);
            p++;
            continue;
        }
        rc_enc_bit(&e, &m->is_match[state * CRUSH_POS_STATES + pos_state], 1);
        int rep_idx = -1;
        for (int i = 0; i < 4; i++)
            if (reps[i] == dist) rep_idx = i;
        if (rep_idx >= 0) {
            rc_enc_bit(&e, &m->is_rep[state], 1);
            if (rep_idx == 0) {
                rc_enc_bit(&e, &m->is_rep0[state], 0);
            } else {
                rc_enc_bit(&e, &m->is_rep0[state], 1);
                if (rep_idx == 1) {
                    rc_enc_bit(&e, &m->is_rep1[state], 0);
                } else {
                    rc_enc_bit(&e, &m->is_rep1[state], 1);
                    rc_enc_bit(&e, &m->is_rep2[state], rep_idx == 2 ? 0 : 1);
                }
            }
            enc_len(&e, &m->rlen, 0, len);
            uint32_t v = reps[rep_idx];
            for (int j = rep_idx; j > 0; j--) reps[j] = reps[j - 1];
            reps[0] = v;
            state = state_rep(state);
        } else {
            rc_enc_bit(&e, &m->is_rep[state], 0);
            enc_len(&e, &m->len, pos_state, len);
            enc_dist(&e, m, dist, len);
            reps[3] = reps[2];
            reps[2] = reps[1];
            reps[1] = reps[0];
            reps[0] = dist;
            state = state_match(state);
        }
        p += len;
    }
    for (int i = 0; i < 5; i++) rc_shift_low(&e);
    free(m);
    if (!e.out.ok) {
        free(e.out.data);
        return 0;
    }
    *out = e.out;
    return 1;
}

static void opt_relax(uint32_t *cost, uint16_t *from_len, uint32_t *from_dist,
                      size_t at, uint32_t c, uint32_t len, uint32_t dist) {
    if (c < cost[at]) {
        cost[at] = c;
        from_len[at] = (uint16_t)len;
        from_dist[at] = dist;
    }
}

static void opt_relax_match(uint32_t *cost, uint16_t *from_len, uint32_t *from_dist,
                            uint32_t base, size_t p, uint32_t len, uint32_t dist) {
    uint32_t slot = pos_slot_of(dist);
    uint32_t price = base + 3 * 16 + slot * 6 + 3 * 16;
    uint32_t l = 3;
    while (l <= len) {
        opt_relax(cost, from_len, from_dist, p + l, price + l, l, dist);
        if (l < 12) l += 1; else l += 8;
    }
    opt_relax(cost, from_len, from_dist, p + len, price + len, len, dist);
}

// Price-driven optimal parse: every position relaxes a literal, the four
// repeat distances and the chain's matches with the static price model the
// Rust reference uses; the cheapest path back from the end becomes the token
// stream the same encoder writes. Prices are in 1/16th of a bit.
static int lz_parse_optimal(const unsigned char *data, size_t n, LzStep **steps_out, size_t *nsteps_out) {
    int32_t *head = (int32_t *)malloc(CRUSH_HASH_SIZE * sizeof(int32_t));
    int32_t *head3 = (int32_t *)malloc(CRUSH_HASH3_SIZE * sizeof(int32_t));
    int32_t *prev = (int32_t *)malloc((n + 1) * sizeof(int32_t));
    uint32_t *cost = (uint32_t *)malloc((n + 1) * sizeof(uint32_t));
    uint16_t *from_len = (uint16_t *)malloc((n + 1) * sizeof(uint16_t));
    uint32_t *from_dist = (uint32_t *)malloc((n + 1) * sizeof(uint32_t));
    LzStep *steps = (LzStep *)malloc((n + 1) * sizeof(LzStep));
    if (!head || !head3 || !prev || !cost || !from_len || !from_dist || !steps) {
        free(head);
        free(head3);
        free(prev);
        free(cost);
        free(from_len);
        free(from_dist);
        free(steps);
        return 0;
    }
    for (size_t i = 0; i < CRUSH_HASH_SIZE; i++) head[i] = -1;
    for (size_t i = 0; i < CRUSH_HASH3_SIZE; i++) head3[i] = -1;
    for (size_t i = 0; i <= n; i++) {
        prev[i] = -1;
        cost[i] = CRUSH_LZ_INF;
        from_len[i] = 0;
        from_dist[i] = 0;
    }
    cost[0] = 0;
    Finder f = {data, n, head, head3, prev, 0};
    const uint32_t reps[4] = {1, 1, 1, 1};
    for (size_t p = 0; p < n; p++) {
        finder_insert_upto(&f, p);
        uint32_t base = cost[p];
        if (base >= CRUSH_LZ_INF) continue;
        size_t limit = n - p < CRUSH_MAX_MATCH ? n - p : CRUSH_MAX_MATCH;
        opt_relax(cost, from_len, from_dist, p + 1, base + 8 * 16, 1, 0);
        if (limit >= 2) {
            size_t best_len = 0;
            uint32_t best_d = 0;
            for (int i = 0; i < 4; i++) {
                uint32_t d = reps[i];
                if (d == 0 || (size_t)d > p) continue;
                size_t l = finder_match_len(data, p, p - d, limit);
                if (l > best_len) {
                    best_len = l;
                    best_d = d;
                }
            }
            if (best_len >= 2) {
                for (size_t l = 2; l <= best_len; ) {
                    uint32_t c = base + 2 * 16 + (uint32_t)l * 2;
                    opt_relax(cost, from_len, from_dist, p + l, c, (uint32_t)l, best_d);
                    if (l < 16) l += 1; else l += 8;
                }
                uint32_t c = base + 2 * 16 + (uint32_t)best_len * 2;
                opt_relax(cost, from_len, from_dist, p + best_len, c, (uint32_t)best_len, best_d);
            }
        }
        if (limit >= 3) {
            if (p + 3 <= n) {
                int32_t q = head3[finder_hash3(data, n, p)];
                if (q >= 0 && (size_t)q < p && p - (size_t)q <= 0xFFFF) {
                    size_t l = finder_match_len(data, p, (size_t)q, limit);
                    if (l >= 3)
                        opt_relax_match(cost, from_len, from_dist, base, p, (uint32_t)l,
                                        (uint32_t)(p - (size_t)q));
                }
            }
            if (p + 4 <= n) {
                int32_t q = head[finder_hash(data, n, p)];
                size_t best = 2;
                int depth = 0;
                while (q >= 0 && depth < CRUSH_OPT_DEPTH) {
                    if ((size_t)q >= p) break;
                    uint32_t dist = (uint32_t)(p - (size_t)q);
                    if (dist > 0x3FFFFFFFu) break;
                    size_t l = finder_match_len(data, p, (size_t)q, limit);
                    if (l > best) {
                        opt_relax_match(cost, from_len, from_dist, base, p, (uint32_t)l, dist);
                        best = l;
                        if (best >= CRUSH_OPT_NICE || best >= limit) break;
                    }
                    int32_t nx = prev[q];
                    if (nx < 0 || nx >= q) break;
                    q = nx;
                    depth++;
                }
            }
        }
    }
    size_t k = 0;
    size_t at = n;
    while (at > 0) {
        uint32_t l = from_len[at];
        if (l == 0) l = 1;
        steps[k].len = (uint16_t)l;
        steps[k].dist = from_dist[at];
        k++;
        at -= l;
    }
    for (size_t i = 0; i < k / 2; i++) {
        LzStep t = steps[i];
        steps[i] = steps[k - 1 - i];
        steps[k - 1 - i] = t;
    }
    free(head);
    free(head3);
    free(prev);
    free(cost);
    free(from_len);
    free(from_dist);
    *steps_out = steps;
    *nsteps_out = k;
    return 1;
}

static int lz_compress(const unsigned char *data, size_t n, CBuf *out) {
    LzStep *steps = NULL;
    size_t nsteps = 0;
    if (!lz_parse_optimal(data, n, &steps, &nsteps)) return 0;
    int ok = lz_encode_steps(data, steps, nsteps, out);
    free(steps);
    return ok;
}

static const char *lz_decompress(const unsigned char *src, size_t slen, size_t raw_len, CBuf *out) {
    if (slen < 5) return "truncated LZ stream";
    RangeDec d;
    d.code = 0;
    d.range = 0xFFFFFFFFu;
    d.buf = src;
    d.len = slen;
    d.pos = 5;
    for (int i = 0; i < 5; i++) d.code = (d.code << 8) | src[i];
    LzModels *m = (LzModels *)malloc(sizeof(LzModels));
    if (!m) return "out of memory decompressing";
    models_init(m);
    uint32_t reps[4] = {1, 1, 1, 1};
    int state = 0;
    out->ok = true;
    while (out->len < raw_len) {
        size_t p = out->len;
        int pos_state = (int)(p & 3u);
        if (rd_bit(&d, &m->is_match[state * CRUSH_POS_STATES + pos_state]) == 0) {
            int ctx = lit_ctx(out->data, p);
            uint32_t b = dec_tree(&d, m->lit + ctx * 256, 8);
            if (!cbuf_put(out, &(unsigned char){(unsigned char)b}, 1)) {
                free(m);
                return "out of memory decompressing";
            }
            state = state_lit(state);
            continue;
        }
        uint32_t len, dist;
        if (rd_bit(&d, &m->is_rep[state]) == 1) {
            int i = 0;
            if (rd_bit(&d, &m->is_rep0[state]) == 1) {
                if (rd_bit(&d, &m->is_rep1[state]) == 1)
                    i = rd_bit(&d, &m->is_rep2[state]) == 0 ? 2 : 3;
                else
                    i = 1;
            }
            len = dec_len(&d, &m->rlen, 0);
            dist = reps[i];
            uint32_t v = reps[i];
            for (int j = i; j > 0; j--) reps[j] = reps[j - 1];
            reps[0] = v;
            state = state_rep(state);
        } else {
            len = dec_len(&d, &m->len, pos_state);
            dist = dec_dist(&d, m, len);
            reps[3] = reps[2];
            reps[2] = reps[1];
            reps[1] = reps[0];
            reps[0] = dist;
            state = state_match(state);
        }
        if (dist == 0 || dist > p || len < 2) {
            free(m);
            return "corrupt LZ match";
        }
        size_t start = p - dist;
        size_t k = 0;
        while (k < len && out->len < raw_len) {
            unsigned char b = out->data[start + k];
            if (!cbuf_put(out, &b, 1)) {
                free(m);
                return "out of memory decompressing";
            }
            k++;
        }
    }
    free(m);
    return NULL;
}


// ------------------------------------------------------------- block coding

static const char *crush_compress_block(const unsigned char *raw, size_t n,
                                        uint8_t *kind_out, CBuf *payload) {
    if (n < 64) {
        *kind_out = CRUSH_KIND_STORED;
        if (!cbuf_put(payload, raw, n)) return "out of memory compressing";
        return NULL;
    }
    CBuf coded;
    memset(&coded, 0, sizeof coded);
    coded.ok = true;
    if (!lz_compress(raw, n, &coded)) {
        free(coded.data);
        return "out of memory compressing";
    }
    if (coded.len < n) {
        *kind_out = CRUSH_KIND_LZ;
        *payload = coded;
        return NULL;
    }
    free(coded.data);
    *kind_out = CRUSH_KIND_STORED;
    if (!cbuf_put(payload, raw, n)) return "out of memory compressing";
    return NULL;
}

// ---------------------------------------------------------------- container

typedef struct {
    uint8_t kind;
    uint64_t off;
    uint64_t rec_len;
    uint64_t raw_len;
    uint64_t target;
} BlockRec;

static int64_t zigzag_decode(uint64_t v) {
    return (int64_t)(v >> 1) ^ -(int64_t)(v & 1u);
}

static uint64_t zigzag_encode(int64_t v) {
    return ((uint64_t)v << 1) ^ (uint64_t)(v >> 63);
}

// ---- the tree an archive is built from

typedef struct {
    char *path;
    unsigned char *data;
    size_t len;
    uint32_t mode;
    int64_t mtime;
    uint32_t nanos;
} CrushFileIn;

typedef struct {
    char *path;
    uint32_t mode;
    int64_t mtime;
    uint32_t nanos;
} CrushDirIn;

typedef struct {
    char *path;
    char *target;
    int64_t mtime;
    uint32_t nanos;
} CrushLinkIn;

typedef struct {
    CrushFileIn *files;
    size_t nfiles, files_cap;
    CrushDirIn *dirs;
    size_t ndirs, dirs_cap;
    CrushLinkIn *links;
    size_t nlinks, links_cap;
} CrushTree;

static char *crush_strdup_n(const char *s, size_t n) {
    char *p = (char *)malloc(n + 1);
    if (!p) return NULL;
    if (n) memcpy(p, s, n);
    p[n] = 0;
    return p;
}

static bool crush_tree_add_file(CrushTree *t, CrushFileIn f) {
    if (t->nfiles == t->files_cap) {
        size_t cap = t->files_cap ? t->files_cap * 2 : 8;
        CrushFileIn *n = (CrushFileIn *)realloc(t->files, cap * sizeof(CrushFileIn));
        if (!n) return false;
        t->files = n;
        t->files_cap = cap;
    }
    t->files[t->nfiles++] = f;
    return true;
}

static bool crush_tree_add_dir(CrushTree *t, CrushDirIn d) {
    if (t->ndirs == t->dirs_cap) {
        size_t cap = t->dirs_cap ? t->dirs_cap * 2 : 8;
        CrushDirIn *n = (CrushDirIn *)realloc(t->dirs, cap * sizeof(CrushDirIn));
        if (!n) return false;
        t->dirs = n;
        t->dirs_cap = cap;
    }
    t->dirs[t->ndirs++] = d;
    return true;
}

static bool crush_tree_add_link(CrushTree *t, CrushLinkIn l) {
    if (t->nlinks == t->links_cap) {
        size_t cap = t->links_cap ? t->links_cap * 2 : 8;
        CrushLinkIn *n = (CrushLinkIn *)realloc(t->links, cap * sizeof(CrushLinkIn));
        if (!n) return false;
        t->links = n;
        t->links_cap = cap;
    }
    t->links[t->nlinks++] = l;
    return true;
}

static void crush_tree_free(CrushTree *t) {
    for (size_t i = 0; i < t->nfiles; i++) {
        free(t->files[i].path);
        free(t->files[i].data);
    }
    for (size_t i = 0; i < t->ndirs; i++) free(t->dirs[i].path);
    for (size_t i = 0; i < t->nlinks; i++) {
        free(t->links[i].path);
        free(t->links[i].target);
    }
    free(t->files);
    free(t->dirs);
    free(t->links);
    memset(t, 0, sizeof *t);
}

// Extension first (lowercased), then the path: the same order the Rust
// reference sorts its file table in, so similar content sits together.
static const char *crush_ext(const char *path, size_t *len) {
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    if (!dot || dot == base) {
        *len = 0;
        return NULL;
    }
    *len = strlen(dot + 1);
    return dot + 1;
}

static int crush_ext_cmp(const void *pa, const void *pb) {
    const CrushFileIn *a = (const CrushFileIn *)pa;
    const CrushFileIn *b = (const CrushFileIn *)pb;
    size_t alen = 0, blen = 0;
    const char *ae = crush_ext(a->path, &alen);
    const char *be = crush_ext(b->path, &blen);
    size_t m = alen < blen ? alen : blen;
    for (size_t i = 0; i < m; i++) {
        int ac = tolower((unsigned char)ae[i]);
        int bc = tolower((unsigned char)be[i]);
        if (ac != bc) return ac < bc ? -1 : 1;
    }
    if (alen != blen) return alen < blen ? -1 : 1;
    return strcmp(a->path, b->path);
}

static int crush_dir_cmp(const void *pa, const void *pb) {
    return strcmp(((const CrushDirIn *)pa)->path, ((const CrushDirIn *)pb)->path);
}

static int crush_link_cmp(const void *pa, const void *pb) {
    return strcmp(((const CrushLinkIn *)pa)->path, ((const CrushLinkIn *)pb)->path);
}

static void crush_sort_tree(CrushTree *t) {
    if (t->nfiles > 1) qsort(t->files, t->nfiles, sizeof(CrushFileIn), crush_ext_cmp);
    if (t->ndirs > 1) qsort(t->dirs, t->ndirs, sizeof(CrushDirIn), crush_dir_cmp);
    if (t->nlinks > 1) qsort(t->links, t->nlinks, sizeof(CrushLinkIn), crush_link_cmp);
}

// ---- building

typedef struct {
    uint32_t crc;
    uint64_t len;
    uint64_t id;
} SeenBlock;

typedef struct {
    BlockRec *blocks;
    size_t nblocks, blocks_cap;
    SeenBlock *seen;
    size_t nseen, seen_cap;
    uint32_t content;
    uint64_t content_len;
} BuildState;

static bool crush_blocks_push(BuildState *st, BlockRec rec) {
    if (st->nblocks == st->blocks_cap) {
        size_t cap = st->blocks_cap ? st->blocks_cap * 2 : 16;
        BlockRec *n = (BlockRec *)realloc(st->blocks, cap * sizeof(BlockRec));
        if (!n) return false;
        st->blocks = n;
        st->blocks_cap = cap;
    }
    st->blocks[st->nblocks++] = rec;
    return true;
}

static bool crush_seen_push(BuildState *st, uint32_t crc, uint64_t len, uint64_t id) {
    if (st->nseen == st->seen_cap) {
        size_t cap = st->seen_cap ? st->seen_cap * 2 : 16;
        SeenBlock *n = (SeenBlock *)realloc(st->seen, cap * sizeof(SeenBlock));
        if (!n) return false;
        st->seen = n;
        st->seen_cap = cap;
    }
    st->seen[st->nseen].crc = crc;
    st->seen[st->nseen].len = len;
    st->seen[st->nseen].id = id;
    st->nseen++;
    return true;
}

// One block of original bytes: a reference to an earlier identical block, or
// the stored/LZ choice. The record lands at the end of `out` and its index
// entry is appended to `st`.
static const char *crush_write_block(BuildState *st, CBuf *out, const unsigned char *raw,
                                     size_t raw_len) {
    uint32_t bcrc = crush_crc32c(raw, raw_len);
    st->content = crush_crc_update(st->content, raw, raw_len);
    st->content_len += raw_len;
    uint64_t id = st->nblocks;

    int64_t dup = -1;
    for (size_t i = 0; i < st->nseen; i++)
        if (st->seen[i].crc == bcrc && st->seen[i].len == raw_len) {
            dup = (int64_t)st->seen[i].id;
            break;
        }

    CBuf payload;
    memset(&payload, 0, sizeof payload);
    payload.ok = true;
    uint8_t kind;
    uint64_t target = 0;
    const char *err = NULL;
    if (dup >= 0) {
        kind = CRUSH_KIND_REF;
        target = (uint64_t)dup;
    } else {
        err = crush_compress_block(raw, raw_len, &kind, &payload);
        if (err) {
            free(payload.data);
            return err;
        }
    }

    CBuf rec;
    memset(&rec, 0, sizeof rec);
    rec.ok = true;
    cbuf_byte(&rec, kind);
    cbuf_varint(&rec, raw_len);
    cbuf_varint(&rec, payload.len);
    cbuf_u32(&rec, bcrc);
    if (kind == CRUSH_KIND_REF) cbuf_varint(&rec, target);
    if (rec.ok && payload.len) cbuf_put(&rec, payload.data, payload.len);
    free(payload.data);
    if (!rec.ok) {
        free(rec.data);
        return "out of memory compressing";
    }
    uint64_t off = out->len;
    if (!cbuf_put(out, rec.data, rec.len)) {
        free(rec.data);
        return "out of memory compressing";
    }
    BlockRec br;
    br.kind = kind;
    br.off = off;
    br.rec_len = rec.len;
    br.raw_len = raw_len;
    br.target = target;
    free(rec.data);
    if (!crush_blocks_push(st, br)) return "out of memory compressing";
    if (dup < 0 && !crush_seen_push(st, bcrc, raw_len, id))
        return "out of memory compressing";
    return NULL;
}

static const char *crush_build_tree(CrushTree *tree, CBuf *out) {
    crush_crc_init();
    static const unsigned char magic[6] = {'C', 'R', 'U', 'S', 'H', 1};
    unsigned char hdr[12];
    memcpy(hdr, magic, 6);
    hdr[6] = 1;  // flags: blocks may reference an earlier identical block
    hdr[7] = CRUSH_BLOCK_LOG2;
    uint32_t hc = crush_crc32c(hdr, 8);
    hdr[8] = (unsigned char)hc;
    hdr[9] = (unsigned char)(hc >> 8);
    hdr[10] = (unsigned char)(hc >> 16);
    hdr[11] = (unsigned char)(hc >> 24);
    out->ok = true;
    if (!cbuf_put(out, hdr, sizeof hdr)) return "out of memory compressing";

    crush_sort_tree(tree);
    size_t *first_block = NULL;
    size_t *block_count = NULL;
    if (tree->nfiles) {
        first_block = (size_t *)calloc(tree->nfiles, sizeof(size_t));
        block_count = (size_t *)calloc(tree->nfiles, sizeof(size_t));
        if (!first_block || !block_count) {
            free(first_block);
            free(block_count);
            return "out of memory compressing";
        }
    }
    BuildState st;
    memset(&st, 0, sizeof st);
    st.content = 0xFFFFFFFFu;
    const char *err = NULL;
    for (size_t i = 0; i < tree->nfiles && !err; i++) {
        CrushFileIn *f = &tree->files[i];
        first_block[i] = st.nblocks;
        for (size_t start = 0; start < f->len; start += CRUSH_BLOCK_SIZE) {
            size_t end = start + CRUSH_BLOCK_SIZE < f->len ? start + CRUSH_BLOCK_SIZE : f->len;
            err = crush_write_block(&st, out, f->data + start, end - start);
            if (err) break;
        }
        block_count[i] = st.nblocks - first_block[i];
    }

    CBuf idx;
    memset(&idx, 0, sizeof idx);
    idx.ok = true;
    if (!err) {
        cbuf_byte(&idx, 1);
        cbuf_varint(&idx, tree->nfiles);
        for (size_t i = 0; i < tree->nfiles; i++) {
            CrushFileIn *f = &tree->files[i];
            size_t plen = strlen(f->path);
            cbuf_varint(&idx, plen);
            cbuf_put(&idx, f->path, plen);
            cbuf_varint(&idx, f->mode);
            cbuf_varint(&idx, zigzag_encode(f->mtime));
            cbuf_varint(&idx, f->nanos);
            cbuf_varint(&idx, f->len);
            cbuf_varint(&idx, block_count[i]);
            int64_t prev = 0;
            for (size_t j = 0; j < block_count[i]; j++) {
                int64_t id = (int64_t)(first_block[i] + j);
                cbuf_varint(&idx, zigzag_encode(id - prev));
                prev = id;
            }
        }
        cbuf_varint(&idx, st.nblocks);
        uint64_t prev_off = 0;
        for (size_t i = 0; i < st.nblocks; i++) {
            cbuf_varint(&idx, st.blocks[i].off - prev_off);
            cbuf_varint(&idx, st.blocks[i].rec_len);
            cbuf_varint(&idx, st.blocks[i].raw_len);
            cbuf_byte(&idx, st.blocks[i].kind);
            if (st.blocks[i].kind == CRUSH_KIND_REF) cbuf_varint(&idx, st.blocks[i].target);
            prev_off = st.blocks[i].off;
        }
        cbuf_varint(&idx, tree->ndirs);
        for (size_t i = 0; i < tree->ndirs; i++) {
            CrushDirIn *d = &tree->dirs[i];
            size_t plen = strlen(d->path);
            cbuf_varint(&idx, plen);
            cbuf_put(&idx, d->path, plen);
            cbuf_varint(&idx, d->mode);
            cbuf_varint(&idx, zigzag_encode(d->mtime));
            cbuf_varint(&idx, d->nanos);
        }
        cbuf_varint(&idx, tree->nlinks);
        for (size_t i = 0; i < tree->nlinks; i++) {
            CrushLinkIn *l = &tree->links[i];
            size_t plen = strlen(l->path);
            size_t tlen = strlen(l->target);
            cbuf_varint(&idx, plen);
            cbuf_put(&idx, l->path, plen);
            cbuf_varint(&idx, tlen);
            cbuf_put(&idx, l->target, tlen);
            cbuf_varint(&idx, zigzag_encode(l->mtime));
            cbuf_varint(&idx, l->nanos);
        }
    }
    free(first_block);
    free(block_count);
    free(st.blocks);
    free(st.seen);
    if (!err && !idx.ok) err = "out of memory compressing";
    if (err) {
        free(idx.data);
        return err;
    }

    uint64_t index_off = out->len;
    if (!cbuf_put(out, idx.data, idx.len)) {
        free(idx.data);
        return "out of memory compressing";
    }
    static const unsigned char tmagic[4] = {'C', 'R', 'Z', 'E'};
    cbuf_put(out, tmagic, 4);
    cbuf_u64(out, index_off);
    cbuf_u32(out, (uint32_t)idx.len);
    cbuf_u32(out, crush_crc32c(idx.data, idx.len));
    free(idx.data);
    cbuf_u64(out, st.content_len);
    cbuf_u32(out, st.content ^ 0xFFFFFFFFu);
    if (!out->ok) return "out of memory compressing";
    return NULL;
}

static const char *crush_build(const unsigned char *in, size_t n, const unsigned char *name,
                               size_t name_len, CBuf *out) {
    CrushTree tree;
    memset(&tree, 0, sizeof tree);
    CrushFileIn f;
    memset(&f, 0, sizeof f);
    f.path = crush_strdup_n((const char *)name, name_len);
    f.data = (unsigned char *)in;
    f.len = n;
    f.mode = 0644;
    if (!f.path || !crush_tree_add_file(&tree, f)) {
        free(f.path);
        return "out of memory compressing";
    }
    const char *err = crush_build_tree(&tree, out);
    tree.files[0].data = NULL;  // borrowed from the caller
    crush_tree_free(&tree);
    return err;
}

// ---- walking a directory

static const char *crush_join(const char *a, const char *b, char *buf, size_t cap) {
    int n = snprintf(buf, cap, "%s/%s", a, b);
    if (n < 0 || (size_t)n >= cap) return "path is too long";
    return NULL;
}

static const char *crush_read_file_bytes(const char *path, unsigned char **data, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return "cannot read a file in the directory";
    CBuf b;
    memset(&b, 0, sizeof b);
    b.ok = true;
    unsigned char tmp[65536];
    for (;;) {
        size_t got = fread(tmp, 1, sizeof tmp, f);
        if (got && !cbuf_put(&b, tmp, got)) {
            fclose(f);
            free(b.data);
            return "out of memory compressing";
        }
        if (got < sizeof tmp) {
            if (ferror(f)) {
                fclose(f);
                free(b.data);
                return "cannot read a file in the directory";
            }
            break;
        }
    }
    fclose(f);
    *data = b.data;
    *len = b.len;
    return NULL;
}

static const char *crush_walk_dir(const char *abs, const char *rel, CrushTree *t) {
    DIR *d = opendir(abs);
    if (!d) return "cannot read the directory";
    char **names = NULL;
    size_t n = 0, cap = 0;
    struct dirent *e;
    const char *err = NULL;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        if (n == cap) {
            size_t nc = cap ? cap * 2 : 16;
            char **grown = (char **)realloc(names, nc * sizeof(char *));
            if (!grown) {
                err = "out of memory compressing";
                break;
            }
            names = grown;
            cap = nc;
        }
        names[n] = crush_strdup_n(e->d_name, strlen(e->d_name));
        if (!names[n]) {
            err = "out of memory compressing";
            break;
        }
        n++;
    }
    closedir(d);
    // Child names in byte order, so the walk and the index are deterministic.
    for (size_t i = 1; i < n && !err; i++) {
        char *key = names[i];
        size_t j = i;
        while (j > 0 && strcmp(names[j - 1], key) > 0) {
            names[j] = names[j - 1];
            j--;
        }
        names[j] = key;
    }
    for (size_t i = 0; i < n && !err; i++) {
        char child_abs[4096];
        char child_rel[4096];
        err = crush_join(abs, names[i], child_abs, sizeof child_abs);
        if (!err) err = crush_join(rel, names[i], child_rel, sizeof child_rel);
        if (err) break;
        struct stat st;
        if (lstat(child_abs, &st) != 0) {
            err = "cannot read a file in the directory";
            break;
        }
        if (S_ISLNK(st.st_mode)) {
            char target[4096];
            ssize_t tl = readlink(child_abs, target, sizeof target - 1);
            if (tl < 0) {
                err = "cannot read a symbolic link";
                break;
            }
            target[tl] = 0;
            CrushLinkIn l;
            memset(&l, 0, sizeof l);
            l.path = crush_strdup_n(child_rel, strlen(child_rel));
            l.target = crush_strdup_n(target, (size_t)tl);
            if (!l.path || !l.target || !crush_tree_add_link(t, l)) {
                free(l.path);
                free(l.target);
                err = "out of memory compressing";
                break;
            }
        } else if (S_ISDIR(st.st_mode)) {
            CrushDirIn di;
            memset(&di, 0, sizeof di);
            di.path = crush_strdup_n(child_rel, strlen(child_rel));
            di.mode = (uint32_t)(st.st_mode & 07777);
            di.mtime = (int64_t)st.st_mtime;
            di.nanos = 0;
            if (!di.path || !crush_tree_add_dir(t, di)) {
                free(di.path);
                err = "out of memory compressing";
                break;
            }
            err = crush_walk_dir(child_abs, child_rel, t);
        } else if (S_ISREG(st.st_mode)) {
            CrushFileIn f;
            memset(&f, 0, sizeof f);
            f.path = crush_strdup_n(child_rel, strlen(child_rel));
            f.mode = (uint32_t)(st.st_mode & 07777);
            f.mtime = (int64_t)st.st_mtime;
            f.nanos = 0;
            if (!f.path) {
                err = "out of memory compressing";
                break;
            }
            err = crush_read_file_bytes(child_abs, &f.data, &f.len);
            if (err || !crush_tree_add_file(t, f)) {
                free(f.path);
                free(f.data);
                if (!err) err = "out of memory compressing";
                break;
            }
        }
    }
    for (size_t i = 0; i < n; i++) free(names[i]);
    free(names);
    return err;
}

// A path inside the archive: the last component for an absolute input, the
// cleaned path when it was relative, and never a leading slash.
static void crush_root_name(const char *input, char *out, size_t cap) {
    size_t len = strlen(input);
    while (len > 1 && input[len - 1] == '/') len--;
    const char *base = input;
    size_t blen = len;
    if (len > 0 && input[0] == '/') {
        size_t end = len;
        while (end > 1 && input[end - 1] == '/') end--;
        size_t at = end;
        while (at > 0 && input[at - 1] != '/') at--;
        base = input + at;
        blen = end - at;
    } else {
        while (blen > 2 && base[0] == '.' && base[1] == '/') {
            base += 2;
            blen -= 2;
        }
    }
    if (blen == 0 || blen >= cap) blen = cap > 0 ? cap - 1 : 0;
    if (blen == 0) {
        snprintf(out, cap, "archive");
        return;
    }
    memcpy(out, base, blen);
    out[blen] = 0;
}

static const char *crush_collect(const char *input, CrushTree *t) {
    struct stat st;
    if (lstat(input, &st) != 0) return "no such file or directory";
    char root[1024];
    crush_root_name(input, root, sizeof root);
    if (S_ISDIR(st.st_mode)) {
        CrushDirIn d;
        memset(&d, 0, sizeof d);
        d.path = crush_strdup_n(root, strlen(root));
        d.mode = (uint32_t)(st.st_mode & 07777);
        d.mtime = (int64_t)st.st_mtime;
        if (!d.path || !crush_tree_add_dir(t, d)) {
            free(d.path);
            return "out of memory compressing";
        }
        return crush_walk_dir(input, root, t);
    }
    if (S_ISLNK(st.st_mode)) {
        char target[4096];
        ssize_t tl = readlink(input, target, sizeof target - 1);
        if (tl < 0) return "cannot read a symbolic link";
        target[tl] = 0;
        CrushLinkIn l;
        memset(&l, 0, sizeof l);
        l.path = crush_strdup_n(root, strlen(root));
        l.target = crush_strdup_n(target, (size_t)tl);
        l.mtime = (int64_t)st.st_mtime;
        if (!l.path || !l.target || !crush_tree_add_link(t, l)) {
            free(l.path);
            free(l.target);
            return "out of memory compressing";
        }
        return NULL;
    }
    if (S_ISREG(st.st_mode)) {
        CrushFileIn f;
        memset(&f, 0, sizeof f);
        f.path = crush_strdup_n(root, strlen(root));
        f.mode = (uint32_t)(st.st_mode & 07777);
        f.mtime = (int64_t)st.st_mtime;
        if (!f.path) return "out of memory compressing";
        const char *err = crush_read_file_bytes(input, &f.data, &f.len);
        if (err || !crush_tree_add_file(t, f)) {
            free(f.path);
            free(f.data);
            return err ? err : "out of memory compressing";
        }
        return NULL;
    }
    return "not a file, directory or symbolic link";
}

// ---- reading

typedef struct {
    char *path;
    uint32_t mode;
    int64_t mtime;
    uint32_t nanos;
    uint64_t size;
    uint64_t *ids;
    size_t nids;
} ArcFile;

typedef struct {
    char *path;
    uint32_t mode;
    int64_t mtime;
    uint32_t nanos;
} ArcDir;

typedef struct {
    char *path;
    char *target;
    int64_t mtime;
    uint32_t nanos;
} ArcLink;

typedef struct {
    ArcFile *files;
    size_t nfiles;
    ArcDir *dirs;
    size_t ndirs;
    ArcLink *links;
    size_t nlinks;
    BlockRec *blocks;
    size_t nblocks;
    uint64_t content_len;
    uint32_t content_crc;
    size_t archive_len;
} CrushArchive;

static void crush_archive_free(CrushArchive *a) {
    for (size_t i = 0; i < a->nfiles; i++) {
        free(a->files[i].path);
        free(a->files[i].ids);
    }
    for (size_t i = 0; i < a->ndirs; i++) free(a->dirs[i].path);
    for (size_t i = 0; i < a->nlinks; i++) {
        free(a->links[i].path);
        free(a->links[i].target);
    }
    free(a->files);
    free(a->dirs);
    free(a->links);
    free(a->blocks);
    memset(a, 0, sizeof *a);
}

static char *cur_string(Cur *c, size_t *len_out) {
    uint64_t len = cur_varint(c);
    if (c->bad || len > (uint64_t)(c->len - c->pos)) {
        c->bad = true;
        return NULL;
    }
    char *s = (char *)malloc((size_t)len + 1);
    if (!s) {
        c->bad = true;
        return NULL;
    }
    memcpy(s, c->p + c->pos, (size_t)len);
    s[len] = 0;
    c->pos += (size_t)len;
    if (len_out) *len_out = (size_t)len;
    return s;
}

static const char *crush_archive_open(const unsigned char *buf, size_t n, CrushArchive *a) {
    memset(a, 0, sizeof *a);
    a->archive_len = n;
    crush_crc_init();
    static const unsigned char magic[6] = {'C', 'R', 'U', 'S', 'H', 1};
    if (n < 12 + 32 || memcmp(buf, magic, 6) != 0) return "not a crush archive";
    if (crush_crc32c(buf, 8) != store_u32_le(buf + 8))
        return "header checksum does not match";
    const unsigned char *t = buf + (n - 32);
    if (memcmp(t, "CRZE", 4) != 0) return "not a crush archive";
    uint64_t index_off = load_u64_le(t + 4);
    uint32_t index_len = store_u32_le(t + 12);
    uint32_t index_crc = store_u32_le(t + 16);
    a->content_len = load_u64_le(t + 20);
    a->content_crc = store_u32_le(t + 28);
    if (index_off < 12 || index_off > n - 32 || index_len > n - 32 - index_off)
        return "the index is outside the archive";
    const unsigned char *idx = buf + index_off;
    if (crush_crc32c(idx, index_len) != index_crc)
        return "the index checksum does not match";

    Cur c = {idx, index_len, 0, false};
    if (cur_u8(&c) != 1) return "unsupported index version";
    uint64_t nfiles = cur_varint(&c);
    if (c.bad) return "truncated index";
    if (nfiles > (1ull << 24)) return "truncated index";
    if (nfiles) {
        a->files = (ArcFile *)calloc((size_t)nfiles, sizeof(ArcFile));
        if (!a->files) return "out of memory decompressing";
    }
    a->nfiles = (size_t)nfiles;
    for (size_t i = 0; i < a->nfiles; i++) {
        ArcFile *f = &a->files[i];
        f->path = cur_string(&c, NULL);
        if (c.bad || !f->path) return "truncated index";
        f->mode = (uint32_t)cur_varint(&c);
        f->mtime = zigzag_decode(cur_varint(&c));
        f->nanos = (uint32_t)cur_varint(&c);
        f->size = cur_varint(&c);
        uint64_t nids = cur_varint(&c);
        if (c.bad || nids > (1ull << 24) || nids > (c.len - c.pos)) return "truncated index";
        f->nids = (size_t)nids;
        if (nids) {
            f->ids = (uint64_t *)malloc((size_t)nids * sizeof(uint64_t));
            if (!f->ids) return "out of memory decompressing";
        }
        int64_t prev = 0;
        for (size_t j = 0; j < f->nids; j++) {
            int64_t delta = zigzag_decode(cur_varint(&c));
            if (c.bad) return "truncated index";
            if ((delta > 0 && prev > INT64_MAX - delta) ||
                (delta < 0 && prev < INT64_MIN - delta))
                return "block id outside the index";
            int64_t id = prev + delta;
            if (id < 0) return "block id outside the index";
            f->ids[j] = (uint64_t)id;
            prev = id;
        }
    }
    uint64_t nblocks = cur_varint(&c);
    if (c.bad || nblocks > (1ull << 24) || nblocks > (c.len - c.pos) / 4)
        return "truncated index";
    a->nblocks = (size_t)nblocks;
    if (nblocks) {
        a->blocks = (BlockRec *)calloc((size_t)nblocks, sizeof(BlockRec));
        if (!a->blocks) return "out of memory decompressing";
    }
    uint64_t prev_off = 0;
    for (size_t i = 0; i < a->nblocks; i++) {
        BlockRec *b = &a->blocks[i];
        uint64_t delta_off = cur_varint(&c);
        if (c.bad) return "truncated index";
        if (delta_off > UINT64_MAX - prev_off) return "truncated index";
        b->off = prev_off + delta_off;
        b->rec_len = cur_varint(&c);
        b->raw_len = cur_varint(&c);
        unsigned kind = cur_u8(&c);
        if (kind == CRUSH_KIND_REF) b->target = cur_varint(&c);
        if (c.bad) return "truncated index";
        b->kind = (uint8_t)kind;
        prev_off = b->off;
    }
    uint64_t ndirs = cur_varint(&c);
    if (c.bad || ndirs > (1ull << 24)) return "truncated index";
    a->ndirs = (size_t)ndirs;
    if (ndirs) {
        a->dirs = (ArcDir *)calloc((size_t)ndirs, sizeof(ArcDir));
        if (!a->dirs) return "out of memory decompressing";
    }
    for (size_t i = 0; i < a->ndirs; i++) {
        ArcDir *d = &a->dirs[i];
        d->path = cur_string(&c, NULL);
        d->mode = (uint32_t)cur_varint(&c);
        d->mtime = zigzag_decode(cur_varint(&c));
        d->nanos = (uint32_t)cur_varint(&c);
        if (c.bad || !d->path) return "truncated index";
    }
    uint64_t nlinks = cur_varint(&c);
    if (c.bad || nlinks > (1ull << 24)) return "truncated index";
    a->nlinks = (size_t)nlinks;
    if (nlinks) {
        a->links = (ArcLink *)calloc((size_t)nlinks, sizeof(ArcLink));
        if (!a->links) return "out of memory decompressing";
    }
    for (size_t i = 0; i < a->nlinks; i++) {
        ArcLink *l = &a->links[i];
        l->path = cur_string(&c, NULL);
        l->target = cur_string(&c, NULL);
        l->mtime = zigzag_decode(cur_varint(&c));
        l->nanos = (uint32_t)cur_varint(&c);
        if (c.bad || !l->path || !l->target) return "truncated index";
    }
    return NULL;
}

// One block, references resolved: the record's checksum of the original bytes
// is checked here so a caller never receives bytes an archive disagrees with.
static const char *crush_decode_block(const unsigned char *buf, size_t n, const CrushArchive *a,
                                      uint64_t id, CBuf *out) {
    for (int hop = 0; hop < 8; hop++) {
        if (id >= a->nblocks) return "block id outside the index";
        const BlockRec *b = &a->blocks[id];
        if (b->off > n - 32 || b->rec_len > n - 32 - b->off || b->rec_len < 7)
            return "block record is outside the archive";
        Cur rc = {buf + b->off, (size_t)b->rec_len, 0, false};
        unsigned rkind = cur_u8(&rc);
        uint64_t rraw = cur_varint(&rc);
        uint64_t renc = cur_varint(&rc);
        uint32_t rcrc = cur_u32(&rc);
        uint64_t target = 0;
        if (rkind == CRUSH_KIND_REF) target = cur_varint(&rc);
        if (rc.bad || renc > (uint64_t)(rc.len - rc.pos)) return "truncated block record";
        if (rraw != b->raw_len || rkind != b->kind)
            return "the index disagrees with the block record";
        if (rkind == CRUSH_KIND_REF) {
            id = target;
            continue;
        }
        const unsigned char *payload = rc.p + rc.pos;
        CBuf raw;
        memset(&raw, 0, sizeof raw);
        raw.ok = true;
        const char *err = NULL;
        if (rkind == CRUSH_KIND_STORED) {
            if (renc != rraw) {
                err = "stored block length disagrees";
            } else if (!cbuf_put(&raw, payload, (size_t)renc)) {
                err = "out of memory decompressing";
            }
        } else if (rkind == CRUSH_KIND_LZ) {
            err = lz_decompress(payload, (size_t)renc, (size_t)rraw, &raw);
        } else if (rkind == CRUSH_KIND_BWT) {
            err = "BWT blocks are not supported yet";
        } else {
            err = "unknown block engine";
        }
        if (!err && raw.len != rraw) err = "block decoded to the wrong length";
        if (!err && crush_crc32c(raw.data, raw.len) != rcrc)
            err = "block checksum does not match";
        if (err) {
            free(raw.data);
            return err;
        }
        if (raw.len && !cbuf_put(out, raw.data, raw.len)) {
            free(raw.data);
            return "out of memory decompressing";
        }
        free(raw.data);
        return NULL;
    }
    return "reference chain runs too deep";
}

static const char *crush_file_data(const unsigned char *buf, size_t n, const CrushArchive *a,
                                   const ArcFile *f, CBuf *out) {
    out->ok = true;
    for (size_t i = 0; i < f->nids; i++) {
        const char *err = crush_decode_block(buf, n, a, f->ids[i], out);
        if (err) return err;
    }
    if (out->len != f->size) return "file came out the wrong size";
    return NULL;
}

static Value crush_list(Value blob) {
    if (!is_str(blob)) {
        tandem_throw(tandem_error_new("Type error: crush.list expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(tandem_str_from_value(blob));
    CrushArchive a;
    const char *err = crush_archive_open((const unsigned char *)s->data, s->len, &a);
    if (err) {
        crush_archive_free(&a);
        char msg[200];
        snprintf(msg, sizeof msg, "crush.list: %s", err);
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    Value out = tandem_array_new(a.nfiles + a.ndirs + a.nlinks);
    for (size_t i = 0; i < a.nfiles; i++) {
        ArcFile *f = &a.files[i];
        Value o = tandem_objmap_new();
        tandem_objmap_set(o, "path", tandem_str_new(f->path, strlen(f->path)));
        tandem_objmap_set(o, "kind", tandem_str_new("file", 4));
        tandem_objmap_set(o, "size", from_double((double)f->size));
        tandem_objmap_set(o, "mode", from_double((double)f->mode));
        tandem_objmap_set(o, "mtime", from_double((double)f->mtime));
        tandem_array_push(out, o);
    }
    for (size_t i = 0; i < a.ndirs; i++) {
        ArcDir *d = &a.dirs[i];
        Value o = tandem_objmap_new();
        tandem_objmap_set(o, "path", tandem_str_new(d->path, strlen(d->path)));
        tandem_objmap_set(o, "kind", tandem_str_new("dir", 3));
        tandem_objmap_set(o, "size", from_double(0));
        tandem_objmap_set(o, "mode", from_double((double)d->mode));
        tandem_objmap_set(o, "mtime", from_double((double)d->mtime));
        tandem_array_push(out, o);
    }
    for (size_t i = 0; i < a.nlinks; i++) {
        ArcLink *l = &a.links[i];
        Value o = tandem_objmap_new();
        tandem_objmap_set(o, "path", tandem_str_new(l->path, strlen(l->path)));
        tandem_objmap_set(o, "kind", tandem_str_new("symlink", 7));
        tandem_objmap_set(o, "size", from_double(0));
        tandem_objmap_set(o, "mode", from_double(0));
        tandem_objmap_set(o, "mtime", from_double((double)l->mtime));
        tandem_objmap_set(o, "target", tandem_str_new(l->target, strlen(l->target)));
        tandem_array_push(out, o);
    }
    crush_archive_free(&a);
    return out;
}

static Value crush_extract(Value blob) {
    if (!is_str(blob)) {
        tandem_throw(tandem_error_new("Type error: crush.extract expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(tandem_str_from_value(blob));
    CrushArchive a;
    const char *err = crush_archive_open((const unsigned char *)s->data, s->len, &a);
    if (err) {
        crush_archive_free(&a);
        char msg[200];
        snprintf(msg, sizeof msg, "crush.extract: %s", err);
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    Value out = tandem_array_new(a.nfiles + a.ndirs + a.nlinks);
    uint32_t content = 0xFFFFFFFFu;
    uint64_t total = 0;
    for (size_t i = 0; i < a.nfiles && !err; i++) {
        ArcFile *f = &a.files[i];
        CBuf data;
        memset(&data, 0, sizeof data);
        data.ok = true;
        err = crush_file_data((const unsigned char *)s->data, s->len, &a, f, &data);
        if (!err) {
            content = crush_crc_update(content, data.data, data.len);
            total += data.len;
            Value o = tandem_objmap_new();
            tandem_objmap_set(o, "path", tandem_str_new(f->path, strlen(f->path)));
            tandem_objmap_set(o, "kind", tandem_str_new("file", 4));
            tandem_objmap_set(o, "size", from_double((double)f->size));
            tandem_objmap_set(o, "data", tandem_str_new(data.len ? (const char *)data.data : "",
                                                        data.len));
            tandem_array_push(out, o);
        }
        free(data.data);
    }
    if (!err && (total != a.content_len || (content ^ 0xFFFFFFFFu) != a.content_crc))
        err = "content checksum does not match";
    if (!err) {
        for (size_t i = 0; i < a.ndirs; i++) {
            ArcDir *d = &a.dirs[i];
            Value o = tandem_objmap_new();
            tandem_objmap_set(o, "path", tandem_str_new(d->path, strlen(d->path)));
            tandem_objmap_set(o, "kind", tandem_str_new("dir", 3));
            tandem_objmap_set(o, "data", tandem_str_new("", 0));
            tandem_array_push(out, o);
        }
        for (size_t i = 0; i < a.nlinks; i++) {
            ArcLink *l = &a.links[i];
            Value o = tandem_objmap_new();
            tandem_objmap_set(o, "path", tandem_str_new(l->path, strlen(l->path)));
            tandem_objmap_set(o, "kind", tandem_str_new("symlink", 7));
            tandem_objmap_set(o, "data", tandem_str_new("", 0));
            tandem_objmap_set(o, "target", tandem_str_new(l->target, strlen(l->target)));
            tandem_array_push(out, o);
        }
    }
    crush_archive_free(&a);
    if (err) {
        char msg[200];
        snprintf(msg, sizeof msg, "crush.extract: %s", err);
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    return out;
}

static const char *crush_extract_single(const unsigned char *buf, size_t n, CBuf *out) {
    CrushArchive a;
    const char *err = crush_archive_open(buf, n, &a);
    if (err) {
        crush_archive_free(&a);
        return err;
    }
    if (a.nfiles == 0) {
        crush_archive_free(&a);
        return "the archive holds no files";
    }
    if (a.nfiles > 1) {
        crush_archive_free(&a);
        return "the archive holds more than one file";
    }
    memset(out, 0, sizeof *out);
    err = crush_file_data(buf, n, &a, &a.files[0], out);
    if (!err && (out->len != a.content_len ||
                 crush_crc32c(out->data, out->len) != a.content_crc))
        err = "content checksum does not match";
    crush_archive_free(&a);
    if (err) {
        free(out->data);
        out->data = NULL;
        out->len = 0;
    }
    return err;
}

// ------------------------------------------------------------------- public

static Value crush_compress(Value data, Value namev) {
    if (!is_str(data)) {
        tandem_throw(tandem_error_new("Type error: crush.compress expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(tandem_str_from_value(data));
    const unsigned char *name = (const unsigned char *)"data";
    size_t name_len = 4;
    if (is_str(namev)) {
        Str *ns = str_view(tandem_str_from_value(namev));
        name = (const unsigned char *)ns->data;
        name_len = ns->len;
    }
    CBuf out;
    memset(&out, 0, sizeof out);
    const char *err = crush_build((const unsigned char *)s->data, s->len, name, name_len, &out);
    if (err) {
        free(out.data);
        char msg[200];
        snprintf(msg, sizeof msg, "crush.compress: %s", err);
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    Value r = tandem_str_new((const char *)out.data, out.len);
    free(out.data);
    return r;
}

static Value crush_compress_dir(Value pathv) {
    if (!is_str(pathv)) {
        tandem_throw(tandem_error_new("Type error: crush.compressDir expects a path"));
        return V_UNDEF;
    }
    Str *ps = str_view(tandem_str_from_value(pathv));
    char *path = crush_strdup_n(ps->data, ps->len);
    if (!path) {
        tandem_throw(tandem_error_new("crush.compressDir: out of memory"));
        return V_UNDEF;
    }
    CrushTree tree;
    memset(&tree, 0, sizeof tree);
    const char *err = crush_collect(path, &tree);
    free(path);
    CBuf out;
    memset(&out, 0, sizeof out);
    if (!err) err = crush_build_tree(&tree, &out);
    crush_tree_free(&tree);
    if (err) {
        free(out.data);
        char msg[200];
        snprintf(msg, sizeof msg, "crush.compressDir: %s", err);
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    Value r = tandem_str_new((const char *)out.data, out.len);
    free(out.data);
    return r;
}

static Value crush_decompress(Value blob) {
    if (!is_str(blob)) {
        tandem_throw(tandem_error_new("Type error: crush.decompress expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(tandem_str_from_value(blob));
    CBuf out;
    memset(&out, 0, sizeof out);
    const char *err = crush_extract_single((const unsigned char *)s->data, s->len, &out);
    if (err) {
        free(out.data);
        char msg[200];
        snprintf(msg, sizeof msg, "crush.decompress: %s", err);
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    Value r = tandem_str_new(out.len ? (const char *)out.data : "", out.len);
    free(out.data);
    return r;
}

Value tandem_crush_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a2;
    switch (id) {
    case M_CRUSH_COMPRESS:
        return crush_compress(a0, a1);
    case M_CRUSH_DECOMPRESS:
        return crush_decompress(a0);
    case M_CRUSH_COMPRESS_DIR:
        return crush_compress_dir(a0);
    case M_CRUSH_LIST:
        return crush_list(a0);
    case M_CRUSH_EXTRACT:
        return crush_extract(a0);
    default:
        tandem_throw(tandem_error_new("crush: unknown method"));
        return V_UNDEF;
    }
}
