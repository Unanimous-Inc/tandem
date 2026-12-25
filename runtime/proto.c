// Protocol Buffers wire format, driven by a schema object.
//
// A message is a run of fields, each a varint key (field number << 3 | wire
// type) followed by the value in the wire type's form: 0 is a varint (the
// integers and the booleans), 1 is a 64-bit word (double, fixed64), 2 is a
// length-delimited run of bytes (strings, bytes, nested messages and repeated
// fields), 5 is a 32-bit word (float, fixed32).
//
// The schema is an object whose keys are the field names, in field order: a
// string type is a scalar field, `repeated ` before it makes the field
// repeatable, and a nested object is a message whose own keys are its fields.
// Encoding writes fields in schema order; decoding keeps the field numbers the
// schema names, ignores one it does not know, and answers the fields it does.
//
// Sign integrals are zigzag encoded (sint32, sint64); plain integers use the
// sign-extended varint the format defines.

#include "tandem.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    unsigned char *data;
    size_t len, cap;
    bool ok;
} PBuf;

static void pbuf_put(PBuf *b, const void *p, size_t n) {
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

static void pbuf_byte(PBuf *b, unsigned v) {
    unsigned char c = (unsigned char)v;
    pbuf_put(b, &c, 1);
}

static void pb_varint(PBuf *b, uint64_t v) {
    while (v >= 0x80) {
        pbuf_byte(b, (unsigned)(v | 0x80));
        v >>= 7;
    }
    pbuf_byte(b, (unsigned)v);
}

static int pb_field_type(const char *t, bool *repeated) {
    if (strncmp(t, "repeated ", 9) == 0) {
        *repeated = true;
        t += 9;
    }
    if (strcmp(t, "double") == 0 || strcmp(t, "fixed64") == 0) return 1;
    if (strcmp(t, "float") == 0 || strcmp(t, "fixed32") == 0) return 5;
    if (strcmp(t, "string") == 0 || strcmp(t, "bytes") == 0) return 2;
    if (strcmp(t, "int32") == 0 || strcmp(t, "int64") == 0 || strcmp(t, "uint32") == 0 ||
        strcmp(t, "uint64") == 0 || strcmp(t, "sint32") == 0 || strcmp(t, "sint64") == 0 ||
        strcmp(t, "bool") == 0)
        return 0;
    return -1;
}

static bool pb_encode(PBuf *b, Value v, Value schema);

static void pb_key(PBuf *b, uint32_t num, int wire) { pb_varint(b, ((uint64_t)num << 3) | (uint64_t)wire); }

static bool pb_scalar(PBuf *out, Value schema, const char *type, int wire, Value v);

static bool pb_encode_scalar(PBuf *b, const char *type, int wire, Value v) {
    if (wire == 0) {
        uint64_t u = 0;
        if (strcmp(type, "bool") == 0) {
            u = (v == V_TRUE) ? 1 : 0;
        } else if (is_num(v)) {
            double d = to_double(v);
            long long i = (long long)d;
            if (strcmp(type, "sint32") == 0 || strcmp(type, "sint64") == 0) {
                uint64_t z = ((uint64_t)i << 1) ^ (uint64_t)(i >> 63);
                u = z;
            } else {
                u = (uint64_t)i;
            }
        }
        pb_varint(b, u);
        return true;
    }
    if (wire == 1) {
        double d = is_num(v) ? to_double(v) : 0;
        uint64_t bits;
        if (strcmp(type, "fixed64") == 0) {
            bits = (uint64_t)(long long)d;
        } else {
            memcpy(&bits, &d, 8);
        }
        for (int k = 0; k < 8; k++) pbuf_byte(b, (unsigned)((bits >> (8 * k)) & 0xFF));
        return true;
    }
    if (wire == 5) {
        if (strcmp(type, "fixed32") == 0) {
            uint32_t u = is_num(v) ? (uint32_t)(long long)to_double(v) : 0;
            for (int k = 0; k < 4; k++) pbuf_byte(b, (unsigned)((u >> (8 * k)) & 0xFF));
        } else {
            float f = is_num(v) ? (float)to_double(v) : 0;
            uint32_t bits;
            memcpy(&bits, &f, 4);
            for (int k = 0; k < 4; k++) pbuf_byte(b, (unsigned)((bits >> (8 * k)) & 0xFF));
        }
        return true;
    }
    if (wire == 2) {
        if (!is_str(v)) {
            // A nested message is a schema object; so is a field whose
            // declared type is not a scalar string.
            return false;
        }
        Str *s = str_view(v);
        pb_varint(b, s->len);
        pbuf_put(b, s->data, s->len);
        return true;
    }
    return false;
}

static bool pb_scalar(PBuf *out, Value schema, const char *type, int wire, Value v) {
    (void)schema;
    return pb_encode_scalar(out, type, wire, v);
}

static bool pb_encode(PBuf *b, Value v, Value schema) {
    if (!is_objmap(schema) || !is_objmap(v)) return false;
    ObjMap *sm = (ObjMap *)to_ptr(schema);
    uint32_t *order = sm->len ? (uint32_t *)malloc((size_t)sm->len * sizeof(uint32_t)) : NULL;
    uint32_t n = order ? tandem_objmap_order(sm, order) : 0;
    for (uint32_t i = 0; i < sm->len; i++) {
        uint32_t idx = order && i < n ? order[i] : i;
        const char *name = sm->keys[idx];
        Value t = sm->vals[idx];
        Value fv = tandem_member_get_optional(v, name, 0, 0);
        if (t == V_UNDEF) continue;
        // An absent field is not written, and neither is a null.
        if (fv == V_UNDEF || fv == V_NULL) continue;
        if (is_objmap(t)) {
            // A nested message.
            PBuf sub = {NULL, 0, 0, true};
            if (!pb_encode(&sub, fv, t)) {
                free(sub.data);
                free(order);
                return false;
            }
            if (sub.len || is_objmap(fv)) {
                pb_key(b, i + 1, 2);
                pb_varint(b, sub.len);
                pbuf_put(b, sub.data, sub.len);
            }
            free(sub.data);
            continue;
        }
        if (!is_str(t)) continue;
        Str *ts = str_view(t);
        char type[64];
        size_t tl = ts->len < sizeof type - 1 ? ts->len : sizeof type - 1;
        memcpy(type, ts->data, tl);
        type[tl] = 0;
        bool repeated = false;
        int wire = pb_field_type(type, &repeated);
        if (wire < 0) {
            free(order);
            return false;
        }
        const char *base = type + (repeated ? 9 : 0);
        if (repeated) {
            if (!is_arr(fv)) {
                free(order);
                return false;
            }
            Arr *a = as_arr(fv);
            for (uint32_t k = 0; k < a->len; k++) {
                pb_key(b, i + 1, wire);
                if (!pb_scalar(b, schema, base, wire, a->data[k])) {
                    free(order);
                    return false;
                }
            }
        } else {
            pb_key(b, i + 1, wire);
            if (!pb_scalar(b, schema, base, wire, fv)) {
                free(order);
                return false;
            }
        }
    }
    free(order);
    return b->ok;
}

static bool pb_read_varint(const unsigned char *in, size_t n, size_t *pos, uint64_t *out) {
    uint64_t v = 0;
    int shift = 0;
    while (*pos < n) {
        unsigned c = in[(*pos)++];
        v |= (uint64_t)(c & 0x7F) << shift;
        if (!(c & 0x80)) {
            *out = v;
            return true;
        }
        shift += 7;
        if (shift > 63) return false;
    }
    return false;
}

static Value pb_decode(const unsigned char *in, size_t n, size_t *pos, size_t end, Value schema, int depth);

static Value pb_value(const unsigned char *in, size_t n, size_t *pos, const char *type, int wire) {
    if (wire == 0) {
        uint64_t u;
        if (!pb_read_varint(in, n, pos, &u)) {
            tandem_throw(tandem_error_new("proto.decode: a varint is truncated"));
            return V_UNDEF;
        }
        if (strcmp(type, "bool") == 0) return u ? V_TRUE : V_FALSE;
        if (strcmp(type, "sint32") == 0 || strcmp(type, "sint64") == 0) {
            int64_t i = (int64_t)((u >> 1) ^ (~(u & 1) + 1));
            return from_double((double)i);
        }
        return from_double((double)(int64_t)u);
    }
    if (wire == 1) {
        if (*pos + 8 > n) {
            tandem_throw(tandem_error_new("proto.decode: a 64-bit field is truncated"));
            return V_UNDEF;
        }
        uint64_t bits = 0;
        for (int k = 0; k < 8; k++) bits |= (uint64_t)in[*pos + (size_t)k] << (8 * k);
        *pos += 8;
        if (strcmp(type, "fixed64") == 0) return from_double((double)(int64_t)bits);
        double d;
        memcpy(&d, &bits, 8);
        return from_double(d);
    }
    if (wire == 5) {
        if (*pos + 4 > n) {
            tandem_throw(tandem_error_new("proto.decode: a 32-bit field is truncated"));
            return V_UNDEF;
        }
        uint32_t bits = 0;
        for (int k = 0; k < 4; k++) bits |= (uint32_t)in[*pos + (size_t)k] << (8 * k);
        *pos += 4;
        if (strcmp(type, "fixed32") == 0) return from_double((double)(int32_t)bits);
        float f;
        memcpy(&f, &bits, 4);
        return from_double((double)f);
    }
    if (wire == 2) {
        uint64_t len;
        if (!pb_read_varint(in, n, pos, &len) || len > n - *pos) {
            tandem_throw(tandem_error_new("proto.decode: a length-delimited field is truncated"));
            return V_UNDEF;
        }
        Value s = tandem_str_new((const char *)in + *pos, (size_t)len);
        *pos += (size_t)len;
        return s;
    }
    tandem_throw(tandem_error_new("proto.decode: unknown wire type"));
    return V_UNDEF;
}

static Value pb_decode(const unsigned char *in, size_t n, size_t *pos, size_t end, Value schema, int depth) {
    if (depth > 64) {
        tandem_throw(tandem_error_new("proto.decode: the message is nested too deep"));
        return V_UNDEF;
    }
    ObjMap *sm = (ObjMap *)to_ptr(schema);
    uint32_t *order = sm->len ? (uint32_t *)malloc((size_t)sm->len * sizeof(uint32_t)) : NULL;
    uint32_t on = order ? tandem_objmap_order(sm, order) : 0;
    Value out = tandem_objmap_new();
    while (*pos < end) {
        uint64_t key;
        if (!pb_read_varint(in, end, pos, &key)) {
            tandem_throw(tandem_error_new("proto.decode: a field key is truncated"));
            return V_UNDEF;
        }
        uint32_t num = (uint32_t)(key >> 3);
        int wire = (int)(key & 7);
        // Find the field by number in schema order.
        const char *name = NULL;
        Value t = V_UNDEF;
        for (uint32_t i = 0; i < sm->len; i++) {
            uint32_t idx = order && i < on ? order[i] : i;
            if (i + 1 == num) {
                name = sm->keys[idx];
                t = sm->vals[idx];
                break;
            }
        }
        if (!name) {
            // A field the schema does not name: skip its value by the wire type.
            if (wire == 0) {
                uint64_t skip;
                if (!pb_read_varint(in, end, pos, &skip)) goto bad;
            } else if (wire == 1) {
                if (*pos + 8 > end) goto bad;
                *pos += 8;
            } else if (wire == 5) {
                if (*pos + 4 > end) goto bad;
                *pos += 4;
            } else if (wire == 2) {
                uint64_t len;
                if (!pb_read_varint(in, end, pos, &len) || len > end - *pos) goto bad;
                *pos += (size_t)len;
            } else goto bad;
            continue;
        }
        if (is_objmap(t)) {
            uint64_t len;
            if (!pb_read_varint(in, end, pos, &len) || len > end - *pos) goto bad;
            size_t sub_end = *pos + (size_t)len;
            Value sub = pb_decode(in, n, pos, sub_end, t, depth + 1);
            if (!sub) goto bad;
            tandem_objmap_set(out, name, sub);
            continue;
        }
        char type[64];
        Str *ts = str_view(t);
        size_t tl = ts->len < sizeof type - 1 ? ts->len : sizeof type - 1;
        memcpy(type, ts->data, tl);
        type[tl] = 0;
        bool repeated = false;
        int want = pb_field_type(type, &repeated);
        if (want < 0) goto bad;
        const char *base = type + (repeated ? 9 : 0);
        (void)want;
        Value v = pb_value(in, n, pos, base, wire);
        if (!v) goto bad;
        if (repeated) {
            Value arr = tandem_member_get_optional(out, name, 0, 0);
            if (!is_arr(arr)) {
                arr = tandem_array_new(4);
                tandem_objmap_set(out, name, arr);
            }
            tandem_array_push(arr, v);
        } else {
            tandem_objmap_set(out, name, v);
        }
    }
    free(order);
    return out;
bad:
    free(order);
    tandem_throw(tandem_error_new("proto.decode: the message is malformed"));
    return V_UNDEF;
}

Value tandem_proto_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a2;
    if (id == M_PROTO_ENCODE) {
        if (!is_objmap(a0) || !is_objmap(a1)) {
            tandem_throw(tandem_error_new("Type error: proto.encode expects a value and a schema object"));
            return V_UNDEF;
        }
        PBuf b = {NULL, 0, 0, true};
        if (!pb_encode(&b, a0, a1) || !b.ok) {
            free(b.data);
            tandem_throw(tandem_error_new("proto.encode: the value does not match the schema"));
            return V_UNDEF;
        }
        Value r = tandem_str_new((const char *)b.data, b.len);
        free(b.data);
        return r;
    }
    if (id == M_PROTO_DECODE) {
        if (!is_str(a0) || !is_objmap(a1)) {
            tandem_throw(tandem_error_new("Type error: proto.decode expects bytes and a schema object"));
            return V_UNDEF;
        }
        Str *s = str_view(a0);
        size_t pos = 0;
        return pb_decode((const unsigned char *)s->data, s->len, &pos, s->len, a1, 0);
    }
    tandem_throw(tandem_error_new("proto: unknown method"));
    return V_UNDEF;
}
