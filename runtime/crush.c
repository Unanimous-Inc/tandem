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
#include <errno.h>
#include <fcntl.h>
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


// --------------------------------------------------------------- BWT engine
//
// Kind 3, matching the reference engine: a block is cut into pieces of at
// most 1 MiB; each piece is suffix-sorted (prefix doubling), transformed,
// move-to-front coded, its zero runs written as RUNA/RUNB in bijective base
// 2, and the symbols coded with a four-context rANS (context = the previous
// symbol's bucket). The piece header is the original length, the primary row
// and the symbol count, then the four frequency tables (258 symbols each,
// summing to 4096) and the rANS stream.

#define CRUSH_BWT_SCALE_BITS 12u
#define CRUSH_BWT_SCALE (1u << CRUSH_BWT_SCALE_BITS)
#define CRUSH_BWT_RANS_L (1u << 23)
#define CRUSH_BWT_SYMS 258
#define CRUSH_BWT_RUN_A 256
#define CRUSH_BWT_RUN_B 257
#define CRUSH_BWT_NCTX 4
#define CRUSH_BWT_PIECE (1u << 20)

typedef struct {
    uint16_t freq[CRUSH_BWT_NCTX][CRUSH_BWT_SYMS];
    uint16_t cum[CRUSH_BWT_NCTX][CRUSH_BWT_SYMS];
} BwtTables;

static int crush_bwt_ctx(unsigned s) {
    if (s == 0) return 0;
    if (s < 4) return 1;
    if (s < 16) return 2;
    return 3;
}

// Suffix array of data + a sentinel that sorts before every byte: indices
// 0..n, with n the sentinel suffix.
static bool crush_bwt_sa(const unsigned char *data, size_t n, uint32_t **sa_out) {
    size_t N = n + 1;
    uint32_t *s = (uint32_t *)malloc(N * sizeof(uint32_t));
    uint32_t *sa = (uint32_t *)malloc(N * sizeof(uint32_t));
    uint32_t *rank = (uint32_t *)malloc(N * sizeof(uint32_t));
    uint32_t *r = (uint32_t *)malloc(N * sizeof(uint32_t));
    uint32_t *tmp = (uint32_t *)malloc(N * sizeof(uint32_t));
    uint32_t *cnt = (uint32_t *)calloc(N + 2, sizeof(uint32_t));
    if (!s || !sa || !rank || !r || !tmp || !cnt) {
        free(s);
        free(sa);
        free(rank);
        free(r);
        free(tmp);
        free(cnt);
        return false;
    }
    uint32_t maxv = 0;
    for (size_t i = 0; i < n; i++) {
        s[i] = (uint32_t)data[i] + 1u;
        if (s[i] > maxv) maxv = s[i];
    }
    s[n] = 0;
    uint32_t cnt0[260];
    memset(cnt0, 0, sizeof cnt0);
    for (size_t i = 0; i < N; i++) cnt0[s[i]]++;
    uint32_t sum = 0;
    for (uint32_t v = 0; v <= maxv; v++) {
        uint32_t c = cnt0[v];
        cnt0[v] = sum;
        sum += c;
    }
    for (size_t i = 0; i < N; i++) sa[cnt0[s[i]]++] = (uint32_t)i;
    uint32_t classes = 1;
    rank[sa[0]] = 0;
    for (size_t i = 1; i < N; i++) {
        if (s[sa[i]] != s[sa[i - 1]]) classes++;
        rank[sa[i]] = classes - 1;
    }
    size_t k = 1;
    while (classes < N) {
        uint32_t maxk = classes + 1;
        memset(cnt, 0, maxk * sizeof(uint32_t));
        for (size_t j = 0; j < N; j++) {
            uint32_t i = sa[j];
            uint32_t key2 = i + k < N ? rank[i + k] + 1 : 0;
            cnt[key2]++;
        }
        for (uint32_t v = 1; v < maxk; v++) cnt[v] += cnt[v - 1];
        for (size_t j = N; j-- > 0;) {
            uint32_t i = sa[j];
            uint32_t key2 = i + k < N ? rank[i + k] + 1 : 0;
            tmp[--cnt[key2]] = i;
        }
        memset(cnt, 0, maxk * sizeof(uint32_t));
        for (size_t j = 0; j < N; j++) cnt[rank[tmp[j]]]++;
        for (uint32_t v = 1; v < maxk; v++) cnt[v] += cnt[v - 1];
        for (size_t j = N; j-- > 0;) {
            uint32_t i = tmp[j];
            sa[--cnt[rank[i]]] = i;
        }
        r[sa[0]] = 0;
        for (size_t j = 1; j < N; j++) {
            uint32_t a = sa[j], b = sa[j - 1];
            uint32_t ka = a + k < N ? rank[a + k] + 1 : 0;
            uint32_t kb = b + k < N ? rank[b + k] + 1 : 0;
            uint32_t diff = (rank[a] != rank[b] || ka != kb) ? 1u : 0u;
            r[a] = r[b] + diff;
        }
        classes = r[sa[N - 1]] + 1;
        uint32_t *sw = rank;
        rank = r;
        r = sw;
        k <<= 1;
        if (k >= N) break;
    }
    free(s);
    free(rank);
    free(r);
    free(tmp);
    free(cnt);
    *sa_out = sa;
    return true;
}

static bool crush_bwt_forward(const unsigned char *data, size_t n, unsigned char **out,
                              size_t *out_len, uint32_t *primary) {
    *out = NULL;
    *out_len = 0;
    *primary = 0;
    if (n == 0) return true;
    uint32_t *sa = NULL;
    if (!crush_bwt_sa(data, n, &sa)) return false;
    unsigned char *l = (unsigned char *)malloc(n + 1);
    if (!l) {
        free(sa);
        return false;
    }
    for (size_t i = 0; i < n + 1; i++) {
        uint32_t p = sa[i];
        if (p == 0) {
            *primary = (uint32_t)i;
            l[i] = 0;
        } else {
            l[i] = data[p - 1];
        }
    }
    free(sa);
    *out = l;
    *out_len = n + 1;
    return true;
}

static bool crush_bwt_inverse(const unsigned char *bwt, size_t len, uint32_t primary,
                              unsigned char *out, size_t out_len) {
    if (len == 0 || primary >= len || out_len + 1 != len) return false;
    uint32_t counts[256];
    uint32_t start[256];
    uint32_t seen[256];
    memset(counts, 0, sizeof counts);
    memset(seen, 0, sizeof seen);
    for (size_t i = 0; i < len; i++)
        if (i != primary) counts[bwt[i]]++;
    uint32_t sum = 1;
    for (int i = 0; i < 256; i++) {
        start[i] = sum;
        sum += counts[i];
    }
    uint32_t *lf = (uint32_t *)malloc(len * sizeof(uint32_t));
    if (!lf) return false;
    for (size_t i = 0; i < len; i++) {
        if (i == primary) {
            lf[i] = 0;
            continue;
        }
        uint32_t c = bwt[i];
        lf[i] = start[c] + seen[c]++;
    }
    uint32_t row = primary;
    for (size_t i = len; i-- > 0;) {
        if (row >= len) {
            free(lf);
            return false;
        }
        if (i < out_len) out[i] = bwt[row];
        row = lf[row];
    }
    free(lf);
    return row == primary;
}

static void crush_mtf_encode(const unsigned char *in, size_t n, unsigned char *out) {
    unsigned char tab[256];
    for (int i = 0; i < 256; i++) tab[i] = (unsigned char)i;
    for (size_t i = 0; i < n; i++) {
        unsigned char b = in[i];
        unsigned pos = 0;
        while (tab[pos] != b) pos++;
        out[i] = (unsigned char)pos;
        if (pos) {
            memmove(tab + 1, tab, pos);
            tab[0] = b;
        }
    }
}

static void crush_mtf_decode(const unsigned char *in, size_t n, unsigned char *out) {
    unsigned char tab[256];
    for (int i = 0; i < 256; i++) tab[i] = (unsigned char)i;
    for (size_t i = 0; i < n; i++) {
        unsigned pos = in[i];
        unsigned char v = tab[pos];
        out[i] = v;
        if (pos) {
            memmove(tab + 1, tab, pos);
            tab[0] = v;
        }
    }
}

static uint16_t *crush_rle_encode(const unsigned char *mtf, size_t n, size_t *out_n) {
    uint16_t *out = (uint16_t *)malloc((n * 2 + 4) * sizeof(uint16_t));
    if (!out) return NULL;
    size_t on = 0, i = 0;
    while (i < n) {
        if (mtf[i] == 0) {
            size_t run = 0;
            while (i < n && mtf[i] == 0) {
                run++;
                i++;
            }
            size_t v = run;
            while (v > 0) {
                if (v & 1u) {
                    out[on++] = CRUSH_BWT_RUN_A;
                    v = (v - 1) / 2;
                } else {
                    out[on++] = CRUSH_BWT_RUN_B;
                    v = (v - 2) / 2;
                }
            }
        } else {
            out[on++] = mtf[i++];
        }
    }
    *out_n = on;
    return out;
}

static bool crush_rle_decode(const uint16_t *syms, size_t nsyms, size_t want,
                             unsigned char *out) {
    size_t on = 0, i = 0;
    while (i < nsyms && on < want) {
        unsigned s = syms[i];
        if (s == CRUSH_BWT_RUN_A || s == CRUSH_BWT_RUN_B) {
            size_t run = 0, weight = 1;
            while (i < nsyms && (syms[i] == CRUSH_BWT_RUN_A || syms[i] == CRUSH_BWT_RUN_B)) {
                if (syms[i] == CRUSH_BWT_RUN_A) run += weight;
                else run += 2 * weight;
                weight *= 2;
                i++;
                if (run > want) return false;
            }
            if (run > want - on) return false;
            for (size_t k = 0; k < run; k++) out[on++] = 0;
        } else {
            if (s > 255) return false;
            out[on++] = (unsigned char)s;
            i++;
        }
    }
    return on == want;
}

static void crush_bwt_tables(const uint16_t *syms, size_t n, BwtTables *t) {
    static const uint32_t ZERO[CRUSH_BWT_SYMS] = {0};
    uint32_t counts[CRUSH_BWT_NCTX][CRUSH_BWT_SYMS];
    for (int c = 0; c < CRUSH_BWT_NCTX; c++) memcpy(counts[c], ZERO, sizeof ZERO);
    int ctx = 0;
    for (size_t i = 0; i < n; i++) {
        counts[ctx][syms[i]]++;
        ctx = crush_bwt_ctx(syms[i]);
    }
    memset(t, 0, sizeof *t);
    for (int c = 0; c < CRUSH_BWT_NCTX; c++) {
        uint32_t total = 0;
        for (int s = 0; s < CRUSH_BWT_SYMS; s++) total += counts[c][s];
        if (total == 0) {
            t->freq[c][0] = (uint16_t)CRUSH_BWT_SCALE;
            t->cum[c][0] = 0;
            continue;
        }
        int best = 0;
        for (int s = 1; s < CRUSH_BWT_SYMS; s++)
            if (counts[c][s] > counts[c][best]) best = s;
        for (int s = 0; s < CRUSH_BWT_SYMS; s++) {
            if (counts[c][s] > 0) {
                uint32_t f = (uint32_t)(((uint64_t)counts[c][s] * CRUSH_BWT_SCALE) / total);
                if (f < 1) f = 1;
                t->freq[c][s] = (uint16_t)f;
            }
        }
        uint32_t sum = 0;
        for (int s = 0; s < CRUSH_BWT_SYMS; s++) sum += t->freq[c][s];
        if (sum < CRUSH_BWT_SCALE) {
            t->freq[c][best] = (uint16_t)(t->freq[c][best] + (CRUSH_BWT_SCALE - sum));
        } else if (sum > CRUSH_BWT_SCALE) {
            uint32_t over = sum - CRUSH_BWT_SCALE;
            while (over > 0) {
                int bi = -1;
                for (int s = 0; s < CRUSH_BWT_SYMS; s++)
                    if (t->freq[c][s] > 1 && (bi < 0 || t->freq[c][s] > t->freq[c][bi])) bi = s;
                if (bi < 0) break;
                uint32_t d = (uint32_t)t->freq[c][bi] - 1;
                if (d > over) d = over;
                t->freq[c][bi] = (uint16_t)(t->freq[c][bi] - d);
                over -= d;
            }
        }
        uint32_t acc = 0;
        for (int s = 0; s < CRUSH_BWT_SYMS; s++) {
            t->cum[c][s] = (uint16_t)acc;
            acc += t->freq[c][s];
        }
    }
}

static bool crush_bwt_rans_encode(const uint16_t *syms, size_t n, const BwtTables *t, CBuf *out) {
    unsigned char *ctxs = (unsigned char *)malloc(n ? n : 1);
    if (!ctxs) return false;
    int ctx = 0;
    for (size_t i = 0; i < n; i++) {
        ctxs[i] = (unsigned char)ctx;
        ctx = crush_bwt_ctx(syms[i]);
    }
    uint32_t state = CRUSH_BWT_RANS_L;
    CBuf rev;
    memset(&rev, 0, sizeof rev);
    rev.ok = true;
    for (size_t i = n; i-- > 0;) {
        unsigned s = syms[i];
        int c = ctxs[i];
        uint32_t f = t->freq[c][s];
        uint32_t start = t->cum[c][s];
        uint32_t x_max = ((CRUSH_BWT_RANS_L >> CRUSH_BWT_SCALE_BITS) << 8) * f;
        while (state >= x_max) {
            cbuf_byte(&rev, state & 0xFFu);
            state >>= 8;
        }
        state = ((state / f) << CRUSH_BWT_SCALE_BITS) + (state % f) + start;
    }
    for (int k = 0; k < 4; k++) cbuf_byte(&rev, (state >> (8 * k)) & 0xFFu);
    free(ctxs);
    if (!rev.ok) {
        free(rev.data);
        return false;
    }
    out->ok = true;
    for (size_t i = rev.len; i-- > 0;) cbuf_byte(out, rev.data[i]);
    free(rev.data);
    return out->ok;
}

static bool crush_bwt_rans_decode(const unsigned char *src, size_t len, size_t nsyms,
                                  const BwtTables *t, uint16_t *out, size_t *consumed) {
    if (len < 4) return false;
    uint32_t state = ((uint32_t)src[0] << 24) | ((uint32_t)src[1] << 16) |
                     ((uint32_t)src[2] << 8) | (uint32_t)src[3];
    size_t pos = 4;
    uint16_t *lut = (uint16_t *)calloc(CRUSH_BWT_NCTX * CRUSH_BWT_SCALE, sizeof(uint16_t));
    if (!lut) return false;
    for (int c = 0; c < CRUSH_BWT_NCTX; c++) {
        for (int s = 0; s < CRUSH_BWT_SYMS; s++) {
            uint32_t f = t->freq[c][s];
            uint32_t start = t->cum[c][s];
            for (uint32_t k = 0; k < f && start + k < CRUSH_BWT_SCALE; k++)
                lut[c * CRUSH_BWT_SCALE + start + k] = (uint16_t)s;
        }
    }
    int ctx = 0;
    for (size_t i = 0; i < nsyms; i++) {
        uint32_t slot = state & (CRUSH_BWT_SCALE - 1);
        unsigned s = lut[ctx * CRUSH_BWT_SCALE + slot];
        uint32_t f = t->freq[ctx][s];
        uint32_t start = t->cum[ctx][s];
        if (f == 0) {
            free(lut);
            return false;
        }
        state = f * (state >> CRUSH_BWT_SCALE_BITS) + slot - start;
        while (state < CRUSH_BWT_RANS_L && pos < len) {
            state = (state << 8) | src[pos++];
        }
        out[i] = (uint16_t)s;
        ctx = crush_bwt_ctx(s);
    }
    free(lut);
    *consumed = pos;
    return true;
}

static bool crush_bwt_compress(const unsigned char *data, size_t n, CBuf *out) {
    size_t pos = 0;
    while (pos < n) {
        size_t take = n - pos < CRUSH_BWT_PIECE ? n - pos : CRUSH_BWT_PIECE;
        unsigned char *l = NULL;
        size_t llen = 0;
        uint32_t primary = 0;
        if (!crush_bwt_forward(data + pos, take, &l, &llen, &primary)) return false;
        unsigned char *mtf = (unsigned char *)malloc(llen);
        if (!mtf) {
            free(l);
            return false;
        }
        crush_mtf_encode(l, llen, mtf);
        free(l);
        size_t nsyms = 0;
        uint16_t *syms = crush_rle_encode(mtf, llen, &nsyms);
        free(mtf);
        if (!syms) return false;
        BwtTables *t = (BwtTables *)malloc(sizeof *t);
        if (!t) {
            free(syms);
            return false;
        }
        crush_bwt_tables(syms, nsyms, t);
        cbuf_u32(out, (uint32_t)take);
        cbuf_u32(out, primary);
        cbuf_u32(out, (uint32_t)nsyms);
        for (int c = 0; c < CRUSH_BWT_NCTX; c++)
            for (int s = 0; s < CRUSH_BWT_SYMS; s++) {
                uint16_t f = t->freq[c][s];
                unsigned char b[2] = {(unsigned char)f, (unsigned char)(f >> 8)};
                cbuf_put(out, b, 2);
            }
        bool ok = crush_bwt_rans_encode(syms, nsyms, t, out);
        free(t);
        free(syms);
        if (!ok || !out->ok) return false;
        pos += take;
    }
    return out->ok;
}

static const char *crush_bwt_decompress(const unsigned char *src, size_t len, size_t raw_len,
                                        unsigned char *out) {
    size_t pos = 0, on = 0;
    while (on < raw_len) {
        if (pos + 12 > len) return "truncated BWT block";
        uint32_t piece_len = (uint32_t)src[pos] | ((uint32_t)src[pos + 1] << 8) |
                             ((uint32_t)src[pos + 2] << 16) | ((uint32_t)src[pos + 3] << 24);
        uint32_t primary = (uint32_t)src[pos + 4] | ((uint32_t)src[pos + 5] << 8) |
                           ((uint32_t)src[pos + 6] << 16) | ((uint32_t)src[pos + 7] << 24);
        uint32_t nsyms = (uint32_t)src[pos + 8] | ((uint32_t)src[pos + 9] << 8) |
                         ((uint32_t)src[pos + 10] << 16) | ((uint32_t)src[pos + 11] << 24);
        pos += 12;
        if (piece_len == 0 || piece_len > CRUSH_BWT_PIECE || on + piece_len > raw_len)
            return "bad BWT piece length";
        if (nsyms == 0 || nsyms > piece_len * 2 + 64) return "bad BWT symbol count";
        if (pos + (size_t)CRUSH_BWT_NCTX * CRUSH_BWT_SYMS * 2 > len)
            return "truncated BWT frequency table";
        BwtTables *t = (BwtTables *)malloc(sizeof *t);
        if (!t) return "out of memory decompressing";
        memset(t, 0, sizeof *t);
        for (int c = 0; c < CRUSH_BWT_NCTX; c++) {
            uint32_t acc = 0;
            for (int s = 0; s < CRUSH_BWT_SYMS; s++) {
                uint32_t f = (uint32_t)src[pos] | ((uint32_t)src[pos + 1] << 8);
                pos += 2;
                t->freq[c][s] = (uint16_t)f;
                t->cum[c][s] = (uint16_t)acc;
                acc += f;
            }
            if (acc != CRUSH_BWT_SCALE) {
                free(t);
                return "BWT frequency table does not add up";
            }
        }
        uint16_t *syms = (uint16_t *)malloc((size_t)nsyms * sizeof(uint16_t));
        if (!syms) {
            free(t);
            return "out of memory decompressing";
        }
        size_t consumed = 0;
        bool ok = crush_bwt_rans_decode(src + pos, len - pos, nsyms, t, syms, &consumed);
        free(t);
        if (!ok) {
            free(syms);
            return "corrupt BWT rANS stream";
        }
        pos += consumed;
        unsigned char *mtf = (unsigned char *)malloc((size_t)piece_len + 1);
        if (!mtf) {
            free(syms);
            return "out of memory decompressing";
        }
        bool rle_ok = crush_rle_decode(syms, nsyms, (size_t)piece_len + 1, mtf);
        free(syms);
        if (!rle_ok) {
            free(mtf);
            return "zero-run decode did not fill the piece";
        }
        unsigned char *bwt = (unsigned char *)malloc((size_t)piece_len + 1);
        if (!bwt) {
            free(mtf);
            return "out of memory decompressing";
        }
        crush_mtf_decode(mtf, (size_t)piece_len + 1, bwt);
        free(mtf);
        bool inv_ok = crush_bwt_inverse(bwt, (size_t)piece_len + 1, primary, out + on, piece_len);
        free(bwt);
        if (!inv_ok) return "BWT inverse failed";
        on += piece_len;
    }
    if (pos != len) return "trailing bytes in the BWT block";
    return NULL;
}

// ------------------------------------------------------------- block coding

// A BWT attempt costs tens of milliseconds per block and only pays off on
// text-like data. Multiplying data like tar blocks and binaries would pay
// that cost for a fraction of a percent, so a quick printable sample gates
// the attempt; the LZ engine still runs on every block.
static bool crush_bwt_worthwhile(const unsigned char *raw, size_t n) {
    size_t step = n > 4096 ? n / 4096 : 1;
    size_t total = 0, printable = 0;
    for (size_t i = 0; i < n; i += step) {
        unsigned c = raw[i];
        total++;
        if ((c >= 32 && c <= 126) || c == '\t' || c == '\n' || c == '\r') printable++;
    }
    return printable * 100 >= total * 95;
}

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
    uint8_t best_kind = coded.len < n ? CRUSH_KIND_LZ : CRUSH_KIND_STORED;
    size_t best_len = coded.len < n ? coded.len : n;
    CBuf bwt;
    memset(&bwt, 0, sizeof bwt);
    if (n >= 4096 && crush_bwt_worthwhile(raw, n)) {
        bwt.ok = true;
        if (!crush_bwt_compress(raw, n, &bwt)) {
            free(bwt.data);
            bwt.data = NULL;
            bwt.len = 0;
        }
        if (bwt.len > 0 && bwt.len < best_len) {
            best_kind = CRUSH_KIND_BWT;
            best_len = bwt.len;
        }
    }
    if (best_kind == CRUSH_KIND_LZ) {
        *kind_out = CRUSH_KIND_LZ;
        *payload = coded;
        free(bwt.data);
        return NULL;
    }
    if (best_kind == CRUSH_KIND_BWT) {
        *kind_out = CRUSH_KIND_BWT;
        *payload = bwt;
        free(coded.data);
        return NULL;
    }
    free(coded.data);
    free(bwt.data);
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

static bool crush_fwrite_all(FILE *f, const void *p, size_t n) {
    return n == 0 || fwrite(p, 1, n, f) == n;
}

// The streaming writer: read one 256 KiB block at a time, emit its record
// immediately, and keep only per-block metadata (40 bytes per block) until
// the index is written. The whole file is never held in memory.
static const char *crush_build_file(const char *in_path, const char *out_path,
                                    const unsigned char *name, size_t name_len,
                                    uint64_t *written) {
    crush_crc_init();
    FILE *in = fopen(in_path, "rb");
    if (!in) return "cannot open the input file";
    FILE *out = fopen(out_path, "wb");
    if (!out) {
        fclose(in);
        return "cannot open the output file";
    }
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
    const char *err = NULL;
    CBuf idx;
    memset(&idx, 0, sizeof idx);
    idx.ok = true;
    CBuf rec;
    memset(&rec, 0, sizeof rec);
    rec.ok = true;
    BuildState st;
    memset(&st, 0, sizeof st);
    st.content = 0xFFFFFFFFu;
    unsigned char *buf = (unsigned char *)malloc(CRUSH_BLOCK_SIZE);
    if (!buf) err = "out of memory compressing";
    if (!err && !crush_fwrite_all(out, hdr, sizeof hdr)) err = "cannot write the output file";
    uint64_t out_off = sizeof hdr;
    while (!err) {
        size_t nread = fread(buf, 1, CRUSH_BLOCK_SIZE, in);
        if (nread == 0) break;
        err = crush_write_block(&st, &rec, buf, nread);
        if (err) break;
        BlockRec *b = &st.blocks[st.nblocks - 1];
        b->off = out_off;
        if (!rec.ok || !crush_fwrite_all(out, rec.data, rec.len)) {
            err = "cannot write the output file";
            break;
        }
        out_off += rec.len;
        rec.len = 0;
    }
    if (!err && ferror(in)) err = "cannot read the input file";
    if (!err) {
        cbuf_byte(&idx, 1);
        cbuf_varint(&idx, 1);
        cbuf_varint(&idx, name_len);
        cbuf_put(&idx, name, name_len);
        cbuf_varint(&idx, 0644);
        cbuf_varint(&idx, 0);
        cbuf_varint(&idx, 0);
        cbuf_varint(&idx, st.content_len);
        cbuf_varint(&idx, st.nblocks);
        int64_t prev_id = 0;
        for (size_t i = 0; i < st.nblocks; i++) {
            int64_t id = (int64_t)i;
            cbuf_varint(&idx, zigzag_encode(id - prev_id));
            prev_id = id;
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
        cbuf_varint(&idx, 0);
        cbuf_varint(&idx, 0);
        if (!idx.ok) err = "out of memory compressing";
    }
    if (!err) {
        uint64_t index_off = out_off;
        CBuf tail;
        memset(&tail, 0, sizeof tail);
        tail.ok = true;
        static const unsigned char tmagic[4] = {'C', 'R', 'Z', 'E'};
        cbuf_put(&tail, tmagic, 4);
        cbuf_u64(&tail, index_off);
        cbuf_u32(&tail, (uint32_t)idx.len);
        cbuf_u32(&tail, crush_crc32c(idx.data, idx.len));
        cbuf_u64(&tail, st.content_len);
        cbuf_u32(&tail, st.content ^ 0xFFFFFFFFu);
        if (!tail.ok || !crush_fwrite_all(out, idx.data, idx.len) ||
            !crush_fwrite_all(out, tail.data, tail.len))
            err = "cannot write the output file";
        free(tail.data);
        *written = index_off + idx.len + 32;
    }
    free(buf);
    free(rec.data);
    free(idx.data);
    free(st.blocks);
    free(st.seen);
    fclose(in);
    if (fclose(out) != 0 && !err) err = "cannot write the output file";
    if (err) unlink(out_path);
    return err;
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

// Parses the index bytes of an already-located index; shared by the in-memory
// and the file-backed openers.
static const char *crush_parse_index(CrushArchive *a, const unsigned char *idx, size_t index_len) {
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

    return crush_parse_index(a, idx, index_len);
}

// Opens an archive held in a file, reading only the header, the trailer and the
// index; block records are read one at a time as they are decoded.
static const char *crush_archive_open_file(FILE *fp, CrushArchive *a) {
    memset(a, 0, sizeof *a);
    crush_crc_init();
    static const unsigned char magic[6] = {'C', 'R', 'U', 'S', 'H', 1};
    if (fseek(fp, 0, SEEK_END) != 0) return "cannot read the archive";
    long end = ftell(fp);
    if (end < 0) return "cannot read the archive";
    uint64_t n = (uint64_t)end;
    a->archive_len = (size_t)n;
    if (n < 12 + 32) return "not a crush archive";
    unsigned char hdr[12];
    if (fseek(fp, 0, SEEK_SET) != 0 || fread(hdr, 1, sizeof hdr, fp) != sizeof hdr)
        return "cannot read the archive";
    if (memcmp(hdr, magic, 6) != 0) return "not a crush archive";
    if (crush_crc32c(hdr, 8) != store_u32_le(hdr + 8))
        return "header checksum does not match";
    unsigned char t[32];
    if (fseek(fp, (long)(n - 32), SEEK_SET) != 0 || fread(t, 1, sizeof t, fp) != sizeof t)
        return "cannot read the archive";
    if (memcmp(t, "CRZE", 4) != 0) return "not a crush archive";
    uint64_t index_off = load_u64_le(t + 4);
    uint32_t index_len = store_u32_le(t + 12);
    uint32_t index_crc = store_u32_le(t + 16);
    a->content_len = load_u64_le(t + 20);
    a->content_crc = store_u32_le(t + 28);
    if (index_off < 12 || index_off > n - 32 || index_len > n - 32 - index_off)
        return "the index is outside the archive";
    unsigned char *idx = (unsigned char *)malloc(index_len ? index_len : 1);
    if (!idx) return "out of memory decompressing";
    if (fseek(fp, (long)index_off, SEEK_SET) != 0 || fread(idx, 1, index_len, fp) != index_len) {
        free(idx);
        return "cannot read the archive";
    }
    if (crush_crc32c(idx, index_len) != index_crc) {
        free(idx);
        return "the index checksum does not match";
    }
    const char *err = crush_parse_index(a, idx, index_len);
    free(idx);
    return err;
}

// Where the bytes of an archive come from: a string in memory or a file read
// one block record at a time.
typedef struct {
    const unsigned char *buf;
    size_t n;
    FILE *fp;
} CrushSrc;

// One block, references resolved: the record's checksum of the original bytes
// is checked here so a caller never receives bytes an archive disagrees with.
static const char *crush_decode_block_src(const CrushSrc *src, const CrushArchive *a,
                                          uint64_t id, CBuf *out) {
    unsigned char *rec = NULL;
    for (int hop = 0; hop < 8; hop++) {
        if (id >= a->nblocks) {
            free(rec);
            return "block id outside the index";
        }
        const BlockRec *b = &a->blocks[id];
        free(rec);
        rec = NULL;
        const unsigned char *rp;
        size_t rlen;
        if (src->fp) {
            if (b->rec_len < 7 || b->rec_len > (1ull << 26)) return "block record is outside the archive";
            if (b->off > a->archive_len - 32 || b->rec_len > a->archive_len - 32 - b->off)
                return "block record is outside the archive";
            rec = (unsigned char *)malloc((size_t)b->rec_len);
            if (!rec) return "out of memory decompressing";
            if (fseek(src->fp, (long)b->off, SEEK_SET) != 0 ||
                fread(rec, 1, (size_t)b->rec_len, src->fp) != (size_t)b->rec_len) {
                free(rec);
                return "cannot read the archive";
            }
            rp = rec;
            rlen = (size_t)b->rec_len;
        } else {
            if (b->off > src->n - 32 || b->rec_len > src->n - 32 - b->off || b->rec_len < 7)
                return "block record is outside the archive";
            rp = src->buf + b->off;
            rlen = (size_t)b->rec_len;
        }
        Cur rc = {rp, rlen, 0, false};
        unsigned rkind = cur_u8(&rc);
        uint64_t rraw = cur_varint(&rc);
        uint64_t renc = cur_varint(&rc);
        uint32_t rcrc = cur_u32(&rc);
        uint64_t target = 0;
        if (rkind == CRUSH_KIND_REF) target = cur_varint(&rc);
        if (rc.bad || renc > (uint64_t)(rc.len - rc.pos)) {
            free(rec);
            return "truncated block record";
        }
        if (rraw != b->raw_len || rkind != b->kind) {
            free(rec);
            return "the index disagrees with the block record";
        }
        if (rkind == CRUSH_KIND_REF) {
            free(rec);
            rec = NULL;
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
            if (rraw > (1ull << 24)) {
                err = "BWT block is too large";
            } else {
                unsigned char *tmp = (unsigned char *)malloc((size_t)rraw ? (size_t)rraw : 1);
                if (!tmp) {
                    err = "out of memory decompressing";
                } else {
                    err = crush_bwt_decompress(payload, (size_t)renc, (size_t)rraw, tmp);
                    if (!err && !cbuf_put(&raw, tmp, (size_t)rraw))
                        err = "out of memory decompressing";
                    free(tmp);
                }
            }
        } else {
            err = "unknown block engine";
        }
        free(rec);
        rec = NULL;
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
    free(rec);
    return "reference chain runs too deep";
}

static const char *crush_decode_block(const unsigned char *buf, size_t n, const CrushArchive *a,
                                      uint64_t id, CBuf *out) {
    CrushSrc src;
    src.buf = buf;
    src.n = n;
    src.fp = NULL;
    return crush_decode_block_src(&src, a, id, out);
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

// ---- extracting to a directory

// A stored name never escapes the output directory: relative, no empty
// component, no "." or "..".
static bool crush_safe_path(const char *p) {
    if (!p || !p[0] || p[0] == '/') return false;
    const char *s = p;
    for (;;) {
        const char *slash = strchr(s, '/');
        size_t n = slash ? (size_t)(slash - s) : strlen(s);
        if (n == 0) return false;
        if (n == 1 && s[0] == '.') return false;
        if (n == 2 && s[0] == '.' && s[1] == '.') return false;
        if (!slash) break;
        s = slash + 1;
    }
    return true;
}

static const char *crush_mkdir_p(const char *path) {
    char buf[4096];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof buf) return "path is too long";
    memcpy(buf, path, len + 1);
    for (size_t i = 1; i < len; i++) {
        if (buf[i] != '/') continue;
        buf[i] = 0;
        if (mkdir(buf, 0755) != 0 && errno != EEXIST) return "cannot create a directory";
        buf[i] = '/';
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST) return "cannot create a directory";
    return NULL;
}

static bool crush_write_fd(int fd, const unsigned char *data, size_t n) {
    size_t off = 0;
    while (off < n) {
        ssize_t w = write(fd, data + off, n - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        off += (size_t)w;
    }
    return true;
}

static const char *crush_extract_to_impl(const unsigned char *buf, size_t n, FILE *fp,
                                         const char *dir, size_t *files_out) {
    CrushArchive a;
    CrushSrc src;
    src.buf = buf;
    src.n = n;
    src.fp = fp;
    const char *err = fp ? crush_archive_open_file(fp, &a) : crush_archive_open(buf, n, &a);
    if (err) {
        crush_archive_free(&a);
        return err;
    }
    typedef struct {
        char *tmp;
        char *dest;
    } PendingFile;
    PendingFile *pend = NULL;
    if ((err = crush_mkdir_p(dir))) goto done;
    if (a.nfiles) {
        pend = (PendingFile *)calloc(a.nfiles, sizeof(PendingFile));
        if (!pend) {
            err = "out of memory decompressing";
            goto done;
        }
    }
    uint32_t content = 0xFFFFFFFFu;
    uint64_t total = 0;
    size_t written = 0;
    for (size_t i = 0; i < a.nfiles && !err; i++) {
        ArcFile *f = &a.files[i];
        if (!crush_safe_path(f->path)) {
            err = "the archive has an unsafe file path";
            break;
        }
        char dest[4096];
        if (snprintf(dest, sizeof dest, "%s/%s", dir, f->path) >= (int)sizeof dest) {
            err = "path is too long";
            break;
        }
        char parent[4096];
        memcpy(parent, dest, strlen(dest) + 1);
        char *slash = strrchr(parent, '/');
        if (slash) {
            *slash = 0;
            if ((err = crush_mkdir_p(parent))) break;
        }
        char tmp[4200];
        if (snprintf(tmp, sizeof tmp, "%s.crush-part.%ld", dest, (long)getpid()) >= (int)sizeof tmp) {
            err = "path is too long";
            break;
        }
        unlink(tmp);
        int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) {
            err = "cannot create an output file";
            break;
        }
        uint64_t got = 0;
        for (size_t j = 0; j < f->nids && !err; j++) {
            CBuf block;
            memset(&block, 0, sizeof block);
            block.ok = true;
            err = crush_decode_block_src(&src, &a, f->ids[j], &block);
            if (!err && !crush_write_fd(fd, block.data, block.len))
                err = "cannot write an output file";
            if (!err) {
                content = crush_crc_update(content, block.data, block.len);
                total += block.len;
                got += block.len;
            }
            free(block.data);
        }
        if (close(fd) != 0 && !err) err = "cannot write an output file";
        if (!err && got != f->size) err = "file came out the wrong size";
        if (err) {
            unlink(tmp);
            break;
        }
        chmod(tmp, (mode_t)(f->mode & 0777));
        pend[written].tmp = crush_strdup_n(tmp, strlen(tmp));
        pend[written].dest = crush_strdup_n(dest, strlen(dest));
        if (!pend[written].tmp || !pend[written].dest) {
            err = "out of memory decompressing";
            break;
        }
        written++;
    }
    if (!err && (total != a.content_len || (content ^ 0xFFFFFFFFu) != a.content_crc))
        err = "content checksum does not match";
    if (!err) {
        // Every file is whole, so the temporary names can become the real ones.
        for (size_t i = 0; i < written; i++) {
            if (rename(pend[i].tmp, pend[i].dest) != 0) {
                err = "cannot rename an output file into place";
                break;
            }
        }
    }
    if (err) {
        // Still inside the temp names: the extract refuses and leaves no file.
        for (size_t i = 0; i < written; i++) {
            if (pend[i].tmp) unlink(pend[i].tmp);
        }
    }
    if (!err) {
        for (size_t i = 0; i < written; i++) free(pend[i].tmp);
        for (size_t i = 0; i < written; i++) free(pend[i].dest);
        free(pend);
        pend = NULL;
        for (size_t i = 0; i < a.ndirs && !err; i++) {
            if (!crush_safe_path(a.dirs[i].path)) {
                err = "the archive has an unsafe directory path";
                break;
            }
            char dest[4096];
            if (snprintf(dest, sizeof dest, "%s/%s", dir, a.dirs[i].path) >= (int)sizeof dest) {
                err = "path is too long";
                break;
            }
            err = crush_mkdir_p(dest);
        }
        for (size_t i = 0; i < a.nlinks && !err; i++) {
            ArcLink *l = &a.links[i];
            if (!crush_safe_path(l->path)) {
                err = "the archive has an unsafe link path";
                break;
            }
            char dest[4096];
            if (snprintf(dest, sizeof dest, "%s/%s", dir, l->path) >= (int)sizeof dest) {
                err = "path is too long";
                break;
            }
            char parent[4096];
            memcpy(parent, dest, strlen(dest) + 1);
            char *slash = strrchr(parent, '/');
            if (slash) {
                *slash = 0;
                if ((err = crush_mkdir_p(parent))) break;
            }
            if (symlink(l->target, dest) != 0) {
                err = "cannot create a symbolic link";
                break;
            }
        }
        if (!err && files_out) *files_out = written;
    }
    if (pend) {
        for (size_t i = 0; i < written; i++) {
            free(pend[i].tmp);
            free(pend[i].dest);
        }
        free(pend);
    }
done:
    crush_archive_free(&a);
    return err;
}

static Value crush_extract_to(Value blob, Value dirv) {
    if (!is_str(blob)) {
        tandem_throw(tandem_error_new("Type error: crush.extractTo expects an archive string"));
        return V_UNDEF;
    }
    if (!is_str(dirv)) {
        tandem_throw(tandem_error_new("Type error: crush.extractTo expects a directory path"));
        return V_UNDEF;
    }
    Str *s = str_view(tandem_str_from_value(blob));
    Str *ds = str_view(tandem_str_from_value(dirv));
    char *dir = crush_strdup_n(ds->data, ds->len);
    if (!dir) {
        tandem_throw(tandem_error_new("crush.extractTo: out of memory"));
        return V_UNDEF;
    }
    size_t files = 0;
    const char *err = crush_extract_to_impl((const unsigned char *)s->data, s->len, NULL, dir, &files);
    free(dir);
    if (err) {
        char msg[220];
        snprintf(msg, sizeof msg, "crush.extractTo: %s", err);
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    return from_double((double)files);
}

static Value crush_extract_files(Value pathv, Value dirv) {
    if (!is_str(pathv)) {
        tandem_throw(tandem_error_new("Type error: crush.extractFiles expects an archive path"));
        return V_UNDEF;
    }
    if (!is_str(dirv)) {
        tandem_throw(tandem_error_new("Type error: crush.extractFiles expects a directory path"));
        return V_UNDEF;
    }
    Str *ps = str_view(tandem_str_from_value(pathv));
    Str *ds = str_view(tandem_str_from_value(dirv));
    char *path = crush_strdup_n(ps->data, ps->len);
    char *dir = crush_strdup_n(ds->data, ds->len);
    if (!path || !dir) {
        free(path);
        free(dir);
        tandem_throw(tandem_error_new("crush.extractFiles: out of memory"));
        return V_UNDEF;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        free(path);
        free(dir);
        tandem_throw(tandem_error_new("crush.extractFiles: cannot open the archive file"));
        return V_UNDEF;
    }
    size_t files = 0;
    const char *err = crush_extract_to_impl(NULL, 0, fp, dir, &files);
    fclose(fp);
    free(path);
    free(dir);
    if (err) {
        char msg[220];
        snprintf(msg, sizeof msg, "crush.extractFiles: %s", err);
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    return from_double((double)files);
}

// Random access: decode only the blocks that cover [offset, offset + length)
// of the archive's single file, straight from the file. The index says where
// each block record lives and how many original bytes it holds, so walking
// the file's block list gives the byte range of every block without decoding
// anything outside the request. Each decoded block's CRC-32C is checked; the
// whole-content checksum is not, because the blocks that would feed it are
// not read.
static Value crush_read_range(Value pathv, Value offv, Value lenv) {
    if (!is_str(pathv)) {
        tandem_throw(tandem_error_new("Type error: crush.readRange expects an archive path"));
        return V_UNDEF;
    }
    if (!is_num(offv) || !is_num(lenv)) {
        tandem_throw(tandem_error_new("Type error: crush.readRange expects a byte offset and length"));
        return V_UNDEF;
    }
    double doff = to_double(offv);
    double dlen = to_double(lenv);
    if (!(doff >= 0) || !(dlen >= 0) || doff > 9007199254740991.0 || dlen > 9007199254740991.0) {
        tandem_throw(tandem_error_new("crush.readRange: offset and length must be non-negative integers"));
        return V_UNDEF;
    }
    uint64_t offset = (uint64_t)doff;
    uint64_t length = (uint64_t)dlen;
    Str *ps = str_view(tandem_str_from_value(pathv));
    char *path = crush_strdup_n(ps->data, ps->len);
    if (!path) {
        tandem_throw(tandem_error_new("crush.readRange: out of memory"));
        return V_UNDEF;
    }
    FILE *fp = fopen(path, "rb");
    free(path);
    if (!fp) {
        tandem_throw(tandem_error_new("crush.readRange: cannot open the archive file"));
        return V_UNDEF;
    }
    CrushArchive a;
    const char *err = crush_archive_open_file(fp, &a);
    if (!err && a.nfiles != 1) {
        err = a.nfiles == 0 ? "the archive holds no file" : "a multi-file archive needs extractFiles";
    }
    uint64_t end_byte = 0;
    if (!err) {
        const ArcFile *f = &a.files[0];
        if (offset > f->size) {
            err = "the offset is past the end of the file";
        } else {
            if (length > f->size - offset) length = f->size - offset;
            end_byte = offset + length;
        }
    }
    CBuf out;
    memset(&out, 0, sizeof out);
    out.ok = true;
    if (!err && length) {
        CrushSrc src;
        src.buf = NULL;
        src.n = 0;
        src.fp = fp;
        const ArcFile *f = &a.files[0];
        uint64_t pos = 0;
        for (size_t j = 0; j < f->nids && !err; j++) {
            if (f->ids[j] >= a.nblocks) {
                err = "block id outside the index";
                break;
            }
            const BlockRec *b = &a.blocks[f->ids[j]];
            uint64_t start = pos;
            uint64_t end = start + b->raw_len;
            pos = end;
            if (end <= offset) continue;
            if (start >= end_byte) break;
            CBuf block;
            memset(&block, 0, sizeof block);
            block.ok = true;
            err = crush_decode_block_src(&src, &a, f->ids[j], &block);
            if (!err) {
                uint64_t from = offset > start ? offset - start : 0;
                uint64_t to = end_byte < end ? end_byte - start : b->raw_len;
                if (to < from || !cbuf_put(&out, block.data + from, (size_t)(to - from)))
                    err = "out of memory decompressing";
            }
            free(block.data);
        }
        if (!err && out.len != length) err = "the file's blocks do not cover the range";
    }
    crush_archive_free(&a);
    fclose(fp);
    if (err) {
        free(out.data);
        char msg[220];
        snprintf(msg, sizeof msg, "crush.readRange: %s", err);
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    Value r = tandem_str_new(out.len ? (const char *)out.data : "", out.len);
    free(out.data);
    return r;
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

static Value crush_compress_file(Value inpv, Value outpv, Value namev) {
    if (!is_str(inpv) || !is_str(outpv)) {
        tandem_throw(tandem_error_new("Type error: crush.compressFile expects two paths"));
        return V_UNDEF;
    }
    Str *is = str_view(tandem_str_from_value(inpv));
    Str *os = str_view(tandem_str_from_value(outpv));
    char *in_path = crush_strdup_n(is->data, is->len);
    char *out_path = crush_strdup_n(os->data, os->len);
    if (!in_path || !out_path) {
        free(in_path);
        free(out_path);
        tandem_throw(tandem_error_new("crush.compressFile: out of memory"));
        return V_UNDEF;
    }
    const char *base = strrchr(in_path, '/');
    base = base ? base + 1 : in_path;
    const unsigned char *name = (const unsigned char *)base;
    size_t name_len = strlen(base);
    if (is_str(namev)) {
        Str *ns = str_view(tandem_str_from_value(namev));
        name = (const unsigned char *)ns->data;
        name_len = ns->len;
    }
    uint64_t written = 0;
    const char *err = crush_build_file(in_path, out_path, name, name_len, &written);
    free(in_path);
    free(out_path);
    if (err) {
        char msg[220];
        snprintf(msg, sizeof msg, "crush.compressFile: %s", err);
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    return from_double((double)written);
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
    case M_CRUSH_EXTRACT_TO:
        return crush_extract_to(a0, a1);
    case M_CRUSH_COMPRESS_FILE:
        return crush_compress_file(a0, a1, a2);
    case M_CRUSH_EXTRACT_FILES:
        return crush_extract_files(a0, a1);
    case M_CRUSH_READ_RANGE:
        return crush_read_range(a0, a1, a2);
    default:
        tandem_throw(tandem_error_new("crush: unknown method"));
        return V_UNDEF;
    }
}
