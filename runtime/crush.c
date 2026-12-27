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

