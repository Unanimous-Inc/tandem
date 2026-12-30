// CBOR (RFC 8949): the Tandem value model written as one binary item.
//
// Every item begins with a major type in the top three bits and an argument in
// the low five: 0 unsigned integer, 1 negative integer, 2 byte string, 3 text
// string, 4 array, 5 map, 7 simple values and floats. An argument below 24 is
// the value itself; 24, 25, 26 and 27 say the argument follows in 1, 2, 4 or 8
// bytes.
//
// A number that is a whole number in range is written as an integer (major 0
// or 1), anything else as a float64 (0xfb) so no precision is lost. Strings
// are text strings, arrays are major 4, objects are major 5 with their keys as
// text strings. Reading accepts both string kinds and the half, single and
// double floats, so a document from any encoder decodes.

#include "tandem.h"

Value tdm_export_rt_cbor_cbor_encode(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_cbor_cbor_decode(Value, int, Value, Value, Value, Value, Value, Value);
int64_t tdm_rt_cbor_load(void);

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    unsigned char *data;
    size_t len, cap;
    bool ok;
} CBuf;

static void cbuf_put(CBuf *b, const void *p, size_t n) {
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

static void cbuf_head(CBuf *b, unsigned major, uint64_t arg) {
    unsigned char h[9];
    unsigned char m = (unsigned char)(major << 5);
    if (arg < 24) {
        h[0] = (unsigned char)(m | arg);
        cbuf_put(b, h, 1);
    } else if (arg <= 0xFF) {
        h[0] = (unsigned char)(m | 24);
        h[1] = (unsigned char)arg;
        cbuf_put(b, h, 2);
    } else if (arg <= 0xFFFF) {
        h[0] = (unsigned char)(m | 25);
        h[1] = (unsigned char)(arg >> 8);
        h[2] = (unsigned char)arg;
        cbuf_put(b, h, 3);
    } else if (arg <= 0xFFFFFFFFu) {
        h[0] = (unsigned char)(m | 26);
        for (int k = 0; k < 4; k++) h[1 + k] = (unsigned char)(arg >> (24 - 8 * k));
        cbuf_put(b, h, 5);
    } else {
        h[0] = (unsigned char)(m | 27);
        for (int k = 0; k < 8; k++) h[1 + k] = (unsigned char)(arg >> (56 - 8 * k));
        cbuf_put(b, h, 9);
    }
}

static bool cbor_encode(CBuf *b, Value v);

static bool cbor_encode(CBuf *b, Value v) {
    if (v == V_TRUE) {
        unsigned char c = 0xF5;
        cbuf_put(b, &c, 1);
        return true;
    }
    if (v == V_FALSE) {
        unsigned char c = 0xF4;
        cbuf_put(b, &c, 1);
        return true;
    }
    if (v == V_UNDEF) {
        unsigned char c = 0xF7;
        cbuf_put(b, &c, 1);
        return true;
    }
    if (v == V_NULL) {
        unsigned char c = 0xF6;
        cbuf_put(b, &c, 1);
        return true;
    }
    if (is_num(v)) {
        double d = to_double(v);
        if (d >= 0 && d < 18446744073709551616.0 && floor(d) == d) {
            cbuf_head(b, 0, (uint64_t)d);
            return true;
        }
        if (d < 0 && d >= -18446744073709551616.0) {
            double a = -1 - d;
            if (floor(a) == a && a < 18446744073709551616.0) {
                cbuf_head(b, 1, (uint64_t)a);
                return true;
            }
        }
        unsigned char h[9];
        h[0] = 0xFB;
        uint64_t bits;
        memcpy(&bits, &d, 8);
        for (int k = 0; k < 8; k++) h[1 + k] = (unsigned char)(bits >> (56 - 8 * k));
        cbuf_put(b, h, 9);
        return true;
    }
    if (is_str(v)) {
        Str *s = str_view(v);
        cbuf_head(b, 3, s->len);
        cbuf_put(b, s->data, s->len);
        return true;
    }
    if (is_arr(v)) {
        Arr *a = as_arr(v);
        cbuf_head(b, 4, a->len);
        for (uint32_t i = 0; i < a->len; i++)
            if (!cbor_encode(b, a->data[i])) return false;
        return true;
    }
    if (is_objmap(v)) {
        ObjMap *m = (ObjMap *)to_ptr(v);
        cbuf_head(b, 5, m->len);
        for (uint32_t i = 0; i < m->len; i++) {
            size_t klen = strlen(m->keys[i]);
            cbuf_head(b, 3, klen);
            cbuf_put(b, m->keys[i], klen);
            if (!cbor_encode(b, m->vals[i])) return false;
        }
        return true;
    }
    return false;
}

static Value cbor_decode(const unsigned char *in, size_t n, size_t *pos, int depth);

static bool cbor_arg(const unsigned char *in, size_t n, size_t *pos, unsigned ai, uint64_t *out) {
    if (ai < 24) {
        *out = ai;
        return true;
    }
    int extra = ai == 24 ? 1 : ai == 25 ? 2 : ai == 26 ? 4 : ai == 27 ? 8 : 0;
    if (!extra || *pos + (size_t)extra > n) return false;
    uint64_t v = 0;
    for (int k = 0; k < extra; k++) v = (v << 8) | in[*pos + (size_t)k];
    *pos += (size_t)extra;
    *out = v;
    return true;
}

static Value cbor_decode(const unsigned char *in, size_t n, size_t *pos, int depth) {
    if (depth > 64 || *pos >= n) {
        tandem_throw(tandem_error_new("cbor.decode: the item is truncated or nested too deep"));
        return V_UNDEF;
    }
    unsigned char ib = in[(*pos)++];
    unsigned major = ib >> 5;
    unsigned ai = ib & 31;
    uint64_t arg = 0;
    if (major == 7) {
        if (ai == 20) return V_FALSE;
        if (ai == 21) return V_TRUE;
        if (ai == 22) return V_NULL;
        if (ai == 23) return V_UNDEF;
        if (ai == 25 || ai == 26 || ai == 27) {
            int extra = ai == 25 ? 2 : ai == 26 ? 4 : 8;
            if (*pos + (size_t)extra > n) {
                tandem_throw(tandem_error_new("cbor.decode: the float is truncated"));
                return V_UNDEF;
            }
            double d = 0;
            if (ai == 25) {
                uint16_t h = (uint16_t)((in[*pos] << 8) | in[*pos + 1]);
                int sign = (h >> 15) & 1, exp = (h >> 10) & 31, mant = h & 1023;
                double v;
                if (exp == 0) v = (double)mant / 1024.0 * (1.0 / 16384.0);
                else if (exp == 31) v = mant ? NAN : INFINITY;
                else v = (1.0 + (double)mant / 1024.0) * (double)(1ULL << exp) / 16384.0;
                d = sign ? -v : v;
            } else if (ai == 26) {
                uint32_t bits = (uint32_t)((in[*pos] << 24) | (in[*pos + 1] << 16) | (in[*pos + 2] << 8) | in[*pos + 3]);
                float f;
                memcpy(&f, &bits, 4);
                d = (double)f;
            } else {
                uint64_t bits = 0;
                for (int k = 0; k < 8; k++) bits = (bits << 8) | in[*pos + (size_t)k];
                memcpy(&d, &bits, 8);
            }
            *pos += (size_t)extra;
            return from_double(d);
        }
        tandem_throw(tandem_error_new("cbor.decode: unknown simple value"));
        return V_UNDEF;
    }
    if (!cbor_arg(in, n, pos, ai, &arg)) {
        tandem_throw(tandem_error_new("cbor.decode: the argument is truncated"));
        return V_UNDEF;
    }
    switch (major) {
    case 0:
        return from_double((double)arg);
    case 1:
        return from_double(-1.0 - (double)arg);
    case 2:
    case 3: {
        if (arg > n - *pos) {
            tandem_throw(tandem_error_new("cbor.decode: the string is truncated"));
            return V_UNDEF;
        }
        Value r = tandem_str_new((const char *)in + *pos, (size_t)arg);
        *pos += (size_t)arg;
        return r;
    }
    case 4: {
        if (arg > 100000000ULL) {
            tandem_throw(tandem_error_new("cbor.decode: the array is too large"));
            return V_UNDEF;
        }
        Value arr = tandem_array_new((size_t)arg);
        for (uint64_t i = 0; i < arg; i++) {
            Value v = cbor_decode(in, n, pos, depth + 1);
            tandem_array_push(arr, v);
        }
        return arr;
    }
    case 5: {
        if (arg > 100000000ULL) {
            tandem_throw(tandem_error_new("cbor.decode: the map is too large"));
            return V_UNDEF;
        }
        Value obj = tandem_objmap_new();
        for (uint64_t i = 0; i < arg; i++) {
            Value k = cbor_decode(in, n, pos, depth + 1);
            Value v = cbor_decode(in, n, pos, depth + 1);
            char key[64];
            const char *ks;
            if (is_str(k)) {
                Str *s = str_view(k);
                char *tmp = (char *)malloc(s->len + 1);
                if (!tmp) {
                    tandem_throw(tandem_error_new("cbor: out of memory decoding"));
                    return V_UNDEF;
                }
                memcpy(tmp, s->data, s->len);
                tmp[s->len] = 0;
                tandem_objmap_set(obj, tmp, v);
                free(tmp);
            } else if (is_num(k)) {
                snprintf(key, sizeof key, "%g", to_double(k));
                ks = key;
                tandem_objmap_set(obj, ks, v);
            } else {
                tandem_objmap_set(obj, "null", v);
            }
        }
        return obj;
    }
    default:
        tandem_throw(tandem_error_new("cbor.decode: unknown major type"));
        return V_UNDEF;
    }
}

Value tandem_cbor_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a1;
    (void)a2;
    if (!tandem_tdm_c_twin() && (id == M_CBOR_ENCODE || id == M_CBOR_DECODE)) {
        tdm_rt_cbor_load();
        if (id == M_CBOR_ENCODE) {
            tandem_tdm_log("cbor encode");
            return tdm_export_rt_cbor_cbor_encode(V_UNDEF, 1, a0, V_UNDEF, V_UNDEF,
                                                  V_UNDEF, V_UNDEF, V_UNDEF);
        }
        tandem_tdm_log("cbor decode");
        return tdm_export_rt_cbor_cbor_decode(V_UNDEF, 1, a0, V_UNDEF, V_UNDEF,
                                              V_UNDEF, V_UNDEF, V_UNDEF);
    }
    if (id == M_CBOR_ENCODE) {
        CBuf b = {NULL, 0, 0, true};
        if (!cbor_encode(&b, a0) || !b.ok) {
            free(b.data);
            tandem_throw(tandem_error_new("cbor.encode: this value cannot be written"));
            return V_UNDEF;
        }
        Value r = tandem_str_new((const char *)b.data, b.len);
        free(b.data);
        return r;
    }
    if (id == M_CBOR_DECODE) {
        if (!is_str(a0)) {
            tandem_throw(tandem_error_new("Type error: cbor.decode expects bytes"));
            return V_UNDEF;
        }
        Str *s = str_view(a0);
        size_t pos = 0;
        Value v = cbor_decode((const unsigned char *)s->data, s->len, &pos, 0);
        if (pos != s->len) {
            tandem_throw(tandem_error_new("cbor.decode: trailing bytes after the item"));
            return V_UNDEF;
        }
        return v;
    }
    tandem_throw(tandem_error_new("cbor: unknown method"));
    return V_UNDEF;
}
