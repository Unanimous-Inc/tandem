// MessagePack: the Tandem value model written in the wire's type-byte form.
//
// Every value starts with a type byte. The small integers, short strings,
// short arrays and short maps are packed into one byte with their length in
// the low bits; everything else has a type byte followed by a big-endian count
// or a payload. A whole number is written in the smallest integer form that
// holds it, a non-integral number as a float64, a string as str, arrays and
// objects as array and map.
//
// Reading takes every form the format defines for those kinds, including the
// 8, 16 and 32-bit length forms and the binary and float32 forms another
// encoder may choose.

#include "tandem.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    unsigned char *data;
    size_t len, cap;
    bool ok;
} MBuf;

static void mbuf_put(MBuf *b, const void *p, size_t n) {
    if (!b->ok) return;
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap : 64;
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

static void mbuf_byte(MBuf *b, unsigned v) {
    unsigned char c = (unsigned char)v;
    mbuf_put(b, &c, 1);
}

static void mbuf_be(MBuf *b, uint64_t v, int bytes) {
    for (int k = bytes - 1; k >= 0; k--) mbuf_byte(b, (unsigned)((v >> (8 * k)) & 0xFF));
}

static void mp_str_head(MBuf *b, size_t n) {
    if (n < 32) mbuf_byte(b, (unsigned)(0xA0 | n));
    else if (n <= 0xFF) { mbuf_byte(b, 0xD9); mbuf_byte(b, (unsigned)n); }
    else if (n <= 0xFFFF) { mbuf_byte(b, 0xDA); mbuf_be(b, n, 2); }
    else { mbuf_byte(b, 0xDB); mbuf_be(b, n, 4); }
}

static bool mp_encode(MBuf *b, Value v) {
    if (v == V_NULL) { mbuf_byte(b, 0xC0); return true; }
    if (v == V_FALSE) { mbuf_byte(b, 0xC2); return true; }
    if (v == V_TRUE) { mbuf_byte(b, 0xC3); return true; }
    if (v == V_UNDEF) { mbuf_byte(b, 0xC0); return true; }
    if (is_num(v)) {
        double d = to_double(v);
        if (floor(d) == d && d >= -9223372036854775808.0 && d < 9223372036854775808.0) {
            long long i = (long long)d;
            if (i >= 0) {
                if (i <= 127) mbuf_byte(b, (unsigned)i);
                else if (i <= 0xFF) { mbuf_byte(b, 0xCC); mbuf_byte(b, (unsigned)i); }
                else if (i <= 0xFFFF) { mbuf_byte(b, 0xCD); mbuf_be(b, (uint64_t)i, 2); }
                else if (i <= 0xFFFFFFFFLL) { mbuf_byte(b, 0xCE); mbuf_be(b, (uint64_t)i, 4); }
                else { mbuf_byte(b, 0xCF); mbuf_be(b, (uint64_t)i, 8); }
            } else {
                if (i >= -32) mbuf_byte(b, (unsigned)(i & 0xFF));
                else if (i >= -128) { mbuf_byte(b, 0xD0); mbuf_byte(b, (unsigned)(i & 0xFF)); }
                else if (i >= -32768) { mbuf_byte(b, 0xD1); mbuf_be(b, (uint64_t)i, 2); }
                else if (i >= -2147483648LL) { mbuf_byte(b, 0xD2); mbuf_be(b, (uint64_t)i, 4); }
                else { mbuf_byte(b, 0xD3); mbuf_be(b, (uint64_t)i, 8); }
            }
            return true;
        }
        uint64_t bits;
        memcpy(&bits, &d, 8);
        mbuf_byte(b, 0xCB);
        mbuf_be(b, bits, 8);
        return true;
    }
    if (is_str(v)) {
        Str *s = str_view(v);
        mp_str_head(b, s->len);
        mbuf_put(b, s->data, s->len);
        return true;
    }
    if (is_arr(v)) {
        Arr *a = as_arr(v);
        if (a->len < 16) mbuf_byte(b, (unsigned)(0x90 | a->len));
        else if (a->len <= 0xFFFF) { mbuf_byte(b, 0xDC); mbuf_be(b, a->len, 2); }
        else { mbuf_byte(b, 0xDD); mbuf_be(b, a->len, 4); }
        for (uint32_t i = 0; i < a->len; i++)
            if (!mp_encode(b, a->data[i])) return false;
        return true;
    }
    if (is_objmap(v)) {
        ObjMap *m = (ObjMap *)to_ptr(v);
        if (m->len < 16) mbuf_byte(b, (unsigned)(0x80 | m->len));
        else if (m->len <= 0xFFFF) { mbuf_byte(b, 0xDE); mbuf_be(b, m->len, 2); }
        else { mbuf_byte(b, 0xDF); mbuf_be(b, m->len, 4); }
        for (uint32_t i = 0; i < m->len; i++) {
            size_t klen = strlen(m->keys[i]);
            mp_str_head(b, klen);
            mbuf_put(b, m->keys[i], klen);
            if (!mp_encode(b, m->vals[i])) return false;
        }
        return true;
    }
    return false;
}

static bool mp_take(const unsigned char *in, size_t n, size_t *pos, int bytes, uint64_t *out) {
    if (*pos + (size_t)bytes > n) return false;
    uint64_t v = 0;
    for (int k = 0; k < bytes; k++) v = (v << 8) | in[*pos + (size_t)k];
    *pos += (size_t)bytes;
    *out = v;
    return true;
}

static Value mp_decode(const unsigned char *in, size_t n, size_t *pos, int depth) {
    if (depth > 64 || *pos >= n) {
        tandem_throw(tandem_error_new("msgpack.decode: the item is truncated or nested too deep"));
        return V_UNDEF;
    }
    unsigned b = in[(*pos)++];
    if (b <= 0x7F) return from_double((double)b);
    if (b >= 0xE0) return from_double((double)(int8_t)b);
    if ((b & 0xF0) == 0x80 || b == 0xDE || b == 0xDF) {
        uint64_t count = b & 0x0F;
        if (b == 0xDE && !mp_take(in, n, pos, 2, &count)) goto trunc;
        if (b == 0xDF && !mp_take(in, n, pos, 4, &count)) goto trunc;
        if (count > 100000000ULL) {
            tandem_throw(tandem_error_new("msgpack.decode: the map is too large"));
            return V_UNDEF;
        }
        Value obj = tandem_objmap_new();
        for (uint64_t i = 0; i < count; i++) {
            Value k = mp_decode(in, n, pos, depth + 1);
            Value v = mp_decode(in, n, pos, depth + 1);
            char key[64];
            if (is_str(k)) {
                Str *s = str_view(k);
                char *tmp = (char *)malloc(s->len + 1);
                if (!tmp) {
                    tandem_throw(tandem_error_new("msgpack: out of memory decoding"));
                    return V_UNDEF;
                }
                memcpy(tmp, s->data, s->len);
                tmp[s->len] = 0;
                tandem_objmap_set(obj, tmp, v);
                free(tmp);
            } else if (is_num(k)) {
                snprintf(key, sizeof key, "%g", to_double(k));
                tandem_objmap_set(obj, key, v);
            } else {
                tandem_objmap_set(obj, "null", v);
            }
        }
        return obj;
    }
    if ((b & 0xF0) == 0x90 || b == 0xDC || b == 0xDD) {
        uint64_t count = b & 0x0F;
        if (b == 0xDC && !mp_take(in, n, pos, 2, &count)) goto trunc;
        if (b == 0xDD && !mp_take(in, n, pos, 4, &count)) goto trunc;
        if (count > 100000000ULL) {
            tandem_throw(tandem_error_new("msgpack.decode: the array is too large"));
            return V_UNDEF;
        }
        Value arr = tandem_array_new((size_t)count);
        for (uint64_t i = 0; i < count; i++) {
            Value v = mp_decode(in, n, pos, depth + 1);
            tandem_array_push(arr, v);
        }
        return arr;
    }
    if ((b & 0xE0) == 0xA0 || b == 0xD9 || b == 0xDA || b == 0xDB || b == 0xC4 || b == 0xC5 ||
        b == 0xC6) {
        uint64_t len = b & 0x1F;
        if (b == 0xD9 || b == 0xC4) { if (!mp_take(in, n, pos, 1, &len)) goto trunc; }
        if (b == 0xDA || b == 0xC5) { if (!mp_take(in, n, pos, 2, &len)) goto trunc; }
        if (b == 0xDB || b == 0xC6) { if (!mp_take(in, n, pos, 4, &len)) goto trunc; }
        if (len > n - *pos) goto trunc;
        Value r = tandem_str_new((const char *)in + *pos, (size_t)len);
        *pos += (size_t)len;
        return r;
    }
    switch (b) {
    case 0xC0:
        return V_NULL;
    case 0xC2:
        return V_FALSE;
    case 0xC3:
        return V_TRUE;
    case 0xCC: {
        uint64_t v;
        if (!mp_take(in, n, pos, 1, &v)) goto trunc;
        return from_double((double)v);
    }
    case 0xCD: {
        uint64_t v;
        if (!mp_take(in, n, pos, 2, &v)) goto trunc;
        return from_double((double)v);
    }
    case 0xCE: {
        uint64_t v;
        if (!mp_take(in, n, pos, 4, &v)) goto trunc;
        return from_double((double)v);
    }
    case 0xCF: {
        uint64_t v;
        if (!mp_take(in, n, pos, 8, &v)) goto trunc;
        return from_double((double)v);
    }
    case 0xD0: {
        uint64_t v;
        if (!mp_take(in, n, pos, 1, &v)) goto trunc;
        return from_double((double)(int8_t)(v & 0xFF));
    }
    case 0xD1: {
        uint64_t v;
        if (!mp_take(in, n, pos, 2, &v)) goto trunc;
        return from_double((double)(int16_t)(v & 0xFFFF));
    }
    case 0xD2: {
        uint64_t v;
        if (!mp_take(in, n, pos, 4, &v)) goto trunc;
        return from_double((double)(int32_t)(v & 0xFFFFFFFF));
    }
    case 0xD3: {
        uint64_t v;
        if (!mp_take(in, n, pos, 8, &v)) goto trunc;
        return from_double((double)(int64_t)v);
    }
    case 0xCA: {
        uint64_t v;
        if (!mp_take(in, n, pos, 4, &v)) goto trunc;
        uint32_t bits = (uint32_t)v;
        float f;
        memcpy(&f, &bits, 4);
        return from_double((double)f);
    }
    case 0xCB: {
        uint64_t v;
        if (!mp_take(in, n, pos, 8, &v)) goto trunc;
        double d;
        memcpy(&d, &v, 8);
        return from_double(d);
    }
    default:
        tandem_throw(tandem_error_new("msgpack.decode: unknown type byte"));
        return V_UNDEF;
    }
trunc:
    tandem_throw(tandem_error_new("msgpack.decode: the item is truncated"));
    return V_UNDEF;
}

Value tandem_msgpack_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a1;
    (void)a2;
    if (id == M_MSGPACK_ENCODE) {
        MBuf b = {NULL, 0, 0, true};
        if (!mp_encode(&b, a0) || !b.ok) {
            free(b.data);
            tandem_throw(tandem_error_new("msgpack.encode: this value cannot be written"));
            return V_UNDEF;
        }
        Value r = tandem_str_new((const char *)b.data, b.len);
        free(b.data);
        return r;
    }
    if (id == M_MSGPACK_DECODE) {
        if (!is_str(a0)) {
            tandem_throw(tandem_error_new("Type error: msgpack.decode expects bytes"));
            return V_UNDEF;
        }
        Str *s = str_view(a0);
        size_t pos = 0;
        Value v = mp_decode((const unsigned char *)s->data, s->len, &pos, 0);
        if (pos != s->len) {
            tandem_throw(tandem_error_new("msgpack.decode: trailing bytes after the item"));
            return V_UNDEF;
        }
        return v;
    }
    tandem_throw(tandem_error_new("msgpack: unknown method"));
    return V_UNDEF;
}
