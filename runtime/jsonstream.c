// Streaming JSON reader: incrementally parse JSON text pushed in chunks.
//
// JSON.parse reads one whole document into a value. This reader is fed text
// with JSON.push and pulled one event at a time with JSON.next, so a caller
// can consume a large document or a JSON Lines sequence without building the
// whole tree. Only the unconsumed tail of the input and the nesting stack are
// held between calls.
//
// A reader handle is an opaque positive number, like a stream handle.

#include "tandem.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define JS_MAX_HANDLES 32
#define JS_MAX_DEPTH 256

typedef struct {
    bool used;
    char *buf;
    size_t len, cap;
    size_t pos;
    size_t offset;
    int line, col;
    int maxdepth;
    bool closed_input;
    bool done;
} JStream;

static JStream g_jstreams[JS_MAX_HANDLES];

static JStream *js_get(Value v) {
    if (!is_num(v)) {
        tandem_throw(tandem_error_new("json: reader handle must be a number"));
        return NULL;
    }
    double d = to_double(v);
    if (d != floor(d) || d < 1 || d > JS_MAX_HANDLES) {
        tandem_throw(tandem_error_new("json: unknown reader handle"));
        return NULL;
    }
    JStream *j = &g_jstreams[(int)d - 1];
    if (!j->used) {
        tandem_throw(tandem_error_new("json: unknown reader handle"));
        return NULL;
    }
    return j;
}

static void js_error(JStream *j, const char *msg) {
    char buf[256];
    snprintf(buf, sizeof buf, "json: line %d column %d: %s", j->line, j->col, msg);
    tandem_throw(tandem_error_new(buf));
}

static void js_reserve(JStream *j, size_t need) {
    if (need <= j->cap) return;
    size_t cap = j->cap ? j->cap : 256;
    while (cap < need) cap *= 2;
    char *d = (char *)realloc(j->buf, cap);
    if (!d) {
        tandem_throw(tandem_error_new("json: out of memory reading"));
        return;
    }
    j->buf = d;
    j->cap = cap;
}

static void js_compact(JStream *j) {
    if (j->pos == 0) return;
    if (j->pos == j->len) {
        j->pos = j->len = 0;
        return;
    }
    if (j->pos >= 4096) {
        memmove(j->buf, j->buf + j->pos, j->len - j->pos);
        j->len -= j->pos;
        j->pos = 0;
    }
}

static void js_advance(JStream *j, size_t to) {
    while (j->pos < to) {
        char c = j->buf[j->pos++];
        j->offset++;
        if (c == '\n') {
            j->line++;
            j->col = 1;
        } else {
            j->col++;
        }
    }
    js_compact(j);
}

static Value js_make_reader(Value opts) {
    int maxdepth = 128;
    if (is_objmap(opts)) {
        ObjMap *m = (ObjMap *)to_ptr(opts);
        Value dv = V_UNDEF;
        for (uint32_t i = 0; i < m->len; i++) {
            if (strcmp(m->keys[i], "depth") == 0) dv = m->vals[i];
        }
        if (dv != V_UNDEF) {
            if (!is_num(dv)) {
                tandem_throw(tandem_error_new("json: reader depth must be a number from 1 to 256"));
                return V_UNDEF;
            }
            double d = to_double(dv);
            if (d != floor(d) || d < 1 || d > JS_MAX_DEPTH) {
                tandem_throw(tandem_error_new("json: reader depth must be a number from 1 to 256"));
                return V_UNDEF;
            }
            maxdepth = (int)d;
        }
    }
    for (int i = 0; i < JS_MAX_HANDLES; i++) {
        JStream *j = &g_jstreams[i];
        if (!j->used) {
            memset(j, 0, sizeof *j);
            j->used = true;
            j->maxdepth = maxdepth;
            j->line = 1;
            j->col = 1;
            return from_double((double)(i + 1));
        }
    }
    tandem_throw(tandem_error_new("json: too many open readers"));
    return V_UNDEF;
}

static Value js_push(JStream *j, Value chunk) {
    if (!is_str(chunk)) {
        tandem_throw(tandem_error_new("Type error: JSON.push expects a string"));
        return V_UNDEF;
    }
    if (j->closed_input) {
        tandem_throw(tandem_error_new("json: cannot push after JSON.end"));
        return V_UNDEF;
    }
    if (j->done) {
        tandem_throw(tandem_error_new("json: the reader is done"));
        return V_UNDEF;
    }
    Str *s = str_view(chunk);
    js_reserve(j, j->len + s->len);
    if (tandem_exception_flag) return V_UNDEF;
    if (s->len) memcpy(j->buf + j->len, s->data, s->len);
    j->len += s->len;
    return from_double((double)(j->len - j->pos));
}

static Value js_position(JStream *j) {
    Value o = tandem_objmap_new();
    tandem_objmap_set(o, "offset", from_double((double)j->offset));
    tandem_objmap_set(o, "line", from_double((double)j->line));
    tandem_objmap_set(o, "column", from_double((double)j->col));
    return o;
}

static Value js_event(const char *type, bool has_value, Value v) {
    Value o = tandem_objmap_new();
    tandem_objmap_set(o, "type", tandem_str_new(type, strlen(type)));
    if (has_value) tandem_objmap_set(o, "value", v);
    return o;
}

// The next event, or 0 when more input is needed (the scanner is filled in by
// the following commits).
static int js_next(JStream *j, Value *out) {
    (void)j;
    (void)out;
    return 0;
}

Value tandem_jstream_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a2;
    switch (id) {
    case M_JSTREAM_READER:
        return js_make_reader(a0);
    case M_JSTREAM_PUSH: {
        JStream *j = js_get(a0);
        if (!j) return V_UNDEF;
        return js_push(j, a1);
    }
    case M_JSTREAM_NEXT: {
        JStream *j = js_get(a0);
        if (!j) return V_UNDEF;
        Value out = V_UNDEF;
        int r = js_next(j, &out);
        if (r < 0 || tandem_exception_flag) return V_UNDEF;
        if (r == 0) return V_NULL;
        return out;
    }
    case M_JSTREAM_END: {
        JStream *j = js_get(a0);
        if (!j) return V_UNDEF;
        j->closed_input = true;
        return V_UNDEF;
    }
    case M_JSTREAM_DONE: {
        JStream *j = js_get(a0);
        if (!j) return V_UNDEF;
        return (j->closed_input && j->pos == j->len) ? V_TRUE : V_FALSE;
    }
    case M_JSTREAM_CLOSE: {
        JStream *j = js_get(a0);
        if (!j) return V_UNDEF;
        free(j->buf);
        memset(j, 0, sizeof *j);
        return V_UNDEF;
    }
    case M_JSTREAM_POSITION: {
        JStream *j = js_get(a0);
        if (!j) return V_UNDEF;
        return js_position(j);
    }
    default:
        tandem_throw(tandem_error_new("json: unknown reader method"));
        return V_UNDEF;
    }
}
