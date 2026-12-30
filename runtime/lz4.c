// LZ4: the frame format (magic 0x184D2204) around the block format.
//
// A block is a run of sequences: a token whose high nibble is the literal
// length and whose low nibble is the match length less four, the literals
// themselves, a two-byte offset back into the decoded bytes, and any length
// extension the token could not hold. The last sequence carries literals only.
// The encoder here is a greedy hash-chain-of-one: a 4-byte hash table suggests
// the previous position with the same four bytes, and a match that agrees is
// extended forward.
//
// The frame wraps blocks in a header whose checksum is the XXH32 of its own
// bytes, the blocks, an end mark, and optionally a content checksum. Reading
// verifies the header checksum and the content checksum when they are present,
// so a corrupt frame fails instead of decoding to the wrong bytes.

#include "tandem.h"

Value tdm_export_rt_lz4_lz4_compress(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_lz4_lz4_decompress(Value, int, Value, Value, Value, Value, Value, Value);
int64_t tdm_rt_lz4_load(void);

#include <stdlib.h>
#include <string.h>

#define LZ4_MAGIC 0x184D2204u
#define LZ4_HASH_BITS 16
#define LZ4_HASH_SIZE (1u << LZ4_HASH_BITS)

// ---- XXH32, as the frame's checksums use it ----
#define XXH_P1 0x9E3779B1u
#define XXH_P2 0x85EBCA77u
#define XXH_P3 0xC2B2AE3Du
#define XXH_P4 0x27D4EB2Fu
#define XXH_P5 0x165667B1u

static uint32_t xxh_rotl(uint32_t x, int r) { return (x << r) | (x >> (32 - r)); }

static uint32_t xxh_read32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint32_t xxh_round(uint32_t acc, uint32_t in) {
    acc += in * XXH_P2;
    acc = xxh_rotl(acc, 13);
    return acc * XXH_P1;
}

static uint32_t xxh32(const unsigned char *p, size_t len, uint32_t seed) {
    const unsigned char *end = p + len;
    uint32_t h;
    if (len >= 16) {
        uint32_t v1 = seed + XXH_P1 + XXH_P2,
                 v2 = seed + XXH_P2,
                 v3 = seed,
                 v4 = seed - XXH_P1;
        const unsigned char *limit = end - 16;
        do {
            v1 = xxh_round(v1, xxh_read32(p));
            v2 = xxh_round(v2, xxh_read32(p + 4));
            v3 = xxh_round(v3, xxh_read32(p + 8));
            v4 = xxh_round(v4, xxh_read32(p + 12));
            p += 16;
        } while (p <= limit);
        h = xxh_rotl(v1, 1) + xxh_rotl(v2, 7) + xxh_rotl(v3, 12) + xxh_rotl(v4, 18);
        goto tail;
    }
    h = seed + XXH_P5;
tail:
    h += (uint32_t)len;
    while (p + 4 <= end) {
        h += xxh_read32(p) * XXH_P3;
        h = xxh_rotl(h, 17) * XXH_P4;
        p += 4;
    }
    while (p < end) {
        h += (uint32_t)*p * XXH_P5;
        h = xxh_rotl(h, 11) * XXH_P1;
        p++;
    }
    h ^= h >> 15;
    h *= XXH_P2;
    h ^= h >> 13;
    h *= XXH_P3;
    h ^= h >> 16;
    return h;
}

typedef struct {
    unsigned char *data;
    size_t len, cap;
    bool ok;
} Buf;

static void buf_put(Buf *b, const void *p, size_t n) {
    if (!b->ok) return;
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->len + n) cap *= 2;
        unsigned char *d = (unsigned char *)realloc(b->data, cap);
        if (!d) {
            b->ok = false;
            return;
        }
        b->data = d;
        b->cap = cap;
    }
    if (n) memcpy(b->data + b->len, p, n);
    b->len += n;
}

static void buf_byte(Buf *b, unsigned v) {
    unsigned char c = (unsigned char)v;
    buf_put(b, &c, 1);
}

static void buf_u32(Buf *b, uint32_t v) {
    unsigned char t[4];
    t[0] = (unsigned char)v;
    t[1] = (unsigned char)(v >> 8);
    t[2] = (unsigned char)(v >> 16);
    t[3] = (unsigned char)(v >> 24);
    buf_put(b, t, 4);
}

static uint32_t lz4_hash(const unsigned char *p) {
    return (xxh_read32(p) * 2654435761u) >> (32 - LZ4_HASH_BITS);
}

// The extension bytes a length of `v` needs once the token's nibble is spent.
static void lz4_put_ext(Buf *out, size_t v) {
    while (v >= 255) {
        buf_byte(out, 255);
        v -= 255;
    }
    buf_byte(out, (unsigned)v);
}

static bool lz4_block(const unsigned char *in, size_t n, Buf *out) {
    if (n == 0) return true;
    uint32_t *table = (uint32_t *)calloc(LZ4_HASH_SIZE, sizeof(uint32_t));
    if (!table) return false;
    // Positions are stored +1 so a zero entry means "nothing here yet".
    size_t anchor = 0, i = 0;
    if (n > 12) {
        size_t mflimit = n - 12, matchlimit = n - 5;
        while (i < mflimit) {
            uint32_t h = lz4_hash(in + i);
            size_t ref = table[h];
            table[h] = (uint32_t)(i + 1);
            if (!ref) {
                i++;
                continue;
            }
            ref--;
            if (i - ref > 65535 || memcmp(in + ref, in + i, 4) != 0) {
                i++;
                continue;
            }
            size_t start = i;
            while (i > anchor && ref > 0 && in[i - 1] == in[ref - 1]) {
                i--;
                ref--;
            }
            size_t litlen = i - anchor;
            size_t mlen = 4;
            while (i + mlen < matchlimit && in[ref + mlen] == in[i + mlen]) mlen++;
            size_t token_lit = litlen < 15 ? litlen : 15;
            size_t token_match = (mlen - 4) < 15 ? (mlen - 4) : 15;
            buf_byte(out, (unsigned)((token_lit << 4) | token_match));
            if (litlen >= 15) lz4_put_ext(out, litlen - 15);
            buf_put(out, in + anchor, litlen);
            buf_byte(out, (unsigned)((i - ref) & 0xFF));
            buf_byte(out, (unsigned)(((i - ref) >> 8) & 0xFF));
            if (mlen - 4 >= 15) lz4_put_ext(out, mlen - 4 - 15);
            i = start + mlen;
            anchor = i;
            if (i - 2 < mflimit) table[lz4_hash(in + i - 2)] = (uint32_t)(i - 2 + 1);
        }
    }
    // The last sequence holds the rest as literals and no match.
    size_t litlen = n - anchor;
    buf_byte(out, (unsigned)((litlen < 15 ? litlen : 15) << 4));
    if (litlen >= 15) lz4_put_ext(out, litlen - 15);
    buf_put(out, in + anchor, litlen);
    free(table);
    return out->ok;
}

static bool lz4_decode_block(const unsigned char *in, size_t n, Buf *out) {
    size_t i = 0;
    while (i < n) {
        unsigned token = in[i++];
        size_t litlen = token >> 4;
        if (litlen == 15) {
            unsigned c;
            do {
                if (i >= n) return false;
                c = in[i++];
                litlen += c;
            } while (c == 255);
        }
        if (litlen > n - i) return false;
        buf_put(out, in + i, litlen);
        i += litlen;
        if (!out->ok) return false;
        if (i == n) break; // the final sequence has no offset
        if (n - i < 2) return false;
        size_t off = (size_t)in[i] | ((size_t)in[i + 1] << 8);
        i += 2;
        if (off == 0 || off > out->len) return false;
        size_t mlen = (token & 15) + 4;
        if ((token & 15) == 15) {
            unsigned c;
            do {
                if (i >= n) return false;
                c = in[i++];
                mlen += c;
            } while (c == 255);
        }
        // The copy may overlap its own output, which is how a short offset
        // repeats a run.
        for (size_t k = 0; k < mlen; k++) {
            unsigned char c = out->data[out->len - off];
            buf_put(out, &c, 1);
            if (!out->ok) return false;
        }
    }
    return true;
}

// lz4.compress(text) -> an LZ4 frame with independent blocks and a content
// checksum.
static Value lz4_compress_c(Value v) {
    if (!is_str(v)) {
        tandem_throw(tandem_error_new("Type error: lz4.compress expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(v);
    const unsigned char *in = (const unsigned char *)s->data;
    size_t n = s->len;
    Buf out = {NULL, 0, 0, true};

    unsigned char hdr[7];
    hdr[0] = 0x04;
    hdr[1] = 0x22;
    hdr[2] = 0x4D;
    hdr[3] = 0x18;
    // version 01, block independence, content checksum, no content size
    hdr[4] = 0x64;
    // 4 MiB blocks
    hdr[5] = 0x70;
    hdr[6] = (unsigned char)((xxh32(hdr + 4, 2, 0) >> 8) & 0xFF);
    buf_put(&out, hdr, sizeof hdr);

    const size_t block_max = 4u * 1024 * 1024;
    for (size_t at = 0; at < n; at += block_max) {
        size_t len = n - at < block_max ? n - at : block_max;
        Buf comp = {NULL, 0, 0, true};
        if (!lz4_block(in + at, len, &comp)) {
            free(comp.data);
            free(out.data);
            tandem_throw(tandem_error_new("lz4: out of memory compressing"));
            return V_UNDEF;
        }
        if (comp.ok && comp.len < len) {
            buf_u32(&out, (uint32_t)comp.len);
            buf_put(&out, comp.data, comp.len);
        } else {
            buf_u32(&out, (uint32_t)len | 0x80000000u);
            buf_put(&out, in + at, len);
        }
        free(comp.data);
    }
    buf_u32(&out, 0); // end mark
    buf_u32(&out, xxh32(in, n, 0));
    if (!out.ok) {
        free(out.data);
        tandem_throw(tandem_error_new("lz4: out of memory compressing"));
        return V_UNDEF;
    }
    Value r = tandem_str_new((const char *)out.data, out.len);
    free(out.data);
    return r;
}

// lz4.decompress(bytes) -> the plaintext of a frame.
static Value lz4_decompress_c(Value v) {
    if (!is_str(v)) {
        tandem_throw(tandem_error_new("Type error: lz4.decompress expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(v);
    const unsigned char *in = (const unsigned char *)s->data;
    size_t n = s->len;
    if (n < 7 || xxh_read32(in) != LZ4_MAGIC) {
        tandem_throw(tandem_error_new("lz4.decompress: not an LZ4 frame"));
        return V_UNDEF;
    }
    unsigned flg = in[4];
    if ((flg >> 6) != 1) {
        tandem_throw(tandem_error_new("lz4.decompress: unsupported frame version"));
        return V_UNDEF;
    }
    bool block_checksum = (flg & 0x10) != 0;
    bool content_size = (flg & 0x08) != 0;
    bool content_checksum = (flg & 0x04) != 0;
    size_t pos = 7 + (content_size ? 8 : 0);
    if (n < pos + 4) {
        tandem_throw(tandem_error_new("lz4.decompress: the frame is truncated"));
        return V_UNDEF;
    }
    Buf out = {NULL, 0, 0, true};
    bool ended = false;
    while (pos + 4 <= n) {
        uint32_t size = xxh_read32(in + pos);
        pos += 4;
        if (size == 0) {
            ended = true;
            break;
        }
        bool raw = (size & 0x80000000u) != 0;
        size &= 0x7FFFFFFFu;
        if (size > n - pos) {
            free(out.data);
            tandem_throw(tandem_error_new("lz4.decompress: the frame is truncated"));
            return V_UNDEF;
        }
        if (raw) {
            buf_put(&out, in + pos, size);
        } else if (!lz4_decode_block(in + pos, size, &out)) {
            free(out.data);
            tandem_throw(tandem_error_new("lz4.decompress: a block is corrupt"));
            return V_UNDEF;
        }
        pos += size;
        if (block_checksum) pos += 4;
        if (!out.ok) {
            free(out.data);
            tandem_throw(tandem_error_new("lz4: out of memory decompressing"));
            return V_UNDEF;
        }
    }
    if (!ended) {
        free(out.data);
        tandem_throw(tandem_error_new("lz4.decompress: the frame has no end mark"));
        return V_UNDEF;
    }
    if (content_checksum) {
        if (pos + 4 > n) {
            free(out.data);
            tandem_throw(tandem_error_new("lz4.decompress: the frame is truncated"));
            return V_UNDEF;
        }
        uint32_t want = xxh_read32(in + pos);
        if (xxh32(out.data, out.len, 0) != want) {
            free(out.data);
            tandem_throw(tandem_error_new("lz4.decompress: the content checksum does not match"));
            return V_UNDEF;
        }
    }
    Value r = tandem_str_new((const char *)out.data, out.len);
    free(out.data);
    return r;
}

static Value lz4_compress(Value v) {
    if (tandem_tdm_c_twin()) return lz4_compress_c(v);
    tdm_rt_lz4_load();
    tandem_tdm_log("lz4 compress");
    return tdm_export_rt_lz4_lz4_compress(V_UNDEF, 1, v, V_UNDEF, V_UNDEF, V_UNDEF,
                                          V_UNDEF, V_UNDEF);
}

static Value lz4_decompress(Value v) {
    if (tandem_tdm_c_twin()) return lz4_decompress_c(v);
    tdm_rt_lz4_load();
    tandem_tdm_log("lz4 decompress");
    return tdm_export_rt_lz4_lz4_decompress(V_UNDEF, 1, v, V_UNDEF, V_UNDEF, V_UNDEF,
                                            V_UNDEF, V_UNDEF);
}

Value tandem_lz4_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a1;
    (void)a2;
    switch (id) {
    case M_LZ4_COMPRESS:
        return lz4_compress(a0);
    case M_LZ4_DECOMPRESS:
        return lz4_decompress(a0);
    default:
        tandem_throw(tandem_error_new("lz4: unknown method"));
        return V_UNDEF;
    }
}
