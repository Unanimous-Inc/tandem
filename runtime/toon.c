// TOON (Token-Oriented Object Notation), spec 4.4, read into the value model
// a program already walks and written back out.
//
// TOON encodes the JSON data model: objects become indented `key: value` lines,
// arrays declare their length once in a bracketed header (with the active
// delimiter and, for uniform objects, the field list), and primitives are
// quoted only when the format would otherwise misread them. The codec follows
// the specification's canonical encodings: tabular arrays of uniform objects,
// nested field groups, keyed tabular objects, inline primitive arrays, list
// form for mixed or nested arrays, comma/tab/pipe delimiters, quoted strings
// and keys, and the §7.1 escape set.
//
// Stringify options: { indent: number (default 2), delimiter: "," | "\t" | "|" }.
// Parse options: { indent: number (default 2) }. The decoder is strict: count,
// width, indentation, duplicate-key and syntax errors throw, as §14 requires.
// Numbers are IEEE doubles; a token outside that domain decodes to the nearest
// double per the documented out-of-range policy.

#include "tandem.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TOON_MAX_DEPTH 64

// ---- output buffer -------------------------------------------------------

typedef struct {
    char *data;
    size_t len, cap;
    bool ok;
    bool too_deep;
} ToonOut;

static void toon_put(ToonOut *o, const char *p, size_t n) {
    if (!o->ok) return;
    if (o->len + n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap : 256;
        while (cap < o->len + n + 1) cap *= 2;
        char *d = (char *)realloc(o->data, cap);
        if (!d) {
            o->ok = false;
            return;
        }
        o->data = d;
        o->cap = cap;
    }
    if (n) memcpy(o->data + o->len, p, n);
    o->len += n;
    o->data[o->len] = 0;
}

static void toon_putc(ToonOut *o, char c) { toon_put(o, &c, 1); }

static void toon_spaces(ToonOut *o, int n) {
    for (int i = 0; i < n; i++) toon_putc(o, ' ');
}

static void toon_fail(const char *msg) {
    if (tandem_exception_flag) return;
    char buf[256];
    snprintf(buf, sizeof buf, "toon: %s", msg);
    tandem_throw(tandem_error_new(buf));
}

// ---- value helpers -------------------------------------------------------

static bool toon_prim(Value v) { return is_num(v) || is_imm(v) || is_str(v); }

static bool toon_has(ObjMap *m, const char *key, size_t klen, Value *out) {
    for (uint32_t i = 0; i < m->len; i++) {
        size_t kl = strlen(m->keys[i]);
        if (kl == klen && memcmp(m->keys[i], key, klen) == 0) {
            if (out) *out = m->vals[i];
            return true;
        }
    }
    return false;
}

static uint32_t *toon_order(ObjMap *m) {
    uint32_t *order = (uint32_t *)malloc((m->len ? m->len : 1) * sizeof(uint32_t));
    if (!order) return NULL;
    uint32_t n = tandem_objmap_order(m, order);
    for (uint32_t i = n; i < m->len; i++) order[i] = i;
    return order;
}

static const char *toon_key_at(ObjMap *m, const uint32_t *order, uint32_t pos) {
    return m->keys[order[pos]];
}

// ---- stringify: primitives ----------------------------------------------

static bool toon_digit(char c) { return c >= '0' && c <= '9'; }

// §7.2's numeric-like pattern: [+-]?[0-9]+(?:\.[0-9]+)?(?:e[+-]?[0-9]+)? (case-insensitive).
static bool toon_numeric_like(const char *s, size_t n) {
    size_t i = 0;
    if (i < n && (s[i] == '+' || s[i] == '-')) i++;
    size_t d0 = i;
    while (i < n && toon_digit(s[i])) i++;
    if (i == d0) return false;
    if (i < n && s[i] == '.') {
        i++;
        size_t d1 = i;
        while (i < n && toon_digit(s[i])) i++;
        if (i == d1) return false;
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < n && (s[i] == '+' || s[i] == '-')) i++;
        size_t d2 = i;
        while (i < n && toon_digit(s[i])) i++;
        if (i == d2) return false;
    }
    return i == n;
}

static bool toon_str_needs_quote(const char *s, size_t n, char delim, bool root) {
    if (n == 0) return true;
    if (s[0] == ' ' || s[0] == '\t' || s[n - 1] == ' ' || s[n - 1] == '\t') return true;
    if ((n == 4 && memcmp(s, "true", 4) == 0) ||
        (n == 5 && memcmp(s, "false", 5) == 0) ||
        (n == 4 && memcmp(s, "null", 4) == 0))
        return true;
    if (toon_numeric_like(s, n)) return true;
    if (s[0] == '-' || s[0] == '#') return true;
    if (root && n >= 3 && (unsigned char)s[0] == 0xEF &&
        (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF)
        return true;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20) return true;
        if (c == ':' || c == '"' || c == '\\') return true;
        if (c == '[' || c == ']' || c == '{' || c == '}') return true;
        if (delim && (char)c == delim) return true;
    }
    return false;
}

static void toon_escape(ToonOut *o, const char *s, size_t n) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '\\': toon_put(o, "\\\\", 2); break;
            case '"': toon_put(o, "\\\"", 2); break;
            case '\n': toon_put(o, "\\n", 2); break;
            case '\r': toon_put(o, "\\r", 2); break;
            case '\t': toon_put(o, "\\t", 2); break;
            default:
                if (c < 0x20) {
                    char esc[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 0x0f]};
                    toon_put(o, esc, 6);
                } else {
                    toon_putc(o, (char)c);
                }
        }
    }
}

static void toon_quoted(ToonOut *o, const char *s, size_t n) {
    toon_putc(o, '"');
    toon_escape(o, s, n);
    toon_putc(o, '"');
}

static bool toon_key_plain(const char *s, size_t n) {
    if (n == 0) return false;
    char c = s[0];
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_')) return false;
    for (size_t i = 1; i < n; i++) {
        c = s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || toon_digit(c) ||
              c == '_' || c == '.'))
            return false;
    }
    return true;
}

static void toon_key_out(ToonOut *o, const char *s, size_t n) {
    if (toon_key_plain(s, n))
        toon_put(o, s, n);
    else
        toon_quoted(o, s, n);
}

static void toon_num_out(ToonOut *o, double d) {
    if (d != d || d == (double)INFINITY || d == -(double)INFINITY) {
        toon_put(o, "null", 4);
        return;
    }
    char buf[64];
    tandem_format_double(d, buf, sizeof buf);
    toon_put(o, buf, strlen(buf));
}

static void toon_prim_out(ToonOut *o, Value v, char delim, bool root) {
    if (is_num(v)) {
        toon_num_out(o, to_double(v));
    } else if (is_imm(v)) {
        uint32_t code = imm_code(v);
        if (code == 1)
            toon_put(o, "true", 4);
        else if (code == 0)
            toon_put(o, "false", 5);
        else
            toon_put(o, "null", 4);
    } else if (is_str(v)) {
        Str *s = str_view(v);
        if (toon_str_needs_quote(s->data, s->len, delim, root))
            toon_quoted(o, s->data, s->len);
        else
            toon_put(o, s->data, s->len);
    } else {
        toon_put(o, "null", 4);
    }
}

// ---- stringify: tabular field trees -------------------------------------

typedef struct ToonField {
    char *name;
    size_t nlen;
    bool group;
    struct ToonField *subs;
    uint32_t nsubs;
} ToonField;

static void toon_fields_free(ToonField *fields, uint32_t n) {
    if (!fields) return;
    for (uint32_t i = 0; i < n; i++) {
        free(fields[i].name);
        if (fields[i].group) toon_fields_free(fields[i].subs, fields[i].nsubs);
    }
    free(fields);
}

// The header's field tree for `nobjs` objects whose first is `first`: every
// object has the same key set, and every column is uniform-primitive or
// nested-uniform (§9.3). Returns false when the shape is not tabular.
static bool toon_build_fields(Value first, Value *objs, uint32_t nobjs,
                              ToonField **out, uint32_t *nout, int depth) {
    if (depth > TOON_MAX_DEPTH || !is_objmap(first)) return false;
    ObjMap *fm = (ObjMap *)to_ptr(first);
    uint32_t nk = fm->len;
    if (nk == 0) return false;
    uint32_t *order = toon_order(fm);
    if (!order) return false;
    ToonField *fields = (ToonField *)calloc(nk, sizeof(ToonField));
    if (!fields) {
        free(order);
        return false;
    }
    uint32_t made = 0;
    bool ok = true;
    for (uint32_t i = 0; i < nk && ok; i++) {
        const char *key = toon_key_at(fm, order, i);
        size_t klen = strlen(key);
        Value *col = (Value *)malloc((nobjs ? nobjs : 1) * sizeof(Value));
        if (!col) {
            ok = false;
            break;
        }
        for (uint32_t j = 0; j < nobjs; j++) {
            if (!is_objmap(objs[j])) {
                ok = false;
                break;
            }
            ObjMap *om = (ObjMap *)to_ptr(objs[j]);
            if (om->len != nk || !toon_has(om, key, klen, &col[j])) {
                ok = false;
                break;
            }
        }
        if (!ok) {
            free(col);
            break;
        }
        bool allprim = true;
        for (uint32_t j = 0; j < nobjs; j++) {
            if (!toon_prim(col[j])) {
                allprim = false;
                break;
            }
        }
        ToonField *f = &fields[made];
        f->name = (char *)malloc(klen + 1);
        if (!f->name) {
            free(col);
            ok = false;
            break;
        }
        memcpy(f->name, key, klen);
        f->name[klen] = 0;
        f->nlen = klen;
        made++;
        if (!allprim) {
            bool allobj = true;
            for (uint32_t j = 0; j < nobjs; j++)
                if (!is_objmap(col[j]) || ((ObjMap *)to_ptr(col[j]))->len == 0) {
                    allobj = false;
                    break;
                }
            if (!allobj) {
                ok = false;
                free(col);
                break;
            }
            ToonField *subs = NULL;
            uint32_t nsubs = 0;
            if (!toon_build_fields(col[0], col, nobjs, &subs, &nsubs, depth + 1)) {
                ok = false;
                free(col);
                break;
            }
            f->group = true;
            f->subs = subs;
            f->nsubs = nsubs;
        }
        free(col);
    }
    free(order);
    if (!ok) {
        toon_fields_free(fields, made);
        return false;
    }
    *out = fields;
    *nout = nk;
    return true;
}

static uint32_t toon_leaf_count(ToonField *fields, uint32_t n) {
    uint32_t total = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (fields[i].group)
            total += toon_leaf_count(fields[i].subs, fields[i].nsubs);
        else
            total++;
    }
    return total;
}

static void toon_fields_header(ToonOut *o, ToonField *fields, uint32_t n, char delim) {
    toon_putc(o, '{');
    for (uint32_t i = 0; i < n; i++) {
        if (i) toon_putc(o, delim);
        toon_key_out(o, fields[i].name, fields[i].nlen);
        if (fields[i].group)
            toon_fields_header(o, fields[i].subs, fields[i].nsubs, delim);
    }
    toon_putc(o, '}');
}

static void toon_cells_out(ToonOut *o, ToonField *fields, uint32_t n, Value obj,
                           char delim, bool *first) {
    ObjMap *m = (ObjMap *)to_ptr(obj);
    for (uint32_t i = 0; i < n; i++) {
        Value v = V_UNDEF;
        toon_has(m, fields[i].name, fields[i].nlen, &v);
        if (fields[i].group) {
            toon_cells_out(o, fields[i].subs, fields[i].nsubs, v, delim, first);
        } else {
            if (!*first) toon_putc(o, delim);
            *first = false;
            toon_prim_out(o, v, delim, false);
        }
    }
}

static void toon_row_out(ToonOut *o, ToonField *fields, uint32_t n, Value obj, char delim) {
    bool first = true;
    toon_cells_out(o, fields, n, obj, delim, &first);
}

static void toon_delim_sym(ToonOut *o, char delim) {
    if (delim == '\t' || delim == '|') toon_putc(o, delim);
}

static bool toon_array_all_prim(Arr *a) {
    for (uint32_t i = 0; i < a->len; i++)
        if (!toon_prim(a->data[i])) return false;
    return true;
}

// ---- stringify: object, array and list emission -------------------------

static void toon_emit_field(ToonOut *o, const char *key, size_t klen, Value v,
                            int depth, int indent, char delim, bool on_hyphen);

static void toon_emit_inline_values(ToonOut *o, Arr *a, char delim) {
    for (uint32_t i = 0; i < a->len; i++) {
        if (i) toon_putc(o, delim);
        toon_prim_out(o, a->data[i], delim, false);
    }
}

static void toon_emit_list_items(ToonOut *o, Arr *a, int depth, int indent, char delim);

static void toon_emit_item(ToonOut *o, Value v, int depth, int indent, char delim) {
    if (depth > TOON_MAX_DEPTH) {
        o->ok = false;
        o->too_deep = true;
        return;
    }
    toon_spaces(o, depth * indent);
    if (is_arr(v)) {
        Arr *a = as_arr(v);
        toon_put(o, "- [", 3);
        char buf[32];
        int bl = snprintf(buf, sizeof buf, "%u", a->len);
        toon_put(o, buf, (size_t)bl);
        toon_delim_sym(o, delim);
        if (a->len == 0) {
            toon_put(o, "]:\n", 3);
        } else if (toon_array_all_prim(a)) {
            toon_put(o, "]: ", 3);
            toon_emit_inline_values(o, a, delim);
            toon_putc(o, '\n');
        } else {
            toon_put(o, "]:\n", 3);
            toon_emit_list_items(o, a, depth + 1, indent, delim);
        }
        return;
    }
    if (is_objmap(v)) {
        ObjMap *m = (ObjMap *)to_ptr(v);
        if (m->len == 0) {
            toon_put(o, "-\n", 2);
            return;
        }
        uint32_t *order = toon_order(m);
        if (!order) {
            o->ok = false;
            return;
        }
        toon_put(o, "- ", 2);
        const char *k0 = toon_key_at(m, order, 0);
        toon_emit_field(o, k0, strlen(k0), m->vals[order[0]], depth + 1, indent, delim, true);
        for (uint32_t i = 1; i < m->len; i++) {
            const char *k = toon_key_at(m, order, i);
            toon_emit_field(o, k, strlen(k), m->vals[order[i]], depth + 1, indent, delim, false);
        }
        free(order);
        return;
    }
    toon_put(o, "- ", 2);
    toon_prim_out(o, v, delim, false);
    toon_putc(o, '\n');
}

static void toon_emit_list_items(ToonOut *o, Arr *a, int depth, int indent, char delim) {
    for (uint32_t i = 0; i < a->len; i++) toon_emit_item(o, a->data[i], depth, indent, delim);
}

static void toon_emit_entry_rows(ToonOut *o, ObjMap *m, ToonField *fields, uint32_t nf,
                                 int depth, int indent, char delim) {
    uint32_t *order = toon_order(m);
    if (!order) {
        o->ok = false;
        return;
    }
    for (uint32_t i = 0; i < m->len; i++) {
        toon_spaces(o, depth * indent);
        const char *k = toon_key_at(m, order, i);
        toon_key_out(o, k, strlen(k));
        toon_put(o, ": ", 2);
        toon_row_out(o, fields, nf, m->vals[order[i]], delim);
        toon_putc(o, '\n');
    }
    free(order);
}

static void toon_emit_header(ToonOut *o, const char *key, size_t klen, bool keyed,
                             uint32_t count, ToonField *fields, uint32_t nf,
                             bool has_fields, char delim) {
    if (key) toon_key_out(o, key, klen);
    toon_putc(o, '[');
    char buf[32];
    int bl = snprintf(buf, sizeof buf, "%u", count);
    toon_put(o, buf, (size_t)bl);
    if (keyed) toon_putc(o, ':');
    toon_delim_sym(o, delim);
    toon_putc(o, ']');
    if (has_fields) toon_fields_header(o, fields, nf, delim);
    toon_putc(o, ':');
}

static void toon_emit_field(ToonOut *o, const char *key, size_t klen, Value v,
                            int depth, int indent, char delim, bool on_hyphen) {
    if (depth > TOON_MAX_DEPTH) {
        o->ok = false;
        o->too_deep = true;
        return;
    }
    if (!on_hyphen) toon_spaces(o, depth * indent);
    if (is_arr(v)) {
        Arr *a = as_arr(v);
        if (a->len == 0) {
            toon_key_out(o, key, klen);
            toon_put(o, ": []\n", 5);
            return;
        }
        if (toon_array_all_prim(a)) {
            toon_emit_header(o, key, klen, false, a->len, NULL, 0, false, delim);
            toon_putc(o, ' ');
            toon_emit_inline_values(o, a, delim);
            toon_putc(o, '\n');
            return;
        }
        ToonField *fields = NULL;
        uint32_t nf = 0;
        if (is_objmap(a->data[0]) &&
            toon_build_fields(a->data[0], a->data, a->len, &fields, &nf, 0)) {
            toon_emit_header(o, key, klen, false, a->len, fields, nf, true, delim);
            toon_putc(o, '\n');
            for (uint32_t i = 0; i < a->len; i++) {
                toon_spaces(o, (depth + 1) * indent);
                toon_row_out(o, fields, nf, a->data[i], delim);
                toon_putc(o, '\n');
            }
            toon_fields_free(fields, nf);
            return;
        }
        toon_emit_header(o, key, klen, false, a->len, NULL, 0, false, delim);
        toon_putc(o, '\n');
        toon_emit_list_items(o, a, depth + 1, indent, delim);
        return;
    }
    if (is_objmap(v)) {
        ObjMap *m = (ObjMap *)to_ptr(v);
        if (m->len == 0) {
            toon_key_out(o, key, klen);
            toon_put(o, ":\n", 2);
            return;
        }
        if (m->len >= 2) {
            uint32_t *order = toon_order(m);
            Value *vals = NULL;
            bool allobj = order != NULL;
            if (allobj) {
                vals = (Value *)malloc(m->len * sizeof(Value));
                if (!vals) allobj = false;
            }
            for (uint32_t i = 0; allobj && i < m->len; i++) {
                Value ev = m->vals[order[i]];
                if (!is_objmap(ev) || ((ObjMap *)to_ptr(ev))->len == 0)
                    allobj = false;
                else
                    vals[i] = ev;
            }
            ToonField *fields = NULL;
            uint32_t nf = 0;
            if (allobj && toon_build_fields(vals[0], vals, m->len, &fields, &nf, 0)) {
                toon_emit_header(o, key, klen, true, m->len, fields, nf, true, delim);
                toon_putc(o, '\n');
                toon_emit_entry_rows(o, m, fields, nf, depth + 1, indent, delim);
                toon_fields_free(fields, nf);
                free(vals);
                free(order);
                return;
            }
            free(vals);
            free(order);
        }
        toon_key_out(o, key, klen);
        toon_put(o, ":\n", 2);
        uint32_t *order = toon_order(m);
        if (!order) {
            o->ok = false;
            return;
        }
        for (uint32_t i = 0; i < m->len; i++) {
            const char *k = toon_key_at(m, order, i);
            toon_emit_field(o, k, strlen(k), m->vals[order[i]], depth + 1, indent, delim, false);
        }
        free(order);
        return;
    }
    toon_key_out(o, key, klen);
    toon_put(o, ": ", 2);
    toon_prim_out(o, v, delim, false);
    toon_putc(o, '\n');
}

static Value toon_stringify(Value v, Value opts) {
    int indent = 2;
    char delim = ',';
    if (is_objmap(opts)) {
        ObjMap *om = (ObjMap *)to_ptr(opts);
        Value iv = V_UNDEF;
        if (toon_has(om, "indent", 6, &iv) && is_num(iv)) {
            double d = to_double(iv);
            if (d >= 1 && d <= 16 && d == floor(d)) indent = (int)d;
            else toon_fail("indent must be a whole number from 1 to 16");
        }
        Value dv = V_UNDEF;
        if (toon_has(om, "delimiter", 9, &dv)) {
            if (!is_str(dv)) {
                toon_fail("delimiter must be \",\", \"\\t\" or \"|\"");
                return V_UNDEF;
            }
            Str *s = str_view(dv);
            if (s->len == 1 && s->data[0] == ',')
                delim = ',';
            else if (s->len == 1 && s->data[0] == '\t')
                delim = '\t';
            else if (s->len == 1 && s->data[0] == '|')
                delim = '|';
            else {
                toon_fail("delimiter must be \",\", \"\\t\" or \"|\"");
                return V_UNDEF;
            }
        }
    }
    ToonOut o = {NULL, 0, 0, true, false};
    if (is_arr(v)) {
        Arr *a = as_arr(v);
        if (a->len == 0) {
            toon_put(&o, "[]", 2);
        } else if (toon_array_all_prim(a)) {
            toon_emit_header(&o, NULL, 0, false, a->len, NULL, 0, false, delim);
            toon_putc(&o, ' ');
            toon_emit_inline_values(&o, a, delim);
        } else {
            ToonField *fields = NULL;
            uint32_t nf = 0;
            if (is_objmap(a->data[0]) &&
                toon_build_fields(a->data[0], a->data, a->len, &fields, &nf, 0)) {
                toon_emit_header(&o, NULL, 0, false, a->len, fields, nf, true, delim);
                toon_putc(&o, '\n');
                for (uint32_t i = 0; i < a->len; i++) {
                    toon_spaces(&o, indent);
                    toon_row_out(&o, fields, nf, a->data[i], delim);
                    toon_putc(&o, '\n');
                }
                toon_fields_free(fields, nf);
            } else {
                toon_emit_header(&o, NULL, 0, false, a->len, NULL, 0, false, delim);
                toon_putc(&o, '\n');
                toon_emit_list_items(&o, a, 1, indent, delim);
            }
        }
    } else if (is_objmap(v)) {
        ObjMap *m = (ObjMap *)to_ptr(v);
        if (m->len > 0) {
            bool keyed = false;
            ToonField *fields = NULL;
            uint32_t nf = 0;
            if (m->len >= 2) {
                uint32_t *order = toon_order(m);
                Value *vals = NULL;
                keyed = order != NULL;
                if (keyed) {
                    vals = (Value *)malloc(m->len * sizeof(Value));
                    if (!vals) keyed = false;
                }
                for (uint32_t i = 0; keyed && i < m->len; i++) {
                    Value ev = m->vals[order[i]];
                    if (!is_objmap(ev) || ((ObjMap *)to_ptr(ev))->len == 0)
                        keyed = false;
                    else
                        vals[i] = ev;
                }
                if (keyed && !toon_build_fields(vals[0], vals, m->len, &fields, &nf, 0))
                    keyed = false;
                free(vals);
                free(order);
            }
            if (keyed) {
                toon_emit_header(&o, NULL, 0, true, m->len, fields, nf, true, delim);
                toon_putc(&o, '\n');
                toon_emit_entry_rows(&o, m, fields, nf, 1, indent, delim);
                toon_fields_free(fields, nf);
            } else {
                uint32_t *order = toon_order(m);
                if (!order) {
                    free(o.data);
                    tandem_throw(tandem_error_new("toon: out of memory writing"));
                    return V_UNDEF;
                }
                for (uint32_t i = 0; i < m->len; i++) {
                    const char *k = toon_key_at(m, order, i);
                    toon_emit_field(&o, k, strlen(k), m->vals[order[i]], 0, indent, delim, false);
                }
                free(order);
            }
        }
    } else {
        toon_prim_out(&o, v, delim, true);
    }
    if (!o.ok) {
        free(o.data);
        tandem_throw(tandem_error_new(
            o.too_deep ? "toon: value nests too deeply (or is circular)"
                       : "toon: out of memory writing"));
        return V_UNDEF;
    }
    if (o.len > 0 && o.data[o.len - 1] == '\n') o.len--;
    Value r = tandem_str_new(o.data ? o.data : "", o.len);
    free(o.data);
    return r;
}

// ---- parse: lines --------------------------------------------------------

typedef struct {
    char *text;
    int depth;
    int lineno;
} TLine;

typedef struct {
    TLine *lines;
    size_t n, cap;
    int indent;
} TDoc;

static void toon_line_push(TDoc *d, const char *s, size_t n, int depth, int lineno) {
    if (d->n == d->cap) {
        size_t cap = d->cap ? d->cap * 2 : 32;
        TLine *l = (TLine *)realloc(d->lines, cap * sizeof(TLine));
        if (!l) toon_fail("out of memory parsing");
        d->lines = l;
        d->cap = cap;
    }
    char *copy = (char *)malloc(n + 1);
    if (!copy) toon_fail("out of memory parsing");
    memcpy(copy, s, n);
    copy[n] = 0;
    d->lines[d->n].text = copy;
    d->lines[d->n].depth = depth;
    d->lines[d->n].lineno = lineno;
    d->n++;
}

static void toon_doc_free(TDoc *d) {
    for (size_t i = 0; i < d->n; i++) free(d->lines[i].text);
    free(d->lines);
    d->lines = NULL;
    d->n = d->cap = 0;
}

static void toon_prepare(const char *s, size_t n, int indent, TDoc *doc) {
    memset(doc, 0, sizeof *doc);
    doc->indent = indent;
    if (n >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB &&
        (unsigned char)s[2] == 0xBF) {
        s += 3;
        n -= 3;
    }
    int lineno = 0;
    size_t i = 0;
    while (i <= n) {
        if (i == n && n > 0 && s[n - 1] == '\n') break;
        lineno++;
        size_t start = i;
        while (i < n && s[i] != '\n') i++;
        size_t end = i;
        if (i < n && s[i] == '\n') i++;
        if (end > start && s[end - 1] == '\r') end--;
        while (end > start && s[end - 1] == ' ') end--;
        size_t k = start;
        while (k < end && s[k] == ' ') k++;
        if (k < end && s[k] == '#') {
            if (i >= n) break;
            continue;
        }
        if (k == end) {
            if (i >= n) break;
            continue;
        }
        size_t ind = start;
        int spaces = 0, tabs = 0;
        while (ind < end && (s[ind] == ' ' || s[ind] == '\t')) {
            if (s[ind] == '\t') tabs++;
            else spaces++;
            ind++;
        }
        if (tabs > 0) {
            char msg[64];
            snprintf(msg, sizeof msg, "line %d: tab used for indentation", lineno);
            toon_fail(msg);
        }
        if (spaces % indent != 0) {
            char msg[64];
            snprintf(msg, sizeof msg, "line %d: indentation is not a multiple of %d", lineno, indent);
            toon_fail(msg);
        }
        toon_line_push(doc, s + ind, end - ind, spaces / indent, lineno);
        if (i >= n) break;
    }
}

// ---- parse: lexical helpers ---------------------------------------------

static size_t toon_find_unquoted(const char *s, size_t n, char want, size_t from) {
    bool inq = false;
    for (size_t i = from; i < n; i++) {
        char c = s[i];
        if (inq) {
            if (c == '\\' && i + 1 < n) {
                i++;
                continue;
            }
            if (c == '"') inq = false;
            continue;
        }
        if (c == '"') {
            inq = true;
            continue;
        }
        if (c == want) return i;
    }
    return n;
}

static bool toon_is_header_line(const char *s, size_t n) {
    size_t colon = toon_find_unquoted(s, n, ':', 0);
    if (colon == n) return false;
    size_t br = toon_find_unquoted(s, n, '[', 0);
    return br < colon;
}

static size_t toon_trim(const char *s, size_t n, size_t *out_start) {
    size_t a = 0, b = n;
    while (a < b && s[a] == ' ') a++;
    while (b > a && s[b - 1] == ' ') b--;
    if (out_start) *out_start = a;
    return b - a;
}

static int toon_hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void toon_utf8_put(char *buf, size_t *len, unsigned cp) {
    if (cp < 0x80) {
        buf[(*len)++] = (char)cp;
    } else if (cp < 0x800) {
        buf[(*len)++] = (char)(0xC0 | (cp >> 6));
        buf[(*len)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        buf[(*len)++] = (char)(0xE0 | (cp >> 12));
        buf[(*len)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[(*len)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        buf[(*len)++] = (char)(0xF0 | (cp >> 18));
        buf[(*len)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        buf[(*len)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[(*len)++] = (char)(0x80 | (cp & 0x3F));
    }
}

// Unescapes a complete quoted token s[0..n-1] (s[0] == '"'). Returns false on
// any escape outside §7.1 or an unterminated string.
static bool toon_unescape(const char *s, size_t n, char **out, size_t *olen) {
    if (n < 2 || s[0] != '"') return false;
    char *buf = (char *)malloc(n);
    if (!buf) return false;
    size_t len = 0;
    size_t i = 1;
    bool closed = false;
    while (i < n) {
        char c = s[i++];
        if (c == '"') {
            if (i != n) {
                free(buf);
                return false;
            }
            closed = true;
            break;
        }
        if (c == '\\') {
            if (i >= n) {
                free(buf);
                return false;
            }
            char e = s[i++];
            switch (e) {
                case '\\': buf[len++] = '\\'; break;
                case '"': buf[len++] = '"'; break;
                case 'n': buf[len++] = '\n'; break;
                case 'r': buf[len++] = '\r'; break;
                case 't': buf[len++] = '\t'; break;
                case 'u': {
                    if (i + 4 > n) {
                        free(buf);
                        return false;
                    }
                    unsigned cp = 0;
                    for (int k = 0; k < 4; k++) {
                        int h = toon_hexval(s[i + (size_t)k]);
                        if (h < 0) {
                            free(buf);
                            return false;
                        }
                        cp = cp * 16 + (unsigned)h;
                    }
                    i += 4;
                    if (cp >= 0xD800 && cp <= 0xDFFF) {
                        free(buf);
                        return false;
                    }
                    toon_utf8_put(buf, &len, cp);
                    break;
                }
                default:
                    free(buf);
                    return false;
            }
            continue;
        }
        buf[len++] = c;
    }
    if (!closed) {
        free(buf);
        return false;
    }
    buf[len] = 0;
    *out = buf;
    *olen = len;
    return true;
}

static bool toon_is_number(const char *s, size_t n) {
    size_t i = 0;
    if (i < n && s[i] == '-') i++;
    if (i >= n) return false;
    if (s[i] == '0') {
        i++;
        if (i < n && toon_digit(s[i])) return false;
    } else if (s[i] >= '1' && s[i] <= '9') {
        while (i < n && toon_digit(s[i])) i++;
    } else {
        return false;
    }
    if (i < n && s[i] == '.') {
        i++;
        size_t d = i;
        while (i < n && toon_digit(s[i])) i++;
        if (i == d) return false;
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < n && (s[i] == '+' || s[i] == '-')) i++;
        size_t d = i;
        while (i < n && toon_digit(s[i])) i++;
        if (i == d) return false;
    }
    return i == n;
}

// Decodes one primitive token (trimmed). A token starting with a quote must be
// one complete quoted string with nothing after the closing quote (§7.4).
static Value toon_token_value(const char *tok, size_t tn) {
    size_t off;
    size_t n = toon_trim(tok, tn, &off);
    const char *s = tok + off;
    if (n > 0 && s[0] == '"') {
        char *text = NULL;
        size_t len = 0;
        if (!toon_unescape(s, n, &text, &len)) {
            toon_fail("malformed quoted string");
            return V_UNDEF;
        }
        Value r = tandem_str_new(text, len);
        free(text);
        return r;
    }
    if (n == 4 && memcmp(s, "true", 4) == 0) return V_TRUE;
    if (n == 5 && memcmp(s, "false", 5) == 0) return V_FALSE;
    if (n == 4 && memcmp(s, "null", 4) == 0) return V_NULL;
    if (n > 0 && toon_is_number(s, n)) {
        char buf[64];
        if (n < sizeof buf) {
            memcpy(buf, s, n);
            buf[n] = 0;
            char *end = NULL;
            double d = strtod(buf, &end);
            if (end == buf + n) return from_double(d);
        }
    }
    return tandem_str_new(s, n);
}

// Decodes a key token (trimmed). Empty is the empty key; a quoted token must be
// complete; any other token is the literal key text.
static bool toon_key_value(const char *tok, size_t tn, char **out, size_t *olen) {
    size_t off;
    size_t n = toon_trim(tok, tn, &off);
    const char *s = tok + off;
    if (n > 0 && s[0] == '"') {
        if (!toon_unescape(s, n, out, olen)) {
            toon_fail("malformed quoted key");
            return false;
        }
        return true;
    }
    char *buf = (char *)malloc(n + 1);
    if (!buf) {
        toon_fail("out of memory parsing");
        return false;
    }
    memcpy(buf, s, n);
    buf[n] = 0;
    *out = buf;
    *olen = n;
    return true;
}

// Splits a delimiter-separated token list, respecting quoted spans and trimming
// spaces around each token (§11.2). An empty input is zero tokens.
static uint32_t toon_split(const char *s, size_t n, char delim, char ***out, size_t **olens) {
    size_t len = toon_trim(s, n, NULL) ? n : 0;
    size_t a = 0, b = n;
    while (a < b && s[a] == ' ') a++;
    while (b > a && s[b - 1] == ' ') b--;
    if (a == b) {
        *out = NULL;
        *olens = NULL;
        return 0;
    }
    uint32_t count = 1;
    bool inq = false;
    for (size_t i = a; i < b; i++) {
        char c = s[i];
        if (inq) {
            if (c == '\\' && i + 1 < b) {
                i++;
                continue;
            }
            if (c == '"') inq = false;
            continue;
        }
        if (c == '"') {
            inq = true;
            continue;
        }
        if (c == delim) count++;
    }
    (void)len;
    char **toks = (char **)malloc(count * sizeof(char *));
    size_t *lens = (size_t *)malloc(count * sizeof(size_t));
    if (!toks || !lens) {
        free(toks);
        free(lens);
        toon_fail("out of memory parsing");
        return 0;
    }
    uint32_t idx = 0;
    size_t start = a;
    inq = false;
    for (size_t i = a; i <= b; i++) {
        bool at_end = i == b;
        char c = at_end ? 0 : s[i];
        if (!at_end && inq) {
            if (c == '\\' && i + 1 < b) {
                i++;
                continue;
            }
            if (c == '"') inq = false;
            continue;
        }
        if (!at_end && c == '"') {
            inq = true;
            continue;
        }
        if (at_end || c == delim) {
            size_t t0 = start, t1 = i;
            while (t0 < t1 && s[t0] == ' ') t0++;
            while (t1 > t0 && s[t1 - 1] == ' ') t1--;
            size_t tl = t1 - t0;
            char *tok = (char *)malloc(tl + 1);
            if (!tok) {
                for (uint32_t k = 0; k < idx; k++) free(toks[k]);
                free(toks);
                free(lens);
                toon_fail("out of memory parsing");
                return 0;
            }
            memcpy(tok, s + t0, tl);
            tok[tl] = 0;
            toks[idx] = tok;
            lens[idx] = tl;
            idx++;
            start = i + 1;
        }
    }
    *out = toks;
    *olens = lens;
    return idx;
}

// ---- parse: headers ------------------------------------------------------

typedef struct {
    char *key;
    size_t klen;
    bool has_key;
    bool keyed;
    uint32_t count;
    char delim;
    ToonField *fields;
    uint32_t nfields;
    bool has_fields;
    const char *rest;
    size_t restlen;
} THeader;

static void toon_header_free(THeader *h) {
    free(h->key);
    toon_fields_free(h->fields, h->nfields);
    memset(h, 0, sizeof *h);
}

static bool toon_parse_field_list(const char *s, size_t n, size_t *pos, char delim,
                                  ToonField **out, uint32_t *nout) {
    if (*pos >= n || s[*pos] != '{') {
        toon_fail("field list must open with {");
        return false;
    }
    (*pos)++;
    ToonField *fields = NULL;
    uint32_t count = 0, cap = 0;
    bool need_entry = true;
    for (;;) {
        while (*pos < n && s[*pos] == ' ') (*pos)++;
        if (*pos >= n) {
            toon_fields_free(fields, count);
            toon_fail("unclosed field list");
            return false;
        }
        if (s[*pos] == '}') {
            if (need_entry && count > 0) {
                toon_fields_free(fields, count);
                toon_fail("empty field entry");
                return false;
            }
            if (count == 0) {
                toon_fields_free(fields, count);
                toon_fail("empty field list");
                return false;
            }
            (*pos)++;
            *out = fields;
            *nout = count;
            return true;
        }
        if (s[*pos] == '{') {
            toon_fields_free(fields, count);
            toon_fail("nameless nested field group");
            return false;
        }
        // One field entry: a name, optionally followed by a nested group.
        char *name = NULL;
        size_t nlen = 0;
        bool quoted = false;
        if (s[*pos] == '"') {
            size_t start = *pos;
            // Find the closing quote, respecting escapes.
            size_t i = start + 1;
            bool closed = false;
            while (i < n) {
                if (s[i] == '\\' && i + 1 < n) {
                    i += 2;
                    continue;
                }
                if (s[i] == '"') {
                    closed = true;
                    i++;
                    break;
                }
                i++;
            }
            if (!closed) {
                toon_fields_free(fields, count);
                toon_fail("unterminated quoted field name");
                return false;
            }
            if (!toon_unescape(s + start, i - start, &name, &nlen)) {
                toon_fields_free(fields, count);
                toon_fail("malformed quoted field name");
                return false;
            }
            *pos = i;
            quoted = true;
        } else {
            size_t start = *pos;
            size_t i = start;
            while (i < n && s[i] != delim && s[i] != '{' && s[i] != '}') i++;
            size_t t1 = i;
            while (t1 > start && s[t1 - 1] == ' ') t1--;
            nlen = t1 - start;
            if (nlen == 0) {
                toon_fields_free(fields, count);
                toon_fail("empty field name");
                return false;
            }
            if (i < n && s[i] == '{' && t1 != i) {
                toon_fields_free(fields, count);
                toon_fail("whitespace before a nested field group");
                return false;
            }
            name = (char *)malloc(nlen + 1);
            if (!name) {
                toon_fields_free(fields, count);
                toon_fail("out of memory parsing");
                return false;
            }
            memcpy(name, s + start, nlen);
            name[nlen] = 0;
            *pos = i;
        }
        // Whitespace between a field name and its nested group is an error.
        size_t ws_end = *pos;
        while (ws_end < n && s[ws_end] == ' ') ws_end++;
        bool followed_group = ws_end < n && s[ws_end] == '{';
        if (followed_group && ws_end != *pos) {
            free(name);
            toon_fields_free(fields, count);
            toon_fail("whitespace before a nested field group");
            return false;
        }
        if (followed_group) *pos = ws_end;
        if (quoted && followed_group && *pos != (size_t)0) {
            // A quoted name followed directly by '{' is fine; the check above
            // only rejects an intervening space.
        }
        // Duplicate field names in one list.
        for (uint32_t k = 0; k < count; k++) {
            if (fields[k].nlen == nlen && memcmp(fields[k].name, name, nlen) == 0) {
                free(name);
                toon_fields_free(fields, count);
                toon_fail("duplicate field name in a header");
                return false;
            }
        }
        if (count == cap) {
            cap = cap ? cap * 2 : 4;
            ToonField *nf = (ToonField *)realloc(fields, cap * sizeof(ToonField));
            if (!nf) {
                free(name);
                toon_fields_free(fields, count);
                toon_fail("out of memory parsing");
                return false;
            }
            fields = nf;
        }
        ToonField *f = &fields[count];
        memset(f, 0, sizeof *f);
        f->name = name;
        f->nlen = nlen;
        count++;
        if (*pos < n && s[*pos] == '{') {
            ToonField *subs = NULL;
            uint32_t nsubs = 0;
            if (!toon_parse_field_list(s, n, pos, delim, &subs, &nsubs)) {
                toon_fields_free(fields, count);
                return false;
            }
            f->group = true;
            f->subs = subs;
            f->nsubs = nsubs;
        }
        while (*pos < n && s[*pos] == ' ') (*pos)++;
        if (*pos >= n) {
            toon_fields_free(fields, count);
            toon_fail("unclosed field list");
            return false;
        }
        if (s[*pos] == delim) {
            (*pos)++;
            need_entry = true;
            continue;
        }
        if (s[*pos] == '}') {
            need_entry = false;
            continue;
        }
        toon_fields_free(fields, count);
        toon_fail("a field list entry must be followed by the delimiter or }");
        return false;
    }
}

static bool toon_parse_header(const char *s, size_t n, bool require_key, THeader *h,
                              bool allow_keyless_fields) {
    memset(h, 0, sizeof *h);
    h->delim = ',';
    size_t pos = 0;
    size_t br = toon_find_unquoted(s, n, '[', 0);
    if (br == n) {
        toon_fail("a header needs a bracket segment");
        return false;
    }
    if (br > 0) {
        size_t keyend = br;
        while (keyend > 0 && s[keyend - 1] == ' ') keyend--;
        if (keyend != br) {
            toon_fail("whitespace between a key and its bracket segment");
            return false;
        }
        if (!toon_key_value(s, br, &h->key, &h->klen)) return false;
        h->has_key = true;
    }
    if (require_key && !h->has_key) {
        toon_fail("a field header needs a key");
        return false;
    }
    pos = br + 1;
    if (pos >= n || !toon_digit(s[pos])) {
        toon_fail("a header length must be digits");
        return false;
    }
    size_t d0 = pos;
    while (pos < n && toon_digit(s[pos])) pos++;
    if (pos - d0 > 1 && s[d0] == '0') {
        toon_fail("a header length has no leading zeros");
        return false;
    }
    unsigned long long num = 0;
    for (size_t i = d0; i < pos; i++) {
        if (num > 4294967295ULL / 10) {
            num = 4294967295ULL;
            break;
        }
        num = num * 10 + (unsigned)(s[i] - '0');
    }
    h->count = (uint32_t)(num > 4294967295ULL ? 4294967295ULL : num);
    if (pos < n && s[pos] == ':') {
        h->keyed = true;
        pos++;
    }
    if (pos < n && (s[pos] == '\t' || s[pos] == '|')) {
        h->delim = s[pos];
        pos++;
    }
    if (pos >= n || s[pos] != ']') {
        toon_fail("a header bracket segment is malformed");
        return false;
    }
    pos++;
    if (pos < n && s[pos] == '{') {
        if (!toon_parse_field_list(s, n, &pos, h->delim, &h->fields, &h->nfields))
            return false;
        h->has_fields = true;
    }
    if (pos >= n || s[pos] != ':') {
        toon_fail("a header needs a colon after its bracket or field list");
        return false;
    }
    pos++;
    size_t off;
    size_t rlen = toon_trim(s + pos, n - pos, &off);
    h->rest = s + pos + off;
    h->restlen = rlen;
    if (h->keyed) {
        if (!h->has_fields) {
            toon_fail("a keyed header needs a field list");
            return false;
        }
        if (h->restlen != 0) {
            toon_fail("content after a fields-bearing header");
            return false;
        }
    }
    if (h->has_fields && h->restlen != 0) {
        toon_fail("content after a fields-bearing header");
        return false;
    }
    if (!h->has_key && h->has_fields && !allow_keyless_fields) {
        toon_fail("a keyless fields-bearing header is valid only at the root");
        return false;
    }
    return true;
}

// ---- parse: recursive descent -------------------------------------------

typedef struct {
    TDoc *doc;
    size_t idx;
} Parser;

static Value toon_parse_object(Parser *p, int depth, const char *first, int first_line);
static Value toon_parse_array(Parser *p, THeader *h, int header_depth, bool root);

static bool toon_has_unquoted(const char *s, size_t n, char c) {
    return toon_find_unquoted(s, n, c, 0) < n;
}

static bool toon_is_list_item(const char *s, size_t n) {
    if (n < 1 || s[0] != '-') return false;
    if (n == 1) return true;
    return s[1] == ' ';
}

// Row disambiguation for tabular scopes (§9.3): a line with no unquoted colon
// is a row; when both appear, the delimiter first means row.
static bool toon_is_row(const char *s, size_t n, char delim) {
    size_t colon = toon_find_unquoted(s, n, ':', 0);
    if (colon == n) return true;
    size_t d = toon_find_unquoted(s, n, delim, 0);
    return d < colon;
}

// Collects the leaf values of a row body, in field-list pre-order.
static void toon_collect_leaves(ToonField *fields, uint32_t nf, const char *s, size_t n,
                                char delim, char ***cells, size_t **lens, uint32_t *count,
                                uint32_t *cap) {
    (void)fields;
    (void)nf;
    // Split the row on the active delimiter, trimming each cell's spaces.
    char **toks = NULL;
    size_t *tl = NULL;
    uint32_t nt = toon_split(s, n, delim, &toks, &tl);
    for (uint32_t i = 0; i < nt; i++) {
        if (*count == *cap) {
            *cap = *cap ? *cap * 2 : 8;
            *cells = (char **)realloc(*cells, *cap * sizeof(char *));
            *lens = (size_t *)realloc(*lens, *cap * sizeof(size_t));
        }
        (*cells)[*count] = toks[i];
        (*lens)[*count] = tl[i];
        (*count)++;
    }
    free(toks);
    free(tl);
}

static Value toon_build_row(ToonField *fields, uint32_t nf, char **cells, size_t *lens,
                            uint32_t leafs, uint32_t *cursor) {
    if (*cursor + 0 > leafs) return V_UNDEF;
    Value obj = tandem_objmap_new();
    for (uint32_t i = 0; i < nf; i++) {
        Value v;
        if (fields[i].group) {
            v = toon_build_row(fields[i].subs, fields[i].nsubs, cells, lens, leafs, cursor);
        } else {
            v = toon_token_value(cells[*cursor], lens[*cursor]);
            (*cursor)++;
        }
        tandem_objmap_set(obj, fields[i].name, v);
    }
    return obj;
}

static Value toon_parse_keyed(Parser *p, THeader *h, int header_depth) {
    if (header_depth > TOON_MAX_DEPTH) {
        toon_fail("the document nests too deeply");
        return V_UNDEF;
    }
    Value obj = tandem_objmap_new();
    uint32_t leafs = toon_leaf_count(h->fields, h->nfields);
    uint32_t rows = 0;
    int row_depth = header_depth + 1;
    while (p->idx < p->doc->n && p->doc->lines[p->idx].depth == row_depth) {
        TLine *ln = &p->doc->lines[p->idx++];
        const char *s = ln->text;
        size_t n = strlen(s);
        size_t colon = toon_find_unquoted(s, n, ':', 0);
        if (colon == n) {
            char msg[96];
            snprintf(msg, sizeof msg, "line %d: a keyed entry row needs a colon", ln->lineno);
            toon_fail(msg);
            return V_UNDEF;
        }
        char *key = NULL;
        size_t klen = 0;
        if (!toon_key_value(s, colon, &key, &klen)) return V_UNDEF;
        const char *rest = s + colon + 1;
        size_t restn = n - colon - 1;
        char **cells = NULL;
        size_t *lens = NULL;
        uint32_t count = 0, cap = 0;
        toon_collect_leaves(h->fields, h->nfields, rest, restn, h->delim, &cells, &lens,
                            &count, &cap);
        if (count != leafs) {
            free(key);
            for (uint32_t i = 0; i < count; i++) free(cells[i]);
            free(cells);
            free(lens);
            char msg[96];
            snprintf(msg, sizeof msg, "line %d: entry row has %u cells, expected %u",
                     ln->lineno, count, leafs);
            toon_fail(msg);
            return V_UNDEF;
        }
        if (tandem_objmap_has(obj, key)) {
            free(key);
            for (uint32_t i = 0; i < count; i++) free(cells[i]);
            free(cells);
            free(lens);
            char msg[96];
            snprintf(msg, sizeof msg, "line %d: duplicate entry key", ln->lineno);
            toon_fail(msg);
            return V_UNDEF;
        }
        uint32_t cur = 0;
        Value row = toon_build_row(h->fields, h->nfields, cells, lens, leafs, &cur);
        for (uint32_t i = 0; i < count; i++) free(cells[i]);
        free(cells);
        free(lens);
        tandem_objmap_set(obj, key, row);
        free(key);
        rows++;
    }
    if (p->idx < p->doc->n && p->doc->lines[p->idx].depth > row_depth) {
        TLine *ln = &p->doc->lines[p->idx];
        char msg[96];
        snprintf(msg, sizeof msg, "line %d: over-indented line", ln->lineno);
        toon_fail(msg);
        return V_UNDEF;
    }
    if (rows != h->count) {
        char msg[96];
        snprintf(msg, sizeof msg, "keyed header declares %u entries, found %u", h->count, rows);
        toon_fail(msg);
        return V_UNDEF;
    }
    return obj;
}

static Value toon_parse_list_item(Parser *p, int depth, const char *s, size_t n, int lineno) {
    if (depth > TOON_MAX_DEPTH) {
        toon_fail("the document nests too deeply");
        return V_UNDEF;
    }
    size_t i = 1;
    while (i < n && s[i] == ' ') i++;
    const char *rest = s + i;
    size_t rn = n - i;
    if (rn == 0) return tandem_objmap_new();
    if (rn == 2 && memcmp(rest, "[]", 2) == 0) return tandem_array_new(0);
    if (toon_is_header_line(rest, rn) && rest[0] == '[') {
        THeader h;
        if (!toon_parse_header(rest, rn, false, &h, false)) return V_UNDEF;
        if (h.has_fields) {
            toon_header_free(&h);
            toon_fail("a keyless fields-bearing header is valid only at the root");
            return V_UNDEF;
        }
        Value v = toon_parse_array(p, &h, depth, false);
        toon_header_free(&h);
        return v;
    }
    size_t colon = toon_find_unquoted(rest, rn, ':', 0);
    if (colon < rn) {
        // An object whose first field stands on the hyphen line (§10).
        char *copy = (char *)malloc(rn + 1);
        if (!copy) {
            toon_fail("out of memory parsing");
            return V_UNDEF;
        }
        memcpy(copy, rest, rn);
        copy[rn] = 0;
        Value v = toon_parse_object(p, depth + 1, copy, lineno);
        free(copy);
        return v;
    }
    return toon_token_value(rest, rn);
}

static Value toon_parse_array(Parser *p, THeader *h, int header_depth, bool root) {
    if (header_depth > TOON_MAX_DEPTH) {
        toon_fail("the document nests too deeply");
        return V_UNDEF;
    }
    if (h->keyed) return toon_parse_keyed(p, h, header_depth);
    if (h->has_fields) {
        uint32_t leafs = toon_leaf_count(h->fields, h->nfields);
        int row_depth = header_depth + 1;
        Value arr = tandem_array_new(h->count < 1024 ? h->count : 64);
        uint32_t rows = 0;
        while (p->idx < p->doc->n && p->doc->lines[p->idx].depth == row_depth) {
            TLine *ln = &p->doc->lines[p->idx];
            const char *s = ln->text;
            size_t n = strlen(s);
            if (!toon_is_row(s, n, h->delim)) break;
            p->idx++;
            char **cells = NULL;
            size_t *lens = NULL;
            uint32_t count = 0, cap = 0;
            toon_collect_leaves(h->fields, h->nfields, s, n, h->delim, &cells, &lens,
                                &count, &cap);
            if (count != leafs) {
                for (uint32_t i = 0; i < count; i++) free(cells[i]);
                free(cells);
                free(lens);
                char msg[96];
                snprintf(msg, sizeof msg, "line %d: row has %u cells, expected %u",
                         ln->lineno, count, leafs);
                toon_fail(msg);
                return V_UNDEF;
            }
            uint32_t cur = 0;
            Value row = toon_build_row(h->fields, h->nfields, cells, lens, leafs, &cur);
            for (uint32_t i = 0; i < count; i++) free(cells[i]);
            free(cells);
            free(lens);
            tandem_array_push(arr, row);
            rows++;
        }
        if (p->idx < p->doc->n && p->doc->lines[p->idx].depth > row_depth) {
            TLine *ln = &p->doc->lines[p->idx];
            char msg[96];
            snprintf(msg, sizeof msg, "line %d: over-indented line", ln->lineno);
            toon_fail(msg);
            return V_UNDEF;
        }
        if (rows != h->count) {
            char msg[96];
            snprintf(msg, sizeof msg, "tabular header declares %u rows, found %u", h->count, rows);
            toon_fail(msg);
            return V_UNDEF;
        }
        return arr;
    }
    if (h->restlen > 0) {
        char **cells = NULL;
        size_t *lens = NULL;
        uint32_t count = 0, cap = 0;
        toon_collect_leaves(NULL, 0, h->rest, h->restlen, h->delim, &cells, &lens, &count, &cap);
        if (count != h->count) {
            for (uint32_t i = 0; i < count; i++) free(cells[i]);
            free(cells);
            free(lens);
            char msg[96];
            snprintf(msg, sizeof msg, "inline array declares %u values, found %u", h->count, count);
            toon_fail(msg);
            return V_UNDEF;
        }
        Value arr = tandem_array_new(count);
        for (uint32_t i = 0; i < count; i++) {
            Value v = toon_token_value(cells[i], lens[i]);
            tandem_array_push(arr, v);
            free(cells[i]);
        }
        free(cells);
        free(lens);
        return arr;
    }
    // List form: items at depth + 1.
    int item_depth = header_depth + 1;
    Value arr = tandem_array_new(h->count < 1024 ? h->count : 64);
    uint32_t items = 0;
    while (p->idx < p->doc->n && p->doc->lines[p->idx].depth == item_depth) {
        TLine *ln = &p->doc->lines[p->idx];
        const char *s = ln->text;
        size_t n = strlen(s);
        if (!toon_is_list_item(s, n)) break;
        p->idx++;
        Value v = toon_parse_list_item(p, item_depth, s, n, ln->lineno);
        tandem_array_push(arr, v);
        items++;
    }
    if (p->idx < p->doc->n && p->doc->lines[p->idx].depth > item_depth) {
        TLine *ln = &p->doc->lines[p->idx];
        char msg[96];
        snprintf(msg, sizeof msg, "line %d: over-indented line", ln->lineno);
        toon_fail(msg);
        return V_UNDEF;
    }
    if (items != h->count) {
        char msg[96];
        snprintf(msg, sizeof msg, "array header declares %u items, found %u", h->count, items);
        toon_fail(msg);
        return V_UNDEF;
    }
    (void)root;
    return arr;
}

// Parses one field line at `depth` into `obj`. `s` is the line content without
// indentation; nested scopes consume their own lines.
static void toon_parse_field(Parser *p, Value obj, int depth, const char *s, size_t n,
                             int lineno) {
    if (toon_is_header_line(s, n)) {
        THeader h;
        if (!toon_parse_header(s, n, true, &h, false)) return;
        Value v;
        if (h.keyed) {
            v = toon_parse_keyed(p, &h, depth);
        } else {
            v = toon_parse_array(p, &h, depth, false);
        }
        if (tandem_objmap_has(obj, h.key)) {
            char msg[96];
            snprintf(msg, sizeof msg, "line %d: duplicate key", lineno);
            toon_header_free(&h);
            toon_fail(msg);
            return;
        }
        tandem_objmap_set(obj, h.key, v);
        toon_header_free(&h);
        return;
    }
    size_t colon = toon_find_unquoted(s, n, ':', 0);
    if (colon == n) {
        char msg[96];
        snprintf(msg, sizeof msg, "line %d: expected key: value", lineno);
        toon_fail(msg);
        return;
    }
    char *key = NULL;
    size_t klen = 0;
    if (!toon_key_value(s, colon, &key, &klen)) return;
    const char *rest = s + colon + 1;
    size_t rn = n - colon - 1;
    size_t off;
    size_t rlen = toon_trim(rest, rn, &off);
    rest += off;
    Value v;
    if (rlen == 0) {
        if (p->idx < p->doc->n && p->doc->lines[p->idx].depth > depth) {
            int nd = p->doc->lines[p->idx].depth;
            if (nd != depth + 1) {
                char msg[96];
                snprintf(msg, sizeof msg, "line %d: indentation jumps from depth %d to %d",
                         p->doc->lines[p->idx].lineno, depth, nd);
                free(key);
                toon_fail(msg);
                return;
            }
            v = toon_parse_object(p, depth + 1, NULL, 0);
        } else {
            v = tandem_objmap_new();
        }
    } else if (rlen == 2 && memcmp(rest, "[]", 2) == 0) {
        v = tandem_array_new(0);
    } else {
        v = toon_token_value(rest, rlen);
    }
    if (tandem_objmap_has(obj, key)) {
        char msg[96];
        snprintf(msg, sizeof msg, "line %d: duplicate key", lineno);
        free(key);
        toon_fail(msg);
        return;
    }
    tandem_objmap_set(obj, key, v);
    free(key);
}

static Value toon_parse_object(Parser *p, int depth, const char *first, int first_line) {
    if (depth > TOON_MAX_DEPTH) {
        toon_fail("the document nests too deeply");
        return V_UNDEF;
    }
    Value obj = tandem_objmap_new();
    if (first) {
        toon_parse_field(p, obj, depth, first, strlen(first), first_line);
    }
    while (p->idx < p->doc->n && p->doc->lines[p->idx].depth == depth) {
        TLine *ln = &p->doc->lines[p->idx++];
        toon_parse_field(p, obj, depth, ln->text, strlen(ln->text), ln->lineno);
    }
    if (p->idx < p->doc->n && p->doc->lines[p->idx].depth > depth) {
        TLine *ln = &p->doc->lines[p->idx];
        char msg[96];
        snprintf(msg, sizeof msg, "line %d: over-indented line", ln->lineno);
        toon_fail(msg);
    }
    return obj;
}

// ---- parse: root ---------------------------------------------------------

static Value toon_parse_text(const char *s, size_t n, Value opts) {
    int indent = 2;
    if (is_objmap(opts)) {
        ObjMap *om = (ObjMap *)to_ptr(opts);
        Value iv = V_UNDEF;
        if (toon_has(om, "indent", 6, &iv) && is_num(iv)) {
            double d = to_double(iv);
            if (d >= 1 && d <= 16 && d == floor(d))
                indent = (int)d;
            else {
                toon_fail("indent must be a whole number from 1 to 16");
                return V_UNDEF;
            }
        }
    }
    TDoc doc;
    toon_prepare(s, n, indent, &doc);
    Value out = V_UNDEF;
    if (doc.n == 0) {
        out = tandem_objmap_new();
        toon_doc_free(&doc);
        return out;
    }
    if (doc.lines[0].depth != 0) {
        toon_doc_free(&doc);
        toon_fail("the first line must not be indented");
        return V_UNDEF;
    }
    Parser p = {&doc, 0};
    TLine *first = &doc.lines[0];
    size_t fn = strlen(first->text);
    if (fn == 2 && memcmp(first->text, "[]", 2) == 0) {
        p.idx = 1;
        if (p.idx < doc.n) {
            toon_doc_free(&doc);
            toon_fail("trailing content after a root empty array");
            return V_UNDEF;
        }
        out = tandem_array_new(0);
        toon_doc_free(&doc);
        return out;
    }
    if (first->text[0] == '[' && toon_is_header_line(first->text, fn)) {
        THeader h;
        if (!toon_parse_header(first->text, fn, false, &h, true)) {
            toon_doc_free(&doc);
            return V_UNDEF;
        }
        p.idx = 1;
        if (h.keyed) {
            out = toon_parse_keyed(&p, &h, 0);
            if (p.idx < doc.n) {
                toon_header_free(&h);
                toon_doc_free(&doc);
                toon_fail("trailing content after a root keyed table");
                return V_UNDEF;
            }
        } else {
            out = toon_parse_array(&p, &h, 0, true);
            if (p.idx < doc.n) {
                toon_header_free(&h);
                toon_doc_free(&doc);
                toon_fail("trailing content after a root array");
                return V_UNDEF;
            }
        }
        toon_header_free(&h);
        toon_doc_free(&doc);
        return out;
    }
    if (doc.n == 1 && !toon_has_unquoted(first->text, fn, ':') &&
        !toon_is_list_item(first->text, fn)) {
        out = toon_token_value(first->text, fn);
        toon_doc_free(&doc);
        return out;
    }
    out = toon_parse_object(&p, 0, NULL, 0);
    if (tandem_exception_flag) {
        toon_doc_free(&doc);
        return V_UNDEF;
    }
    if (p.idx < doc.n) {
        toon_doc_free(&doc);
        toon_fail("trailing content after the root object");
        return V_UNDEF;
    }
    toon_doc_free(&doc);
    return out;
}

static Value toon_parse(Value v, Value opts) {
    if (!is_str(v)) {
        tandem_throw(tandem_error_new("Type error: toon.parse expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(v);
    return toon_parse_text(s->data, s->len, opts);
}

Value tandem_toon_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a2;
    switch (id) {
    case M_TOON_PARSE:
        return toon_parse(a0, a1);
    case M_TOON_STRINGIFY:
        return toon_stringify(a0, a1);
    default:
        tandem_throw(tandem_error_new("toon: unknown method"));
        return V_UNDEF;
    }
}
