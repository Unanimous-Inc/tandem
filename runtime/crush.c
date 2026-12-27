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
// identical blocks are stored once and referenced (kind 4). Each other block
// is either stored (kind 1) or coded by the LZ engine (kind 2): a hash-chain
// match finder, four repeat distances and an adaptive binary range coder over
// the token grammar the Rust oracle and the tandem port share, so the bytes
// this writes are the bytes the crush CLI reads and the bytes it writes are
// decoded here.

#include "tandem.h"

#include <stdlib.h>
#include <string.h>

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
    int32_t *head = (int32_t *)malloc(CRUSH_HASH_SIZE * sizeof(int32_t));
    int32_t *head3 = (int32_t *)malloc(CRUSH_HASH3_SIZE * sizeof(int32_t));
    int32_t *prev = (int32_t *)malloc((n + 1) * sizeof(int32_t));
    if (!head || !head3 || !prev) {
        free(head);
        free(head3);
        free(prev);
        return 0;
    }
    for (size_t i = 0; i < CRUSH_HASH_SIZE; i++) head[i] = -1;
    for (size_t i = 0; i < CRUSH_HASH3_SIZE; i++) head3[i] = -1;
    for (size_t i = 0; i <= n; i++) prev[i] = -1;
    Finder f = {data, n, head, head3, prev, 0};
    RangeEnc e;
    memset(&e, 0, sizeof e);
    e.range = 0xFFFFFFFFu;
    e.cache_size = 1;
    e.out.ok = true;
    LzModels *m = (LzModels *)malloc(sizeof(LzModels));
    if (!m) {
        free(head);
        free(head3);
        free(prev);
        return 0;
    }
    models_init(m);

    uint32_t reps[4] = {1, 1, 1, 1};
    int state = 0;
    size_t p = 0;
    while (p < n) {
        finder_insert_upto(&f, p);
        size_t limit = n - p < CRUSH_MAX_MATCH ? n - p : CRUSH_MAX_MATCH;
        size_t blen = 0;
        uint32_t bdist = 0;
        if (limit >= 2) {
            for (int i = 0; i < 4; i++) {
                uint32_t d = reps[i];
                if (d > 0 && (size_t)d <= p) {
                    size_t l = finder_match_len(data, p, p - d, limit);
                    if (l >= 2 && l > blen) {
                        blen = l;
                        bdist = d;
                    }
                }
            }
        }
        if (limit >= 3) {
            int32_t q = head[finder_hash(data, n, p)];
            int steps = 0;
            while (q >= 0 && steps < 32) {
                if ((size_t)q >= p) break;
                size_t l = finder_match_len(data, p, (size_t)q, limit);
                if (l > blen) {
                    blen = l;
                    bdist = (uint32_t)(p - (size_t)q);
                }
                steps++;
                if (blen >= 96) break;
                int32_t nx = prev[q];
                if (nx < 0 || nx >= q) break;
                q = nx;
            }
        }
        int pos_state = (int)(p & 3u);
        if (blen < 2) {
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
            if (reps[i] == bdist) rep_idx = i;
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
            enc_len(&e, &m->rlen, 0, (uint32_t)blen);
            uint32_t v = reps[rep_idx];
            for (int j = rep_idx; j > 0; j--) reps[j] = reps[j - 1];
            reps[0] = v;
            state = state_rep(state);
        } else {
            rc_enc_bit(&e, &m->is_rep[state], 0);
            enc_len(&e, &m->len, pos_state, (uint32_t)blen);
            enc_dist(&e, m, bdist, (uint32_t)blen);
            reps[3] = reps[2];
            reps[2] = reps[1];
            reps[1] = reps[0];
            reps[0] = bdist;
            state = state_match(state);
        }
        p += blen;
        finder_insert_upto(&f, p);
    }
    for (int i = 0; i < 5; i++) rc_shift_low(&e);
    free(m);
    free(head);
    free(head3);
    free(prev);
    if (!e.out.ok) {
        free(e.out.data);
        return 0;
    }
    *out = e.out;
    return 1;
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

static const char *crush_build(const unsigned char *in, size_t n,
                               const unsigned char *name, size_t name_len,
                               CBuf *out) {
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

    size_t nblocks = (n + CRUSH_BLOCK_SIZE - 1) / CRUSH_BLOCK_SIZE;
    BlockRec *blocks = NULL;
    if (nblocks) {
        blocks = (BlockRec *)calloc(nblocks, sizeof(BlockRec));
        if (!blocks) return "out of memory compressing";
    }
    uint32_t *seen_crc = NULL;
    uint64_t *seen_len = NULL;
    uint32_t *seen_id = NULL;
    size_t seen_n = 0, seen_cap = 0;
    uint32_t content = 0xFFFFFFFFu;
    size_t id = 0;
    const char *err = NULL;

    for (size_t start = 0; start < n; start += CRUSH_BLOCK_SIZE, id++) {
        size_t end = start + CRUSH_BLOCK_SIZE < n ? start + CRUSH_BLOCK_SIZE : n;
        size_t raw_len = end - start;
        const unsigned char *raw = in + start;
        uint32_t bcrc = crush_crc32c(raw, raw_len);
        content = crush_crc_update(content, raw, raw_len);

        int64_t dup = -1;
        for (size_t i = 0; i < seen_n; i++)
            if (seen_crc[i] == bcrc && seen_len[i] == raw_len) {
                dup = (int64_t)seen_id[i];
                break;
            }

        CBuf payload;
        memset(&payload, 0, sizeof payload);
        payload.ok = true;
        uint8_t kind;
        uint64_t target = 0;
        if (dup >= 0) {
            kind = CRUSH_KIND_REF;
            target = (uint64_t)dup;
        } else {
            err = crush_compress_block(raw, raw_len, &kind, &payload);
            if (err) {
                free(payload.data);
                break;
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
            err = "out of memory compressing";
            break;
        }
        uint64_t off = out->len;
        if (!cbuf_put(out, rec.data, rec.len)) {
            free(rec.data);
            err = "out of memory compressing";
            break;
        }
        blocks[id].kind = kind;
        blocks[id].off = off;
        blocks[id].rec_len = rec.len;
        blocks[id].raw_len = raw_len;
        blocks[id].target = target;
        free(rec.data);
        if (dup < 0) {
            if (seen_n == seen_cap) {
                size_t cap = seen_cap ? seen_cap * 2 : 16;
                uint32_t *nc = (uint32_t *)realloc(seen_crc, cap * sizeof(uint32_t));
                if (!nc) {
                    err = "out of memory compressing";
                    break;
                }
                seen_crc = nc;
                uint64_t *nl = (uint64_t *)realloc(seen_len, cap * sizeof(uint64_t));
                if (!nl) {
                    err = "out of memory compressing";
                    break;
                }
                seen_len = nl;
                uint32_t *ni = (uint32_t *)realloc(seen_id, cap * sizeof(uint32_t));
                if (!ni) {
                    err = "out of memory compressing";
                    break;
                }
                seen_id = ni;
                seen_cap = cap;
            }
            seen_crc[seen_n] = bcrc;
            seen_len[seen_n] = raw_len;
            seen_id[seen_n] = (uint32_t)id;
            seen_n++;
        }
    }
    free(seen_crc);
    free(seen_len);
    free(seen_id);
    if (err) {
        free(blocks);
        return err;
    }

    CBuf idx;
    memset(&idx, 0, sizeof idx);
    idx.ok = true;
    cbuf_byte(&idx, 1);
    cbuf_varint(&idx, 1);
    cbuf_varint(&idx, name_len);
    cbuf_put(&idx, name, name_len);
    cbuf_varint(&idx, 0644);  // mode
    cbuf_varint(&idx, 0);     // mtime seconds (zigzag)
    cbuf_varint(&idx, 0);  // mtime nanoseconds
    cbuf_varint(&idx, n);
    cbuf_varint(&idx, nblocks);
    int64_t prev_id = 0;
    for (size_t i = 0; i < nblocks; i++) {
        cbuf_varint(&idx, zigzag_encode((int64_t)i - prev_id));
        prev_id = (int64_t)i;
    }
    cbuf_varint(&idx, nblocks);
    uint64_t prev_off = 0;
    for (size_t i = 0; i < nblocks; i++) {
        cbuf_varint(&idx, blocks[i].off - prev_off);
        cbuf_varint(&idx, blocks[i].rec_len);
        cbuf_varint(&idx, blocks[i].raw_len);
        cbuf_byte(&idx, blocks[i].kind);
        if (blocks[i].kind == CRUSH_KIND_REF) cbuf_varint(&idx, blocks[i].target);
        prev_off = blocks[i].off;
    }
    cbuf_varint(&idx, 0);  // directories
    cbuf_varint(&idx, 0);  // symlinks
    free(blocks);
    if (!idx.ok) {
        free(idx.data);
        return "out of memory compressing";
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
    cbuf_u64(out, n);
    cbuf_u32(out, content ^ 0xFFFFFFFFu);
    if (!out->ok) return "out of memory compressing";
    return NULL;
}

static const char *crush_extract(const unsigned char *buf, size_t n, CBuf *out) {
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
    uint64_t content_len = load_u64_le(t + 20);
    uint32_t content_crc = store_u32_le(t + 28);
    if (index_off < 12 || index_off > n - 32 || index_len > n - 32 - index_off)
        return "the index is outside the archive";
    const unsigned char *idx = buf + index_off;
    if (crush_crc32c(idx, index_len) != index_crc)
        return "the index checksum does not match";

    Cur c = {idx, index_len, 0, false};
    if (cur_u8(&c) != 1) return "unsupported index version";
    uint64_t nfiles = cur_varint(&c);
    if (c.bad) return "truncated index";
    if (nfiles == 0) return "the archive holds no files";
    if (nfiles > 1) return "the archive holds more than one file";

    uint64_t path_len = cur_varint(&c);
    if (c.bad || path_len > (uint64_t)(c.len - c.pos)) return "truncated index";
    c.pos += (size_t)path_len;
    (void)cur_varint(&c);  // mode
    (void)cur_varint(&c);  // mtime seconds
    (void)cur_varint(&c);  // mtime nanoseconds
    uint64_t file_size = cur_varint(&c);
    uint64_t nb = cur_varint(&c);
    if (c.bad) return "truncated index";
    if (nb > (1ull << 24)) return "truncated index";
    uint64_t *ids = NULL;
    if (nb) {
        ids = (uint64_t *)malloc((size_t)nb * sizeof(uint64_t));
        if (!ids) return "out of memory decompressing";
    }
    int64_t prev = 0;
    for (uint64_t i = 0; i < nb; i++) {
        uint64_t v = cur_varint(&c);
        if (c.bad) {
            free(ids);
            return "truncated index";
        }
        int64_t id = prev + zigzag_decode(v);
        if (id < 0) {
            free(ids);
            return "block id outside the index";
        }
        ids[i] = (uint64_t)id;
        prev = id;
    }
    uint64_t nblocks = cur_varint(&c);
    if (c.bad || nblocks > (1ull << 24)) {
        free(ids);
        return "truncated index";
    }
    BlockRec *blocks = NULL;
    if (nblocks) {
        blocks = (BlockRec *)calloc((size_t)nblocks, sizeof(BlockRec));
        if (!blocks) {
            free(ids);
            return "out of memory decompressing";
        }
    }
    uint64_t prev_off = 0;
    for (uint64_t i = 0; i < nblocks; i++) {
        uint64_t off = prev_off + cur_varint(&c);
        uint64_t rec_len = cur_varint(&c);
        uint64_t raw_len = cur_varint(&c);
        unsigned kind = cur_u8(&c);
        uint64_t target = 0;
        if (kind == CRUSH_KIND_REF) target = cur_varint(&c);
        if (c.bad) {
            free(ids);
            free(blocks);
            return "truncated index";
        }
        blocks[i].off = off;
        blocks[i].rec_len = rec_len;
        blocks[i].raw_len = raw_len;
        blocks[i].kind = (uint8_t)kind;
        blocks[i].target = target;
        prev_off = off;
    }
    uint64_t ndirs = cur_varint(&c);
    for (uint64_t i = 0; i < ndirs && !c.bad; i++) {
        uint64_t pl = cur_varint(&c);
        cur_skip(&c, pl);
        (void)cur_varint(&c);
        (void)cur_varint(&c);
        (void)cur_varint(&c);
    }
    uint64_t nlinks = cur_varint(&c);
    for (uint64_t i = 0; i < nlinks && !c.bad; i++) {
        uint64_t pl = cur_varint(&c);
        cur_skip(&c, pl);
        uint64_t tl = cur_varint(&c);
        cur_skip(&c, tl);
        (void)cur_varint(&c);
        (void)cur_varint(&c);
    }
    if (c.bad) {
        free(ids);
        free(blocks);
        return "truncated index";
    }

    out->ok = true;
    const char *err = NULL;
    for (uint64_t i = 0; i < nb && !err; i++) {
        uint64_t cur_id = ids[i];
        bool done = false;
        for (int hop = 0; hop < 8; hop++) {
            if (cur_id >= nblocks) {
                err = "block id outside the index";
                break;
            }
            BlockRec *b = &blocks[cur_id];
            if (b->off + b->rec_len > n - 32 || b->rec_len < 7) {
                err = "block record is outside the archive";
                break;
            }
            Cur rc = {buf + b->off, (size_t)b->rec_len, 0, false};
            unsigned rkind = cur_u8(&rc);
            uint64_t rraw = cur_varint(&rc);
            uint64_t renc = cur_varint(&rc);
            uint32_t rcrc = cur_u32(&rc);
            uint64_t target = 0;
            if (rkind == CRUSH_KIND_REF) target = cur_varint(&rc);
            if (rc.bad || renc > (uint64_t)(rc.len - rc.pos)) {
                err = "truncated block record";
                break;
            }
            if (rraw != b->raw_len || rkind != b->kind) {
                err = "the index disagrees with the block record";
                break;
            }
            if (rkind == CRUSH_KIND_REF) {
                cur_id = target;
                continue;
            }
            const unsigned char *payload = rc.p + rc.pos;
            CBuf raw;
            memset(&raw, 0, sizeof raw);
            raw.ok = true;
            if (rkind == CRUSH_KIND_STORED) {
                if (renc != rraw) {
                    err = "stored block length disagrees";
                    break;
                }
                if (!cbuf_put(&raw, payload, (size_t)renc)) err = "out of memory decompressing";
            } else if (rkind == CRUSH_KIND_LZ) {
                err = lz_decompress(payload, (size_t)renc, (size_t)rraw, &raw);
            } else if (rkind == CRUSH_KIND_BWT) {
                err = "BWT blocks are not supported yet";
            } else {
                err = "unknown block engine";
            }
            if (err) {
                free(raw.data);
                break;
            }
            if (raw.len != rraw) {
                free(raw.data);
                err = "block decoded to the wrong length";
                break;
            }
            if (crush_crc32c(raw.data, raw.len) != rcrc) {
                free(raw.data);
                err = "block checksum does not match";
                break;
            }
            if (raw.len && !cbuf_put(out, raw.data, raw.len)) {
                free(raw.data);
                err = "out of memory decompressing";
                break;
            }
            free(raw.data);
            done = true;
            break;
        }
        if (!err && !done) err = "reference chain runs too deep";
    }
    free(ids);
    free(blocks);
    if (err) {
        free(out->data);
        out->data = NULL;
        out->len = 0;
        return err;
    }
    if (out->len != file_size) return "file came out the wrong size";
    if (out->len != content_len) return "file came out the wrong size";
    if (crush_crc32c(out->data, out->len) != content_crc)
        return "content checksum does not match";
    return NULL;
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

static Value crush_decompress(Value blob) {
    if (!is_str(blob)) {
        tandem_throw(tandem_error_new("Type error: crush.decompress expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(tandem_str_from_value(blob));
    CBuf out;
    memset(&out, 0, sizeof out);
    const char *err = crush_extract((const unsigned char *)s->data, s->len, &out);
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
    default:
        tandem_throw(tandem_error_new("crush: unknown method"));
        return V_UNDEF;
    }
}
