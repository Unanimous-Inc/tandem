// Tandem runtime: DEFLATE (RFC 1951) with the gzip (RFC 1952) and zlib
// (RFC 1950) containers.
//
// A self-contained inflater and deflater: canonical Huffman coding with the
// fixed and dynamic code trees, stored blocks, and LZ77 back-references. There
// is no zlib dependency; the runtime links nothing for this.
//
// The output is a plain malloc'd buffer. Every container that carries a
// checksum -- gzip's CRC32, zlib's Adler-32 -- is verified on the way in, so a
// corrupt body fails instead of producing garbage. Raw DEFLATE carries no
// checksum and no header, which is the point: the caller frames it.

#include "tandem.h"

#include <stdlib.h>
#include <string.h>

#define DEFLATE_MAX_OUTPUT ((size_t)256 << 20)

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
} Out;

static bool out_push(Out *o, unsigned char byte) {
    if (o->len == DEFLATE_MAX_OUTPUT) return false;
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
//
// One table per polynomial, built on first use. `crc32_of` is the gzip
// container's own check; the two exported functions are what `zlib.crc32` and
// `zlib.crc32c` answer, and they take the value a previous call answered so a
// caller can checksum a stream it reads in pieces -- zero starts a fresh one,
// which is what zlib's own `crc32(crc, buf)` means by it.

static uint32_t crc_table[256];
static bool crc_ready = false;

static void crc_table_build(uint32_t *table, uint32_t poly) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? poly ^ (c >> 1) : c >> 1;
        table[i] = c;
    }
}

uint32_t tandem_crc32_run(uint32_t seed, const unsigned char *data, size_t len) {
    if (!crc_ready) {
        crc_table_build(crc_table, 0xEDB88320u);
        crc_ready = true;
    }
    uint32_t crc = seed ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++)
        crc = crc_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

// CRC-32C (Castagnoli), the polynomial `crc32c` names: 0x1EDC6F41 reversed.
uint32_t tandem_crc32c_run(uint32_t seed, const unsigned char *data, size_t len) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        crc_table_build(table, 0x82F63B78u);
        ready = true;
    }
    uint32_t crc = seed ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++)
        crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

static uint32_t crc32_of(const unsigned char *data, size_t len) {
    return tandem_crc32_run(0, data, len);
}

// ---- gzip container ------------------------------------------------------

static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

// A gzip file is a *sequence* of members: `cat a.gz b.gz` is a valid gzip file
// and `gzip -d` reads it as the concatenation of both. Every member carries its
// own header, DEFLATE stream and CRC/size trailer, so the decoder reads one,
// finds where it ended, and starts the next.
//
// The header's five optional fields are all read rather than skipped: FEXTRA
// carries a subfield list whose length is two bytes ahead of it, FNAME and
// FCOMMENT are NUL-terminated strings that may run to the end of the buffer,
// and FHCRC is the low sixteen bits of the CRC-32 over every header byte before
// it. FTEXT -- bit 0, which only ever means "this was probably text" -- used to
// make this function refuse the whole file; a real one is here in the fixtures
// because GNU gzip writes it and the old code failed on it.
//
// A trailing run of zero bytes is padding some writers leave after the last
// member, and GNU gzip accepts it. Anything else after the last member is an
// error: a truncated trailer and a wrong checksum both fail rather than
// returning a prefix.

#define GZIP_MAX_TOTAL ((size_t)256 << 20)

// Where the header ends and the DEFLATE stream begins, or 0 on a malformed one.
// The trailer's checksum is verified here too, so a header the encoder and the
// decoder disagree about is caught before a single byte is trusted.
static size_t gzip_header_end(const unsigned char *in, size_t len, size_t pos) {
    if (len - pos < 10) return 0;
    if (in[pos] != 0x1F || in[pos + 1] != 0x8B || in[pos + 2] != 8) return 0;
    unsigned flags = in[pos + 3];
    if (flags & 0xE0u) return 0; // reserved bits: not a header this can read
    size_t p = pos + 10;
    if (flags & 4) { // FEXTRA: a two-byte length ahead of the subfields
        if (p + 2 > len) return 0;
        size_t extra = (size_t)in[p] | ((size_t)in[p + 1] << 8);
        p += 2;
        if (p + extra > len) return 0;
        p += extra;
    }
    if (flags & 8) { // FNAME
        while (p < len && in[p]) p++;
        if (p >= len) return 0;
        p++;
    }
    if (flags & 16) { // FCOMMENT
        while (p < len && in[p]) p++;
        if (p >= len) return 0;
        p++;
    }
    if (flags & 2) { // FHCRC: CRC-32 of the header so far, low sixteen bits
        if (p + 2 > len) return 0;
        uint32_t want = (uint32_t)in[p] | ((uint32_t)in[p + 1] << 8);
        if ((crc32_of(in + pos, p - pos) & 0xFFFFu) != want) return 0;
        p += 2;
    }
    return p;
}

bool tandem_gzip_inflate(const unsigned char *in, size_t len, unsigned char **out,
                         size_t *out_len) {
    unsigned char *acc = NULL;
    size_t acc_len = 0, acc_cap = 0;
    size_t pos = 0;
    bool any = false;

    for (;;) {
        // Trailing zero padding ends the file; a member follows it otherwise.
        size_t z = pos;
        while (z < len && in[z] == 0) z++;
        if (z == len) break;

        size_t head = gzip_header_end(in, len, pos);
        if (!head) goto fail;

        // Each member's DEFLATE stream says where it ends, so the trailer is
        // read after it rather than assumed at len - 8.
        Out o = {NULL, 0, 0};
        Bits b = {in + head, len - head, 0, 0, 0};
        bool ok = inflate_raw(&b, &o);
        // Bits reads whole bytes ahead, so the leftover is what sits in those.
        size_t used = b.pos - (size_t)(b.bitcnt / 8);
        size_t trailer = head + used;
        if (!ok || trailer + 8 > len) {
            free(o.data);
            goto fail;
        }
        uint32_t want_crc = le32(in + trailer);
        uint32_t want_size = le32(in + trailer + 4);
        if (crc32_of(o.data, o.len) != want_crc ||
            want_size != (uint32_t)(o.len & 0xFFFFFFFFu)) {
            free(o.data);
            goto fail;
        }
        if (acc_len + o.len > GZIP_MAX_TOTAL) {
            free(o.data);
            goto fail;
        }
        if (acc_len + o.len > acc_cap) {
            size_t cap = acc_cap ? acc_cap : 4096;
            while (cap < acc_len + o.len) cap *= 2;
            unsigned char *grown = (unsigned char *)realloc(acc, cap);
            if (!grown) {
                free(o.data);
                goto fail;
            }
            acc = grown;
            acc_cap = cap;
        }
        if (o.len) memcpy(acc + acc_len, o.data, o.len);
        acc_len += o.len;
        free(o.data);
        pos = trailer + 8;
        any = true;
    }

    if (!any) goto fail; // empty input is not a gzip file
    *out = acc;
    *out_len = acc_len;
    return true;

fail:
    free(acc);
    return false;
}

// ---- compression ---------------------------------------------------------
//
// A fixed-Huffman DEFLATE encoder (RFC 1951) over a greedy LZ77 matcher with
// hash chains. Fixed codes keep the encoder small and simple; the window is
// the DEFLATE maximum of 32 KiB and the output is one block, so a whole input
// is compressed in one pass.
//
// The level is the effort knob. 0 writes stored blocks, and 1..9 lengthen the
// hash-chain search; 6 is the length the gzip container has always used, so
// gzip output does not change now that the encoder takes a level.

typedef struct {
    unsigned char *data;
    size_t len;
    size_t cap;
    uint32_t bitbuf;
    int bitcnt;
    bool failed;
} BitOut;

static bool bw_byte(BitOut *w, unsigned char byte) {
    if (w->len == w->cap) {
        size_t cap = w->cap ? w->cap * 2 : 1024;
        unsigned char *grown = (unsigned char *)realloc(w->data, cap);
        if (!grown) return false;
        w->data = grown;
        w->cap = cap;
    }
    w->data[w->len++] = byte;
    return true;
}

// Writes the low `n` bits of `v`, first bit first. DEFLATE packs extra bits
// and reversed Huffman codes least significant bit first.
static bool bw_bits(BitOut *w, uint32_t v, int n) {
    if (w->failed) return false;
    w->bitbuf |= (v & ((1u << n) - 1u)) << w->bitcnt;
    w->bitcnt += n;
    while (w->bitcnt >= 8) {
        if (!bw_byte(w, (unsigned char)(w->bitbuf & 0xFFu))) {
            w->failed = true;
            return false;
        }
        w->bitbuf >>= 8;
        w->bitcnt -= 8;
    }
    return true;
}

static uint32_t bw_reverse(uint32_t v, int n) {
    uint32_t r = 0;
    for (int i = 0; i < n; i++) {
        r = (r << 1) | (v & 1u);
        v >>= 1;
    }
    return r;
}

// A literal or length symbol from the fixed literal/length tree.
static bool put_symbol(BitOut *w, int sym) {
    uint32_t code;
    int n;
    if (sym < 144) {
        code = 0x30u + (uint32_t)sym;
        n = 8;
    } else if (sym < 256) {
        code = 0x190u + (uint32_t)(sym - 144);
        n = 9;
    } else if (sym < 280) {
        code = (uint32_t)(sym - 256);
        n = 7;
    } else {
        code = 0xC0u + (uint32_t)(sym - 280);
        n = 8;
    }
    return bw_bits(w, bw_reverse(code, n), n);
}

static int length_code(size_t length) {
    int sym = 28;
    while (sym > 0 && (size_t)LEN_BASE[sym] > length) sym--;
    return sym;
}

static int distance_code(size_t distance) {
    int sym = 29;
    while (sym > 0 && (size_t)DIST_BASE[sym] > distance) sym--;
    return sym;
}

static bool put_match(BitOut *w, size_t length, size_t distance) {
    int lsym = length_code(length);
    int dsym = distance_code(distance);
    if (!put_symbol(w, 257 + lsym)) return false;
    if (LEN_EXTRA[lsym] &&
        !bw_bits(w, (uint32_t)(length - (size_t)LEN_BASE[lsym]), LEN_EXTRA[lsym]))
        return false;
    // The fixed distance tree is five bits of plain code for every symbol.
    if (!bw_bits(w, bw_reverse((uint32_t)dsym, 5), 5)) return false;
    if (DIST_EXTRA[dsym] &&
        !bw_bits(w, (uint32_t)(distance - (size_t)DIST_BASE[dsym]), DIST_EXTRA[dsym]))
        return false;
    return true;
}

#define DEFLATE_WINDOW 32768u
#define DEFLATE_MIN_MATCH 3
#define DEFLATE_MAX_MATCH 258
#define DEFLATE_HASH_BITS 15
#define DEFLATE_HASH_SIZE (1u << DEFLATE_HASH_BITS)
#define DEFLATE_WMASK (DEFLATE_WINDOW - 1u)

// The chain length the gzip container has always searched. Keeping it on the
// same level is what makes this encoder's gzip bytes unchanged.
#define DEFLATE_GZIP_LEVEL 6

static uint32_t hash3(const unsigned char *p) {
    uint32_t h = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
    return (h * 2654435761u) >> (32 - DEFLATE_HASH_BITS);
}

// How far down a hash chain each level searches before it settles for the best
// match it has. More searching costs time and finds longer matches; the table
// is increasing so a higher level is never worse in principle, and index 6 is
// the pre-level constant.
static unsigned level_chain(int level) {
    static const unsigned chains[10] = {0, 2, 3, 4, 8, 16, 48, 64, 96, 128};
    if (level < 1) level = 1;
    if (level > 9) level = 9;
    return chains[level];
}

static void put_le32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}

// Level 0: one final block per 64 KiB of stored bytes, byte aligned as the
// format requires. The output is larger than the input by five bytes per
// block; that is what DEFLATE means by "no compression".
static bool deflate_stored(const unsigned char *in, size_t len, BitOut *w) {
    size_t pos = 0;
    do {
        size_t chunk = len - pos > 65535u ? 65535u : len - pos;
        if (!bw_bits(w, pos + chunk == len ? 1u : 0u, 1)) return false; // BFINAL
        if (!bw_bits(w, 0, 2)) return false;                            // BTYPE stored
        int pad = (8 - (w->bitcnt & 7)) & 7;
        if (pad && !bw_bits(w, 0, pad)) return false;
        if (!bw_bits(w, (uint32_t)(chunk & 0xFFFFu), 16)) return false;  // LEN
        if (!bw_bits(w, (uint32_t)(~chunk & 0xFFFFu), 16)) return false; // NLEN
        for (size_t i = 0; i < chunk; i++)
            if (!bw_byte(w, in[pos + i])) return false;
        pos += chunk;
    } while (pos < len);
    return true;
}

// The DEFLATE stream itself, with no container around it: no header, no
// checksum, no trailer.
static bool deflate_raw(const unsigned char *in, size_t len, int level,
                        unsigned char **out, size_t *out_len) {
    if (len > 0x7FFFFFFFu) return false; // positions are int32_t
    BitOut w = {NULL, 0, 0, 0, 0, false};

    if (level <= 0) {
        if (!deflate_stored(in, len, &w)) {
            free(w.data);
            return false;
        }
    } else {
        int32_t *head = (int32_t *)malloc(DEFLATE_HASH_SIZE * sizeof *head);
        int32_t *prev = (int32_t *)malloc(DEFLATE_WINDOW * sizeof *prev);
        if (!head || !prev) {
            free(head);
            free(prev);
            return false;
        }
        for (size_t i = 0; i < DEFLATE_HASH_SIZE; i++) head[i] = -1;
        for (size_t i = 0; i < DEFLATE_WINDOW; i++) prev[i] = -1;

        unsigned max_chain = level_chain(level);

        // One final block in fixed-Huffman mode.
        bool ok = bw_bits(&w, 1, 1) && bw_bits(&w, 1, 2);

        size_t pos = 0;
        while (ok && pos < len) {
            size_t best_len = 0, best_dist = 0;
            if (len - pos >= DEFLATE_MIN_MATCH) {
                uint32_t h = hash3(in + pos);
                int32_t cand = head[h];
                prev[pos & DEFLATE_WMASK] = cand;
                head[h] = (int32_t)pos;

                size_t most = len - pos < DEFLATE_MAX_MATCH ? len - pos : DEFLATE_MAX_MATCH;
                unsigned chain = max_chain;
                while (cand >= 0 && chain-- > 0) {
                    size_t dist = pos - (size_t)cand;
                    if (dist > DEFLATE_WINDOW) break;
                    // Only worth measuring when it can beat the best match found.
                    if (best_len < most && in[cand + best_len] == in[pos + best_len]) {
                        size_t l = 0;
                        while (l < most && in[cand + l] == in[pos + l]) l++;
                        if (l > best_len) {
                            best_len = l;
                            best_dist = dist;
                        }
                    }
                    if (best_len >= most) break;
                    cand = prev[cand & DEFLATE_WMASK];
                }
            }

            if (best_len >= DEFLATE_MIN_MATCH) {
                ok = put_match(&w, best_len, best_dist);
                // Register the positions the match covers so later ones can reach
                // them; the walk above is greedy, so they were never hashed.
                for (size_t i = 1; i < best_len && len - (pos + i) >= DEFLATE_MIN_MATCH; i++) {
                    size_t at = pos + i;
                    uint32_t h = hash3(in + at);
                    prev[at & DEFLATE_WMASK] = head[h];
                    head[h] = (int32_t)at;
                }
                pos += best_len;
            } else {
                ok = put_symbol(&w, in[pos]);
                pos++;
            }
        }

        if (ok) ok = put_symbol(&w, 256); // end of block
        free(head);
        free(prev);
        if (!ok) {
            free(w.data);
            return false;
        }
    }

    if (w.bitcnt > 0) {
        if (!bw_byte(&w, (unsigned char)(w.bitbuf & 0xFFu))) {
            free(w.data);
            return false;
        }
    }
    *out = w.data;
    *out_len = w.len;
    return true;
}

bool tandem_deflate_raw(const unsigned char *in, size_t len, int level,
                        unsigned char **out, size_t *out_len) {
    if (level < 0 || level > 9) return false;
    return deflate_raw(in, len, level, out, out_len);
}

bool tandem_inflate_raw(const unsigned char *in, size_t len,
                        unsigned char **out, size_t *out_len) {
    Out o = {NULL, 0, 0};
    Bits b = {in, len, 0, 0, 0};
    if (!inflate_raw(&b, &o)) {
        free(o.data);
        return false;
    }
    *out = o.data;
    *out_len = o.len;
    return true;
}

// ---- gzip container (RFC 1952) -------------------------------------------

// The header is deterministic: no modification time -- so the same input gives
// the same bytes on every run, which is what a build or a checksum needs -- and
// OS 255 for "not written by one of the named systems". XFL records the effort
// the way RFC 1952 defines it: 2 for maximum compression, 4 for fastest, 0
// otherwise. Level 6 is XFL 0, so the bytes of a default `gzip.compress` are
// exactly the ones it wrote before this took a level.
bool tandem_gzip_deflate_level(const unsigned char *in, size_t len, int level,
                               unsigned char **out, size_t *out_len) {
    if (level < 0 || level > 9) return false;
    uint32_t crc = crc32_of(in, len);
    unsigned char *def = NULL;
    size_t def_len = 0;
    if (!deflate_raw(in, len, level, &def, &def_len)) return false;

    size_t total = 10 + def_len + 8;
    unsigned char *buf = (unsigned char *)malloc(total);
    if (!buf) {
        free(def);
        return false;
    }
    buf[0] = 0x1F; // magic
    buf[1] = 0x8B;
    buf[2] = 8;    // DEFLATE
    buf[3] = 0;    // no extra fields
    put_le32(buf + 4, 0); // no modification time
    buf[8] = level >= 9 ? 2 : (level <= 2 ? 4 : 0);
    buf[9] = 255;  // unknown OS
    if (def_len) memcpy(buf + 10, def, def_len);
    put_le32(buf + 10 + def_len, crc);
    put_le32(buf + 14 + def_len, (uint32_t)(len & 0xFFFFFFFFu));
    free(def);
    *out = buf;
    *out_len = total;
    return true;
}

bool tandem_gzip_deflate(const unsigned char *in, size_t len, unsigned char **out,
                         size_t *out_len) {
    return tandem_gzip_deflate_level(in, len, DEFLATE_GZIP_LEVEL, out, out_len);
}

// ---- zlib container (RFC 1950) -------------------------------------------
//
// Two header bytes, the raw DEFLATE stream, then Adler-32 of the plaintext
// big-endian. CMF 0x78 is DEFLATE with the 32 KiB window; FLEVEL records the
// level and FCHECK pads the pair to a multiple of 31, which is how a decoder
// recognises a zlib header at all.

static uint32_t adler32_of(const unsigned char *data, size_t len) {
    uint32_t s1 = 1, s2 = 0;
    for (size_t i = 0; i < len; i++) {
        s1 += data[i];
        if (s1 >= 65521u) s1 -= 65521u;
        s2 += s1;
        if (s2 >= 65521u) s2 -= 65521u;
    }
    return (s2 << 16) | s1;
}

static unsigned char zlib_flg(int level) {
    static const unsigned char flevel[10] = {0, 0, 1, 1, 1, 1, 2, 3, 3, 3};
    unsigned flg = (unsigned)flevel[level] << 6;
    unsigned rem = ((0x78u << 8) | flg) % 31u;
    if (rem) flg += 31u - rem;
    return (unsigned char)flg;
}

bool tandem_zlib_deflate(const unsigned char *in, size_t len, int level,
                         unsigned char **out, size_t *out_len) {
    if (level < 0 || level > 9) return false;
    unsigned char *def = NULL;
    size_t def_len = 0;
    if (!deflate_raw(in, len, level, &def, &def_len)) return false;

    size_t total = 2 + def_len + 4;
    unsigned char *buf = (unsigned char *)malloc(total);
    if (!buf) {
        free(def);
        return false;
    }
    uint32_t sum = adler32_of(in, len);
    buf[0] = 0x78;
    buf[1] = zlib_flg(level);
    if (def_len) memcpy(buf + 2, def, def_len);
    buf[2 + def_len] = (unsigned char)(sum >> 24);
    buf[3 + def_len] = (unsigned char)((sum >> 16) & 0xFF);
    buf[4 + def_len] = (unsigned char)((sum >> 8) & 0xFF);
    buf[5 + def_len] = (unsigned char)(sum & 0xFF);
    free(def);
    *out = buf;
    *out_len = total;
    return true;
}

bool tandem_zlib_inflate(const unsigned char *in, size_t len, unsigned char **out,
                         size_t *out_len) {
    if (len < 6) return false;
    unsigned cmf = in[0], flg = in[1];
    if ((cmf & 0x0Fu) != 8) return false;             // DEFLATE, not some other method
    if ((cmf >> 4) > 7) return false;                 // window larger than 32 KiB
    if (((cmf << 8) | flg) % 31u != 0) return false;  // FCHECK
    if (flg & 0x20u) return false;                    // preset dictionary: unsupported

    size_t end = len - 4;
    Out o = {NULL, 0, 0};
    Bits b = {in + 2, end - 2, 0, 0, 0};
    bool ok = inflate_raw(&b, &o);
    if (ok) {
        uint32_t want = ((uint32_t)in[end] << 24) | ((uint32_t)in[end + 1] << 16) |
                        ((uint32_t)in[end + 2] << 8) | (uint32_t)in[end + 3];
        ok = adler32_of(o.data, o.len) == want;
    }
    if (!ok) {
        free(o.data);
        return false;
    }
    *out = o.data;
    *out_len = o.len;
    return true;
}
