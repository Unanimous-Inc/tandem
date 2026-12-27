// Snappy: the block format, one varint length followed by tagged elements.
//
// A block starts with the uncompressed length as a varint. What follows is a
// run of elements, each introduced by a tag byte whose low two bits say what
// it is:
//
//   00  a literal: the top six bits are the length less one, and 60..63 there
//       mean the length follows as one to four little-endian bytes.
//   01  a copy with a one-byte offset: length four to eleven, offset in the
//       top bits of the tag and the next byte.
//   10  a copy with a two-byte offset.
//   11  a copy with a four-byte offset.
//
// There is no checksum and no framing here; that is what libsnappy's raw
// block API reads and writes, so a block this module writes is one libsnappy
// decompresses and one it wrote is what this module reads.

#include "tandem.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    unsigned char *data;
    size_t len, cap;
    bool ok;
} SBuf;

static void sbuf_put(SBuf *b, const void *p, size_t n) {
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

static void sbuf_byte(SBuf *b, unsigned v) {
    unsigned char c = (unsigned char)v;
    sbuf_put(b, &c, 1);
}

static void snappy_varint(SBuf *b, size_t v) {
    while (v >= 0x80) {
        sbuf_byte(b, (unsigned)(v | 0x80));
        v >>= 7;
    }
    sbuf_byte(b, (unsigned)v);
}

static bool snappy_read_varint(const unsigned char *in, size_t n, size_t *at, size_t *out) {
    size_t v = 0;
    int shift = 0;
    while (*at < n) {
        unsigned c = in[(*at)++];
        if (shift >= 35) return false;
        v |= (size_t)(c & 0x7F) << shift;
        if (!(c & 0x80)) {
            *out = v;
            return true;
        }
        shift += 7;
    }
    return false;
}

static uint32_t snappy_load32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint32_t snappy_hash(const unsigned char *p) {
    return (snappy_load32(p) * 0x1E35A7BDu) >> 14;
}

#define SNAPPY_TABLE 262144u

static void snappy_emit_literal(SBuf *out, const unsigned char *p, size_t n) {
    if (n == 0) return;
    if (n <= 60) {
        sbuf_byte(out, (unsigned)((n - 1) << 2));
    } else {
        size_t v = n - 1;
        int extra = v < (1u << 8) ? 1 : v < (1u << 16) ? 2 : v < (1u << 24) ? 3 : 4;
        sbuf_byte(out, (unsigned)((59 + extra) << 2));
        for (int k = 0; k < extra; k++) sbuf_byte(out, (unsigned)((v >> (8 * k)) & 0xFF));
    }
    sbuf_put(out, p, n);
}

static void snappy_emit_copy(SBuf *out, size_t offset, size_t len) {
    while (len > 0) {
        size_t take = len;
        if (take > 64) take = 64;
        if (offset < 2048 && take >= 4 && take <= 11) {
            sbuf_byte(out, (unsigned)(1 | ((take - 4) << 2) | ((offset >> 8) << 5)));
            sbuf_byte(out, (unsigned)(offset & 0xFF));
        } else {
            if (take > 60) take = 60;
            sbuf_byte(out, (unsigned)(2 | ((take - 1) << 2)));
            sbuf_byte(out, (unsigned)(offset & 0xFF));
            sbuf_byte(out, (unsigned)((offset >> 8) & 0xFF));
        }
        len -= take;
    }
}

static bool snappy_block(const unsigned char *in, size_t n, SBuf *out) {
    snappy_varint(out, n);
    uint32_t *table = (uint32_t *)calloc(SNAPPY_TABLE, sizeof(uint32_t));
    if (!table) return false;
    size_t anchor = 0, i = 0;
    if (n >= 15) {
        size_t limit = n - 15;
        while (i < limit) {
            uint32_t h = snappy_hash(in + i);
            size_t ref = table[h];
            table[h] = (uint32_t)(i + 1);
            if (!ref || i - (ref - 1) > 65535 || memcmp(in + ref - 1, in + i, 4) != 0) {
                i++;
                continue;
            }
            size_t r = ref - 1;
            while (i > anchor && r > 0 && in[i - 1] == in[r - 1]) {
                i--;
                r--;
            }
            snappy_emit_literal(out, in + anchor, i - anchor);
            size_t len = 4;
            while (i + len < n && in[r + len] == in[i + len]) len++;
            snappy_emit_copy(out, i - r, len);
            i += len;
            anchor = i;
            if (i - 1 < limit) table[snappy_hash(in + i - 1)] = (uint32_t)(i - 1 + 1);
        }
    }
    snappy_emit_literal(out, in + anchor, n - anchor);
    free(table);
    return out->ok;
}

static Value snappy_compress(Value v) {
    if (!is_str(v)) {
        tandem_throw(tandem_error_new("Type error: snappy.compress expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(v);
    SBuf out = {NULL, 0, 0, true};
    if (!snappy_block((const unsigned char *)s->data, s->len, &out)) {
        free(out.data);
        tandem_throw(tandem_error_new("snappy: out of memory compressing"));
        return V_UNDEF;
    }
    Value r = tandem_str_new((const char *)out.data, out.len);
    free(out.data);
    return r;
}

static Value snappy_decompress(Value v) {
    if (!is_str(v)) {
        tandem_throw(tandem_error_new("Type error: snappy.decompress expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(v);
    const unsigned char *in = (const unsigned char *)s->data;
    size_t n = s->len, at = 0, want = 0;
    if (!snappy_read_varint(in, n, &at, &want)) {
        tandem_throw(tandem_error_new("snappy.decompress: the length is not a varint"));
        return V_UNDEF;
    }
    SBuf out = {want ? (unsigned char *)malloc(want) : NULL, 0, want, true};
    if (want && !out.data) {
        tandem_throw(tandem_error_new("snappy: out of memory decompressing"));
        return V_UNDEF;
    }
    while (at < n) {
        unsigned tag = in[at++];
        unsigned field = tag & 3;
        if (field == 0) {
            size_t len = (tag >> 2) + 1;
            if (len > 60) {
                int extra = (int)len - 60;
                if (n - at < (size_t)extra) goto bad;
                size_t got = 0;
                for (int k = 0; k < extra; k++) got |= (size_t)in[at + k] << (8 * k);
                at += (size_t)extra;
                len = got + 1;
            }
            if (len > n - at || out.len + len > want) goto bad;
            memcpy(out.data + out.len, in + at, len);
            at += len;
            out.len += len;
        } else {
            size_t len, off;
            if (field == 1) {
                if (at >= n) goto bad;
                len = 4 + ((tag >> 2) & 7);
                off = ((size_t)(tag >> 5) << 8) | in[at++];
            } else if (field == 2) {
                if (n - at < 2) goto bad;
                len = (tag >> 2) + 1;
                off = (size_t)in[at] | ((size_t)in[at + 1] << 8);
                at += 2;
            } else {
                if (n - at < 4) goto bad;
                len = (tag >> 2) + 1;
                off = (size_t)snappy_load32(in + at);
                at += 4;
            }
            if (off == 0 || off > out.len || out.len + len > want) goto bad;
            for (size_t k = 0; k < len; k++) out.data[out.len + k] = out.data[out.len - off + k];
            out.len += len;
        }
    }
    if (out.len != want) goto bad;
    {
        Value r = tandem_str_new((const char *)out.data, out.len);
        free(out.data);
        return r;
    }
bad:
    free(out.data);
    tandem_throw(tandem_error_new("snappy.decompress: the block is malformed"));
    return V_UNDEF;
}

Value tandem_snappy_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a1;
    (void)a2;
    switch (id) {
    case M_SNAPPY_COMPRESS:
        return snappy_compress(a0);
    case M_SNAPPY_DECOMPRESS:
        return snappy_decompress(a0);
    default:
        tandem_throw(tandem_error_new("snappy: unknown method"));
        return V_UNDEF;
    }
}
