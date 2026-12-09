// Tandem runtime: gzip / DEFLATE decompression (RFC 1951 and RFC 1952).
//
// A self-contained inflater: canonical Huffman decoding with the fixed and
// dynamic code trees, stored blocks, and LZ77 back-references. There is no
// zlib dependency; the runtime links nothing for this.
//
// The output is a plain malloc'd buffer, and the gzip CRC32 and length
// trailer are verified, so a corrupt body fails instead of producing
// garbage.

#include "tandem.h"

#include <stdlib.h>
#include <string.h>

#define GZIP_MAX_OUTPUT ((size_t)256 << 20)

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
} Out;

static bool out_push(Out *o, unsigned char byte) {
    if (o->len == GZIP_MAX_OUTPUT) return false;
    if (o->len == o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 4096;
        unsigned char *grown = (unsigned char *)realloc(o->data, cap);
        if (!grown) return false;
        o->data = grown;
        o->cap = cap;
    }
    o->data[o->len++] = byte;
    return true;
}

// ---- bit reader ----------------------------------------------------------

typedef struct {
    const unsigned char *data;
    size_t len;
    size_t pos;
    unsigned bitbuf;
    int bitcnt;
} Bits;

// Returns `need` bits (LSB first), or -1 at end of input.
static int bits(Bits *b, int need) {
    if (need == 0) return 0;
    while (b->bitcnt < need) {
        if (b->pos >= b->len) return -1;
        b->bitbuf |= (unsigned)b->data[b->pos++] << b->bitcnt;
        b->bitcnt += 8;
    }
    int v = (int)(b->bitbuf & ((1u << need) - 1));
    b->bitbuf >>= need;
    b->bitcnt -= need;
    return v;
}

// Drops the rest of the current byte.
static void bits_align(Bits *b) {
    int drop = b->bitcnt & 7;
    b->bitbuf >>= drop;
    b->bitcnt -= drop;
}

// ---- canonical Huffman ---------------------------------------------------

typedef struct {
    int count[16];   // how many codes of each length
    int symbol[288]; // symbols ordered by code
} Huff;

static bool huff_build(Huff *h, const unsigned char *lengths, int n) {
    memset(h, 0, sizeof *h);
    for (int i = 0; i < n; i++) h->count[lengths[i]]++;
    h->count[0] = 0;
    int left = 1;
    for (int len = 1; len <= 15; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return false; // over-subscribed
    }
    int offs[16];
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = offs[len] + h->count[len];
    for (int i = 0; i < n; i++)
        if (lengths[i]) h->symbol[offs[lengths[i]]++] = i;
    return true;
}

static int huff_decode(Bits *b, const Huff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        int bit = bits(b, 1);
        if (bit < 0) return -1;
        code |= bit;
        int count = h->count[len];
        if (code - first < count) return h->symbol[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return -1;
}

// ---- DEFLATE -------------------------------------------------------------

static const unsigned short LEN_BASE[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258,
};
static const unsigned char LEN_EXTRA[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0,
};
static const unsigned short DIST_BASE[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097,
    6145, 8193, 12289, 16385, 24577,
};
static const unsigned char DIST_EXTRA[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
    6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13,
};

static bool inflate_codes(Bits *b, Out *o, const Huff *lit, const Huff *dist) {
    for (;;) {
        int sym = huff_decode(b, lit);
        if (sym < 0) return false;
        if (sym < 256) {
            if (!out_push(o, (unsigned char)sym)) return false;
            continue;
        }
        if (sym == 256) return true;
        sym -= 257;
        if (sym >= 29) return false;
        int extra = bits(b, LEN_EXTRA[sym]);
        if (extra < 0) return false;
        size_t length = (size_t)LEN_BASE[sym] + (size_t)extra;

        int dsym = huff_decode(b, dist);
        if (dsym < 0 || dsym >= 30) return false;
        extra = bits(b, DIST_EXTRA[dsym]);
        if (extra < 0) return false;
        size_t distance = (size_t)DIST_BASE[dsym] + (size_t)extra;
        if (distance > o->len) return false;
        for (size_t i = 0; i < length; i++)
            if (!out_push(o, o->data[o->len - distance])) return false;
    }
}

static bool inflate_dynamic(Bits *b, Out *o) {
    int hlit = bits(b, 5);
    int hdist = bits(b, 5);
    int hclen = bits(b, 4);
    if (hlit < 0 || hdist < 0 || hclen < 0) return false;
    hlit += 257;
    hdist += 1;
    hclen += 4;
    if (hlit > 286 || hdist > 30) return false;

    static const unsigned char order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5,
                                           11, 4, 12, 3, 13, 2, 14, 1, 15};
    unsigned char lengths[320];
    memset(lengths, 0, sizeof lengths);
    for (int i = 0; i < hclen; i++) {
        int v = bits(b, 3);
        if (v < 0) return false;
        lengths[order[i]] = (unsigned char)v;
    }
    Huff lencode;
    if (!huff_build(&lencode, lengths, 19)) return false;

    int have = 0;
    while (have < hlit + hdist) {
        int sym = huff_decode(b, &lencode);
        if (sym < 0) return false;
        if (sym < 16) {
            lengths[have++] = (unsigned char)sym;
        } else if (sym == 16) {
            if (have == 0) return false;
            int repeat = bits(b, 2);
            if (repeat < 0) return false;
            unsigned char prev = lengths[have - 1];
            for (int i = 0; i < 3 + repeat; i++) {
                if (have >= hlit + hdist) return false;
                lengths[have++] = prev;
            }
        } else if (sym == 17) {
            int repeat = bits(b, 3);
            if (repeat < 0) return false;
            for (int i = 0; i < 3 + repeat; i++) {
                if (have >= hlit + hdist) return false;
                lengths[have++] = 0;
            }
        } else {
            int repeat = bits(b, 7);
            if (repeat < 0) return false;
            for (int i = 0; i < 11 + repeat; i++) {
                if (have >= hlit + hdist) return false;
                lengths[have++] = 0;
            }
        }
    }

    Huff lit, dist;
    if (!huff_build(&lit, lengths, hlit)) return false;
    if (!huff_build(&dist, lengths + hlit, hdist)) return false;
    return inflate_codes(b, o, &lit, &dist);
}

static bool inflate_fixed(Bits *b, Out *o) {
    unsigned char lengths[288];
    for (int i = 0; i < 144; i++) lengths[i] = 8;
    for (int i = 144; i < 256; i++) lengths[i] = 9;
    for (int i = 256; i < 280; i++) lengths[i] = 7;
    for (int i = 280; i < 288; i++) lengths[i] = 8;
    Huff lit;
    if (!huff_build(&lit, lengths, 288)) return false;
    unsigned char dlengths[30];
    for (int i = 0; i < 30; i++) dlengths[i] = 5;
    Huff dist;
    if (!huff_build(&dist, dlengths, 30)) return false;
    return inflate_codes(b, o, &lit, &dist);
}

static bool inflate_raw(Bits *b, Out *o) {
    bool final = false;
    while (!final) {
        int f = bits(b, 1);
        int type = bits(b, 2);
        if (f < 0 || type < 0) return false;
        final = f != 0;
        if (type == 0) {
            bits_align(b);
            int len = bits(b, 16);
            int nlen = bits(b, 16);
            if (len < 0 || nlen < 0 || (len ^ 0xFFFF) != nlen) return false;
            for (int i = 0; i < len; i++) {
                int byte = bits(b, 8);
                if (byte < 0 || !out_push(o, (unsigned char)byte)) return false;
            }
        } else if (type == 1) {
            if (!inflate_fixed(b, o)) return false;
        } else if (type == 2) {
            if (!inflate_dynamic(b, o)) return false;
        } else {
            return false;
        }
    }
    return true;
}

// ---- CRC32 ---------------------------------------------------------------

static uint32_t crc_table[256];
static bool crc_ready = false;

static uint32_t crc32_of(const unsigned char *data, size_t len) {
    if (!crc_ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
        crc_ready = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++)
        crc = crc_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

// ---- gzip container ------------------------------------------------------

static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

bool tandem_gzip_inflate(const unsigned char *in, size_t len, unsigned char **out,
                         size_t *out_len) {
    if (len < 18 || in[0] != 0x1F || in[1] != 0x8B || in[2] != 8) return false;
    size_t pos = 10;
    int flags = in[3];
    if (flags & 4) { // extra field
        if (pos + 2 > len) return false;
        size_t extra = (size_t)in[pos] | ((size_t)in[pos + 1] << 8);
        pos += 2 + extra;
    }
    if (flags & 8) // original name
        while (pos < len && in[pos]) pos++;
    if (flags & 8) pos++;
    if (flags & 16) // comment
        while (pos < len && in[pos]) pos++;
    if (flags & 16) pos++;
    if (flags & 2) pos += 2; // header CRC
    if (flags & 1 || pos + 8 > len) return false;

    size_t data_end = len - 8;
    if (pos > data_end) return false;

    Out o = {NULL, 0, 0};
    Bits b = {in + pos, data_end - pos, 0, 0, 0};
    bool ok = inflate_raw(&b, &o);
    if (ok) {
        uint32_t want_crc = le32(in + data_end);
        uint32_t want_size = le32(in + data_end + 4);
        ok = crc32_of(o.data, o.len) == want_crc &&
             want_size == (uint32_t)(o.len & 0xFFFFFFFFu);
    }
    if (!ok) {
        free(o.data);
        return false;
    }
    *out = o.data;
    *out_len = o.len;
    return true;
}
