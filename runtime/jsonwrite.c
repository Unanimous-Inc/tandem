// Streaming JSON writer: turn the event sequence JSON.reader emits back into
// JSON text, one chunk per event.
//
// JSON.stringify builds the whole answer in one string and needs the whole
// value in memory first. This writer takes one event at a time and answers the
// chunk that event contributes, so a caller can hand each chunk to a file or a
// socket and never holds the document. Strings are escaped as their event
// arrives, a number is formatted once, and depth is tracked on a fixed stack.
//
// A writer handle is an opaque positive number, distinct from a reader handle.

#include "tandem.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

Value tdm_export_rt_jsonwrite_jsonwrite_is_handle(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_jsonwrite_jsonwrite_writer(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_jsonwrite_jsonwrite_push(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_jsonwrite_jsonwrite_end(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_jsonwrite_jsonwrite_close(Value, int, Value, Value, Value, Value, Value, Value);
int64_t tdm_rt_jsonwrite_load(void);

#define JW_MAX_HANDLES 32
#define JW_MAX_DEPTH 256
#define JW_HANDLE_BASE 32

typedef struct {
    bool used;
    bool closed;
    int maxdepth;
    int depth;
    int root;           // 0 expecting a value, 1 after a document value, 2 after document-end
    bool have_doc;
    char kind[JW_MAX_DEPTH];
    unsigned char state[JW_MAX_DEPTH];
    char *out;
    size_t out_len, out_cap;
} JWriter;

static JWriter g_jwriters[JW_MAX_HANDLES];

static bool tandem_jsonwrite_is_handle_c(Value v) {
    if (!is_num(v)) return false;
    double d = to_double(v);
    return d == floor(d) && d > JW_HANDLE_BASE && d <= JW_HANDLE_BASE + JW_MAX_HANDLES;
}

static JWriter *jw_get(Value v) {
    if (!tandem_jsonwrite_is_handle_c(v)) {
        tandem_throw(tandem_error_new("json: unknown writer handle"));
        return NULL;
    }
    JWriter *w = &g_jwriters[(int)to_double(v) - JW_HANDLE_BASE - 1];
    if (!w->used) {
        tandem_throw(tandem_error_new("json: unknown writer handle"));
        return NULL;
    }
    return w;
}

static bool jw_reserve(JWriter *w, size_t need) {
    if (need <= w->out_cap) return true;
    size_t cap = w->out_cap ? w->out_cap : 128;
    while (cap < need) cap *= 2;
    char *d = (char *)realloc(w->out, cap);
    if (!d) {
        tandem_throw(tandem_error_new("json: out of memory writing"));
        return false;
    }
    w->out = d;
    w->out_cap = cap;
    return true;
}

static bool jw_put(JWriter *w, const char *s, size_t n) {
    if (!jw_reserve(w, w->out_len + n)) return false;
    memcpy(w->out + w->out_len, s, n);
    w->out_len += n;
    return true;
}

static bool jw_putc(JWriter *w, char c) {
    return jw_put(w, &c, 1);
}

static bool jw_escape(JWriter *w, const char *s, size_t n) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"': if (!jw_put(w, "\\\"", 2)) return false; break;
            case '\\': if (!jw_put(w, "\\\\", 2)) return false; break;
            case '\b': if (!jw_put(w, "\\b", 2)) return false; break;
            case '\f': if (!jw_put(w, "\\f", 2)) return false; break;
            case '\n': if (!jw_put(w, "\\n", 2)) return false; break;
            case '\r': if (!jw_put(w, "\\r", 2)) return false; break;
            case '\t': if (!jw_put(w, "\\t", 2)) return false; break;
            default:
                if (c < 0x20) {
                    char esc[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 0x0f]};
                    if (!jw_put(w, esc, 6)) return false;
                } else if (!jw_put(w, (const char *)&c, 1)) {
                    return false;
                }
        }
    }
    return true;
}

static bool jw_quoted(JWriter *w, Value s) {
    if (!is_str(s)) {
        tandem_throw(tandem_error_new("json: a string event needs a string value"));
        return false;
    }
    Str *t = str_view(s);
    if (!jw_putc(w, '"')) return false;
    if (!jw_escape(w, t->data, t->len)) return false;
    return jw_putc(w, '"');
}

// Marks the start of one value: emits the comma an enclosing array needs, or
// the newline between two documents, and checks the slot can hold a value.
static bool jw_begin_value(JWriter *w) {
    if (w->depth == 0) {
        if (w->root == 1) {
            tandem_throw(tandem_error_new("json: push document-end before the next document"));
            return false;
        }
        if (w->have_doc) {
            if (!jw_putc(w, '\n')) return false;
        }
        w->root = 0;
        return true;
    }
    int i = w->depth - 1;
    if (w->kind[i] == 'a') {
        if (w->state[i] == 1) {
            if (!jw_putc(w, ',')) return false;
        }
        w->state[i] = 1;
        return true;
    }
    if (w->state[i] != 1) {
        tandem_throw(tandem_error_new("json: expected a key before a value"));
        return false;
    }
    w->state[i] = 2;
    return true;
}

static void jw_finish_value(JWriter *w) {
    if (w->depth == 0) {
        w->root = 1;
        w->have_doc = true;
    }
}

static bool jw_scalar_done(JWriter *w) {
    jw_finish_value(w);
    return true;
}

static Value jw_make(Value opts) {
    int maxdepth = 128;
    if (is_objmap(opts)) {
        ObjMap *m = (ObjMap *)to_ptr(opts);
        Value dv = V_UNDEF;
        for (uint32_t i = 0; i < m->len; i++) {
            if (strcmp(m->keys[i], "depth") == 0) dv = m->vals[i];
        }
        if (dv != V_UNDEF) {
            if (!is_num(dv)) {
                tandem_throw(tandem_error_new("json: writer depth must be a number from 1 to 256"));
                return V_UNDEF;
            }
            double d = to_double(dv);
            if (d != floor(d) || d < 1 || d > JW_MAX_DEPTH) {
                tandem_throw(tandem_error_new("json: writer depth must be a number from 1 to 256"));
                return V_UNDEF;
            }
            maxdepth = (int)d;
        }
    }
    for (int i = 0; i < JW_MAX_HANDLES; i++) {
        JWriter *w = &g_jwriters[i];
        if (!w->used) {
            memset(w, 0, sizeof *w);
            w->used = true;
            w->maxdepth = maxdepth;
            return from_double((double)(JW_HANDLE_BASE + i + 1));
        }
    }
    tandem_throw(tandem_error_new("json: too many open writers"));
    return V_UNDEF;
}

static Value jw_push_event(JWriter *w, Value ev) {
    if (w->closed) {
        tandem_throw(tandem_error_new("json: cannot push after JSON.end"));
        return V_UNDEF;
    }
    if (!is_objmap(ev)) {
        tandem_throw(tandem_error_new("json: writer event must be an object"));
        return V_UNDEF;
    }
    ObjMap *m = (ObjMap *)to_ptr(ev);
    Value type = V_UNDEF, val = V_UNDEF;
    for (uint32_t i = 0; i < m->len; i++) {
        if (strcmp(m->keys[i], "type") == 0) type = m->vals[i];
        else if (strcmp(m->keys[i], "value") == 0) val = m->vals[i];
    }
    if (!is_str(type)) {
        tandem_throw(tandem_error_new("json: writer event needs a string type"));
        return V_UNDEF;
    }
    Str *t = str_view(type);
    w->out_len = 0;

    if (t->len == 12 && memcmp(t->data, "begin-object", 12) == 0) {
        if (w->depth >= w->maxdepth) {
            char msg[96];
            snprintf(msg, sizeof msg, "json: nesting exceeds the writer depth limit of %d", w->maxdepth);
            tandem_throw(tandem_error_new(msg));
            return V_UNDEF;
        }
        if (!jw_begin_value(w)) return V_UNDEF;
        int i = w->depth++;
        w->kind[i] = 'o';
        w->state[i] = 0;
        if (!jw_putc(w, '{')) return V_UNDEF;
    } else if (t->len == 10 && memcmp(t->data, "end-object", 10) == 0) {
        if (w->depth == 0 || w->kind[w->depth - 1] != 'o') {
            tandem_throw(tandem_error_new("json: end-object without a matching begin-object"));
            return V_UNDEF;
        }
        int i = w->depth - 1;
        if (w->state[i] == 1) {
            tandem_throw(tandem_error_new("json: object has a key without a value"));
            return V_UNDEF;
        }
        w->depth--;
        if (!jw_putc(w, '}')) return V_UNDEF;
        jw_finish_value(w);
    } else if (t->len == 11 && memcmp(t->data, "begin-array", 11) == 0) {
        if (w->depth >= w->maxdepth) {
            char msg[96];
            snprintf(msg, sizeof msg, "json: nesting exceeds the writer depth limit of %d", w->maxdepth);
            tandem_throw(tandem_error_new(msg));
            return V_UNDEF;
        }
        if (!jw_begin_value(w)) return V_UNDEF;
        int i = w->depth++;
        w->kind[i] = 'a';
        w->state[i] = 0;
        if (!jw_putc(w, '[')) return V_UNDEF;
    } else if (t->len == 9 && memcmp(t->data, "end-array", 9) == 0) {
        if (w->depth == 0 || w->kind[w->depth - 1] != 'a') {
            tandem_throw(tandem_error_new("json: end-array without a matching begin-array"));
            return V_UNDEF;
        }
        w->depth--;
        if (!jw_putc(w, ']')) return V_UNDEF;
        jw_finish_value(w);
    } else if (t->len == 3 && memcmp(t->data, "key", 3) == 0) {
        if (w->depth == 0 || w->kind[w->depth - 1] != 'o') {
            tandem_throw(tandem_error_new("json: key outside an object"));
            return V_UNDEF;
        }
        int i = w->depth - 1;
        if (w->state[i] == 1) {
            tandem_throw(tandem_error_new("json: the previous key has no value"));
            return V_UNDEF;
        }
        if (w->state[i] == 2) {
            if (!jw_putc(w, ',')) return V_UNDEF;
        }
        if (!jw_quoted(w, val)) return V_UNDEF;
        if (!jw_putc(w, ':')) return V_UNDEF;
        w->state[i] = 1;
    } else if (t->len == 6 && memcmp(t->data, "string", 6) == 0) {
        if (!is_str(val)) {
            tandem_throw(tandem_error_new("json: a string event needs a string value"));
            return V_UNDEF;
        }
        if (!jw_begin_value(w)) return V_UNDEF;
        if (!jw_quoted(w, val)) return V_UNDEF;
        jw_scalar_done(w);
    } else if (t->len == 6 && memcmp(t->data, "number", 6) == 0) {
        if (!is_num(val)) {
            tandem_throw(tandem_error_new("json: a number event needs a number value"));
            return V_UNDEF;
        }
        if (!jw_begin_value(w)) return V_UNDEF;
        double d = to_double(val);
        char num[64];
        if (d != d || d == (double)INFINITY || d == -(double)INFINITY) {
            if (!jw_put(w, "null", 4)) return V_UNDEF;
        } else {
            tandem_format_double(d, num, sizeof num);
            if (!jw_put(w, num, strlen(num))) return V_UNDEF;
        }
        jw_scalar_done(w);
    } else if (t->len == 7 && memcmp(t->data, "boolean", 7) == 0) {
        if (!is_imm(val) || (imm_code(val) != 0 && imm_code(val) != 1)) {
            tandem_throw(tandem_error_new("json: a boolean event needs true or false"));
            return V_UNDEF;
        }
        if (!jw_begin_value(w)) return V_UNDEF;
        if (imm_code(val) == 1) {
            if (!jw_put(w, "true", 4)) return V_UNDEF;
        } else {
            if (!jw_put(w, "false", 5)) return V_UNDEF;
        }
        jw_scalar_done(w);
    } else if (t->len == 4 && memcmp(t->data, "null", 4) == 0) {
        if (!jw_begin_value(w)) return V_UNDEF;
        if (!jw_put(w, "null", 4)) return V_UNDEF;
        jw_scalar_done(w);
    } else if (t->len == 12 && memcmp(t->data, "document-end", 12) == 0) {
        if (w->depth != 0) {
            tandem_throw(tandem_error_new("json: document-end inside a container"));
            return V_UNDEF;
        }
        if (w->root != 1) {
            tandem_throw(tandem_error_new("json: document-end before a complete document"));
            return V_UNDEF;
        }
        w->root = 2;
    } else {
        tandem_throw(tandem_error_new("json: unknown writer event type"));
        return V_UNDEF;
    }
    if (tandem_exception_flag) return V_UNDEF;
    return tandem_str_new(w->out, w->out_len);
}

bool tandem_jsonwrite_is_handle(Value v) {
    if (tandem_tdm_c_twin()) return tandem_jsonwrite_is_handle_c(v);
    tdm_rt_jsonwrite_load();
    return tdm_export_rt_jsonwrite_jsonwrite_is_handle(V_UNDEF, 1, v, V_UNDEF, V_UNDEF,
                                                      V_UNDEF, V_UNDEF,
                                                      V_UNDEF) == V_TRUE;
}

Value tandem_jsonwrite_writer(Value opts) {
    if (tandem_tdm_c_twin()) return jw_make(opts);
    tdm_rt_jsonwrite_load();
    tandem_tdm_log("jsonwrite writer");
    return tdm_export_rt_jsonwrite_jsonwrite_writer(V_UNDEF, 1, opts, V_UNDEF,
                                                    V_UNDEF, V_UNDEF, V_UNDEF,
                                                    V_UNDEF);
}

Value tandem_jsonwrite_push(Value handle, Value ev) {
    if (!tandem_tdm_c_twin()) {
        tdm_rt_jsonwrite_load();
        tandem_tdm_log("jsonwrite push");
        return tdm_export_rt_jsonwrite_jsonwrite_push(V_UNDEF, 2, handle, ev, V_UNDEF,
                                                     V_UNDEF, V_UNDEF, V_UNDEF);
    }
    JWriter *w = jw_get(handle);
    if (!w) return V_UNDEF;
    Value out = jw_push_event(w, ev);
    if (tandem_exception_flag) return V_UNDEF;
    return out;
}

Value tandem_jsonwrite_end(Value handle) {
    if (!tandem_tdm_c_twin()) {
        tdm_rt_jsonwrite_load();
        tandem_tdm_log("jsonwrite end");
        return tdm_export_rt_jsonwrite_jsonwrite_end(V_UNDEF, 1, handle, V_UNDEF,
                                                    V_UNDEF, V_UNDEF, V_UNDEF,
                                                    V_UNDEF);
    }
    JWriter *w = jw_get(handle);
    if (!w) return V_UNDEF;
    if (w->closed) return tandem_str_new("", 0);
    if (w->depth != 0) {
        tandem_throw(tandem_error_new("json: writer ended inside a container"));
        return V_UNDEF;
    }
    if (w->root == 1) w->root = 2;
    w->closed = true;
    return tandem_str_new("", 0);
}

Value tandem_jsonwrite_close(Value handle) {
    if (!tandem_tdm_c_twin()) {
        tdm_rt_jsonwrite_load();
        tandem_tdm_log("jsonwrite close");
        return tdm_export_rt_jsonwrite_jsonwrite_close(V_UNDEF, 1, handle, V_UNDEF,
                                                      V_UNDEF, V_UNDEF, V_UNDEF,
                                                      V_UNDEF);
    }
    JWriter *w = jw_get(handle);
    if (!w) return V_UNDEF;
    free(w->out);
    memset(w, 0, sizeof *w);
    return V_UNDEF;
}
