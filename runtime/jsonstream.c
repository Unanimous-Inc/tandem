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
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

Value tdm_export_rt_jsonstream_jsonstream_reader(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_jsonstream_jsonstream_push(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_jsonstream_jsonstream_next(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_jsonstream_jsonstream_end(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_jsonstream_jsonstream_done(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_jsonstream_jsonstream_position(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_jsonstream_jsonstream_close(Value, int, Value, Value, Value, Value, Value, Value);
int64_t tdm_rt_jsonstream_load(void);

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
    int root_state;      // 0 expecting a value, 1 a value finished, 2 between documents
    int depth;
    char stack[JS_MAX_DEPTH];
    int state[JS_MAX_DEPTH];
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

// ---- tokens ---------------------------------------------------------------

static bool js_is_ws(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static void js_skip_ws(JStream *j) {
    size_t i = j->pos;
    while (i < j->len && js_is_ws(j->buf[i])) i++;
    if (i > j->pos) js_advance(j, i);
}

static int js_hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void js_utf8_put(char *buf, size_t *len, unsigned cp) {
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

// Reads a complete JSON string starting at `start` (the opening quote). On
// success `after` is the index past the closing quote and *out is the decoded
// text. Returns 0 when the buffer ends inside the string and more input may
// still complete it.
static int js_string(JStream *j, size_t start, char **out, size_t *olen, size_t *after) {
    const char *b = j->buf;
    size_t i = start + 1;
    size_t close = SIZE_MAX;
    while (i < j->len) {
        unsigned char c = (unsigned char)b[i];
        if (c == '"') {
            close = i;
            break;
        }
        if (c == '\\') {
            if (i + 1 >= j->len) break;
            char e = b[i + 1];
            if (e == 'u') {
                if (i + 5 >= j->len) break;
                for (int k = 0; k < 4; k++) {
                    if (js_hex(b[i + 2 + (size_t)k]) < 0) {
                        js_error(j, "invalid \\u escape in string");
                        return -1;
                    }
                }
                i += 6;
                continue;
            }
            if (strchr("\"\\/bfnrt", e) == NULL) {
                js_error(j, "invalid escape sequence in string");
                return -1;
            }
            i += 2;
            continue;
        }
        if (c < 0x20) {
            js_error(j, "unescaped control character in string");
            return -1;
        }
        i++;
    }
    if (close == SIZE_MAX) {
        if (j->closed_input) {
            js_error(j, "unterminated string");
            return -1;
        }
        return 0;
    }
    size_t cap = close - start;
    char *decoded = (char *)malloc(cap + 1);
    if (!decoded) {
        tandem_throw(tandem_error_new("json: out of memory reading"));
        return -1;
    }
    size_t len = 0;
    for (size_t k = start + 1; k < close; k++) {
        char c = b[k];
        if (c != '\\') {
            decoded[len++] = c;
            continue;
        }
        k++;
        char e = b[k];
        switch (e) {
            case '"': decoded[len++] = '"'; break;
            case '\\': decoded[len++] = '\\'; break;
            case '/': decoded[len++] = '/'; break;
            case 'b': decoded[len++] = '\b'; break;
            case 'f': decoded[len++] = '\f'; break;
            case 'n': decoded[len++] = '\n'; break;
            case 'r': decoded[len++] = '\r'; break;
            case 't': decoded[len++] = '\t'; break;
            case 'u': {
                unsigned cp = 0;
                for (int h = 0; h < 4; h++)
                    cp = cp * 16 + (unsigned)js_hex(b[k + 1 + (size_t)h]);
                k += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (k + 6 < close && b[k + 1] == '\\' && b[k + 2] == 'u') {
                        unsigned lo = 0;
                        bool ok = true;
                        for (int h = 0; h < 4; h++) {
                            int v = js_hex(b[k + 3 + (size_t)h]);
                            if (v < 0) ok = false;
                            else lo = lo * 16 + (unsigned)v;
                        }
                        if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            k += 6;
                        } else {
                            free(decoded);
                            js_error(j, "unpaired surrogate in string");
                            return -1;
                        }
                    } else {
                        free(decoded);
                        js_error(j, "unpaired surrogate in string");
                        return -1;
                    }
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    free(decoded);
                    js_error(j, "unpaired surrogate in string");
                    return -1;
                }
                js_utf8_put(decoded, &len, cp);
                break;
            }
            default: break;
        }
    }
    decoded[len] = 0;
    *out = decoded;
    *olen = len;
    *after = close + 1;
    return 1;
}

// Validates and parses a JSON number starting at `start`. The token ends at
// whitespace, a structural character, or the end of the buffer; a token that
// runs into the end of an unfinished buffer waits for more input.
static int js_number(JStream *j, size_t start, Value *out, size_t *after) {
    const char *b = j->buf;
    size_t i = start;
    while (i < j->len) {
        char c = b[i];
        if (js_is_ws(c)) break;
        if (c == ',' || c == ']' || c == '}' || c == ':' || c == '[' || c == '{' ||
            c == '"')
            break;
        i++;
    }
    if (i == j->len && !j->closed_input) return 0;
    size_t p = start;
    if (p < i && b[p] == '-') p++;
    if (p >= i) {
        js_error(j, "invalid number");
        return -1;
    }
    if (b[p] == '0') {
        p++;
    } else if (b[p] >= '1' && b[p] <= '9') {
        while (p < i && b[p] >= '0' && b[p] <= '9') p++;
    } else {
        js_error(j, "invalid number");
        return -1;
    }
    if (p < i && b[p] == '.') {
        p++;
        if (p >= i || b[p] < '0' || b[p] > '9') {
            js_error(j, "invalid number");
            return -1;
        }
        while (p < i && b[p] >= '0' && b[p] <= '9') p++;
    }
    if (p < i && (b[p] == 'e' || b[p] == 'E')) {
        p++;
        if (p < i && (b[p] == '+' || b[p] == '-')) p++;
        if (p >= i || b[p] < '0' || b[p] > '9') {
            js_error(j, "invalid number");
            return -1;
        }
        while (p < i && b[p] >= '0' && b[p] <= '9') p++;
    }
    if (p != i) {
        js_error(j, "invalid number");
        return -1;
    }
    size_t n = i - start;
    char stackbuf[64];
    char *tmp = n < sizeof stackbuf ? stackbuf : (char *)malloc(n + 1);
    if (!tmp) {
        tandem_throw(tandem_error_new("json: out of memory reading"));
        return -1;
    }
    memcpy(tmp, b + start, n);
    tmp[n] = 0;
    char *end = NULL;
    double d = strtod(tmp, &end);
    bool ok = end == tmp + n;
    if (tmp != stackbuf) free(tmp);
    if (!ok) {
        js_error(j, "invalid number");
        return -1;
    }
    *out = from_double(d);
    *after = i;
    return 1;
}

static int js_literal(JStream *j, size_t start, const char **type, Value *out, size_t *after) {
    static const struct {
        const char *word;
        const char *type;
        int value; // 0 false, 1 true, 2 null
    } literals[] = {{"true", "boolean", 1},
                    {"false", "boolean", 0},
                    {"null", "null", 2}};
    const char *b = j->buf;
    size_t avail = j->len - start;
    for (size_t w = 0; w < 3; w++) {
        size_t len = strlen(literals[w].word);
        size_t cmp = avail < len ? avail : len;
        if (memcmp(b + start, literals[w].word, cmp) != 0) continue;
        if (avail < len) {
            if (j->closed_input) break;
            return 0;
        }
        *type = literals[w].type;
        *out = literals[w].value == 2 ? V_NULL : literals[w].value ? V_TRUE : V_FALSE;
        *after = start + len;
        return 1;
    }
    if (avail < 5 && !j->closed_input) {
        // "false" or "true"/"null" may still be arriving; only wait when the
        // bytes so far are a prefix of a literal.
        for (size_t w = 0; w < 3; w++) {
            size_t len = strlen(literals[w].word);
            if (avail < len && memcmp(b + start, literals[w].word, avail) == 0) return 0;
        }
    }
    js_error(j, "invalid literal");
    return -1;
}

// Reads one primitive value at the current position. Returns 1 with the value
// and its event type, 0 for more input, -1 on an error.
static int js_scalar(JStream *j, const char **type, Value *val, size_t *after) {
    size_t start = j->pos;
    if (start >= j->len) {
        if (j->closed_input) {
            js_error(j, "unexpected end of input");
            return -1;
        }
        return 0;
    }
    char c = j->buf[start];
    if (c == '"') {
        char *text = NULL;
        size_t len = 0;
        int r = js_string(j, start, &text, &len, after);
        if (r != 1) return r;
        *val = tandem_str_new(text, len);
        free(text);
        *type = "string";
        return 1;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        int r = js_number(j, start, val, after);
        if (r != 1) return r;
        *type = "number";
        return 1;
    }
    if (c == 't' || c == 'f' || c == 'n')
        return js_literal(j, start, type, val, after);
    js_error(j, "unexpected character");
    return -1;
}

// Starts a value at the current position (a structural byte or a scalar),
// emitting its begin event or scalar event. The caller has already set the
// enclosing frame's state to "after value".
static int js_value(JStream *j, Value *out) {
    if (j->pos >= j->len) {
        if (!j->closed_input) return 0;
        js_error(j, "unexpected end of input");
        return -1;
    }
    char c = j->buf[j->pos];
    if (c == '{' || c == '[') {
        if (j->depth >= j->maxdepth) {
            char msg[96];
            snprintf(msg, sizeof msg, "nesting exceeds the reader depth limit of %d", j->maxdepth);
            js_error(j, msg);
            return -1;
        }
        js_advance(j, j->pos + 1);
        j->stack[j->depth] = c == '{' ? 'o' : 'a';
        j->state[j->depth] = 0;
        j->depth++;
        *out = js_event(c == '{' ? "begin-object" : "begin-array", false, V_NULL);
        return 1;
    }
    const char *type = NULL;
    Value val = V_UNDEF;
    size_t after = j->pos;
    int r = js_scalar(j, &type, &val, &after);
    if (r <= 0) return r;
    js_advance(j, after);
    *out = js_event(type, true, val);
    return 1;
}

// The next event, or 0 when more input is needed. Containers emit their begin
// and end events, object member names are `key` events, and every completed
// top-level value is followed by a `document-end` event.
static int js_next(JStream *j, Value *out) {
    if (j->done) return 0;
    for (;;) {
        js_skip_ws(j);
        if (j->root_state == 1) {
            j->root_state = 2;
            *out = js_event("document-end", false, V_NULL);
            return 1;
        }
        if (j->depth == 0) {
            if (j->pos >= j->len) {
                if (!j->closed_input) return 0;
                j->done = true;
                return 0;
            }
            int r = js_value(j, out);
            if (r != 1) return r;
            if (j->depth == 0) j->root_state = 1;
            return 1;
        }
        int top = j->depth - 1;
        char kind = j->stack[top];
        int st = j->state[top];
        if (kind == 'a') {
            if (st == 0 || st == 2) {
                if (j->pos >= j->len) {
                    if (!j->closed_input) return 0;
                    js_error(j, "unexpected end of input");
                    return -1;
                }
                char c = j->buf[j->pos];
                if (c == ']' && st == 0) {
                    js_advance(j, j->pos + 1);
                    j->depth--;
                    if (j->depth == 0) j->root_state = 1;
                    *out = js_event("end-array", false, V_NULL);
                    return 1;
                }
                if (c == ']' && st == 2) {
                    js_error(j, "trailing comma in array");
                    return -1;
                }
                if (c == '}' || c == ',' || c == ':') {
                    js_error(j, "expected a value");
                    return -1;
                }
                int r = js_value(j, out);
                if (r == 1) j->state[top] = 1;
                return r;
            }
            // st == 1: after a value, expect ',' or ']'
            if (j->pos >= j->len) {
                if (!j->closed_input) return 0;
                js_error(j, "unexpected end of input");
                return -1;
            }
            char c = j->buf[j->pos];
            if (c == ',') {
                js_advance(j, j->pos + 1);
                j->state[top] = 2;
                continue;
            }
            if (c == ']') {
                js_advance(j, j->pos + 1);
                j->depth--;
                if (j->depth == 0) j->root_state = 1;
                *out = js_event("end-array", false, V_NULL);
                return 1;
            }
            js_error(j, "expected ',' or ']'");
            return -1;
        }
        // object frame
        if (st == 0 || st == 4) {
            if (j->pos >= j->len) {
                if (!j->closed_input) return 0;
                js_error(j, "unexpected end of input");
                return -1;
            }
            char c = j->buf[j->pos];
            if (c == '}' && st == 0) {
                js_advance(j, j->pos + 1);
                j->depth--;
                if (j->depth == 0) j->root_state = 1;
                *out = js_event("end-object", false, V_NULL);
                return 1;
            }
            if (c == '}' && st == 4) {
                js_error(j, "trailing comma in object");
                return -1;
            }
            if (c != '"') {
                js_error(j, "expected a string key");
                return -1;
            }
            char *text = NULL;
            size_t len = 0, after = j->pos;
            int r = js_string(j, j->pos, &text, &len, &after);
            if (r <= 0) return r;
            js_advance(j, after);
            j->state[top] = 1;
            *out = js_event("key", true, tandem_str_new(text, len));
            free(text);
            return 1;
        }
        if (st == 1) {
            if (j->pos >= j->len) {
                if (!j->closed_input) return 0;
                js_error(j, "unexpected end of input");
                return -1;
            }
            if (j->buf[j->pos] != ':') {
                js_error(j, "expected ':' after an object key");
                return -1;
            }
            js_advance(j, j->pos + 1);
            j->state[top] = 2;
            continue;
        }
        if (st == 2) {
            if (j->pos >= j->len) {
                if (!j->closed_input) return 0;
                js_error(j, "unexpected end of input");
                return -1;
            }
            char c = j->buf[j->pos];
            if (c == '}' || c == ',' || c == ']') {
                js_error(j, "expected a value");
                return -1;
            }
            int r = js_value(j, out);
            if (r == 1) j->state[top] = 3;
            return r;
        }
        // st == 3: after a value, expect ',' or '}'
        if (j->pos >= j->len) {
            if (!j->closed_input) return 0;
            js_error(j, "unexpected end of input");
            return -1;
        }
        char c = j->buf[j->pos];
        if (c == ',') {
            js_advance(j, j->pos + 1);
            j->state[top] = 4;
            continue;
        }
        if (c == '}') {
            js_advance(j, j->pos + 1);
            j->depth--;
            if (j->depth == 0) j->root_state = 1;
            *out = js_event("end-object", false, V_NULL);
            return 1;
        }
        js_error(j, "expected ',' or '}'");
        return -1;
    }
}

Value tandem_jstream_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a2;
    if (!tandem_tdm_c_twin()) {
        switch (id) {
        case M_JSTREAM_READER:
            tdm_rt_jsonstream_load();
            tandem_tdm_log("jsonstream reader");
            return tdm_export_rt_jsonstream_jsonstream_reader(V_UNDEF, 1, a0, V_UNDEF,
                                                              V_UNDEF, V_UNDEF, V_UNDEF,
                                                              V_UNDEF);
        case M_JSTREAM_WRITER:
            return tandem_jsonwrite_writer(a0);
        case M_JSTREAM_PUSH:
            if (tandem_jsonwrite_is_handle(a0)) return tandem_jsonwrite_push(a0, a1);
            tdm_rt_jsonstream_load();
            tandem_tdm_log("jsonstream push");
            return tdm_export_rt_jsonstream_jsonstream_push(V_UNDEF, 2, a0, a1, V_UNDEF,
                                                            V_UNDEF, V_UNDEF, V_UNDEF);
        case M_JSTREAM_NEXT:
            tdm_rt_jsonstream_load();
            tandem_tdm_log("jsonstream next");
            return tdm_export_rt_jsonstream_jsonstream_next(V_UNDEF, 1, a0, V_UNDEF,
                                                            V_UNDEF, V_UNDEF, V_UNDEF,
                                                            V_UNDEF);
        case M_JSTREAM_END:
            if (tandem_jsonwrite_is_handle(a0)) return tandem_jsonwrite_end(a0);
            tdm_rt_jsonstream_load();
            tandem_tdm_log("jsonstream end");
            return tdm_export_rt_jsonstream_jsonstream_end(V_UNDEF, 1, a0, V_UNDEF,
                                                           V_UNDEF, V_UNDEF, V_UNDEF,
                                                           V_UNDEF);
        case M_JSTREAM_DONE:
            tdm_rt_jsonstream_load();
            tandem_tdm_log("jsonstream done");
            return tdm_export_rt_jsonstream_jsonstream_done(V_UNDEF, 1, a0, V_UNDEF,
                                                            V_UNDEF, V_UNDEF, V_UNDEF,
                                                            V_UNDEF);
        case M_JSTREAM_CLOSE:
            if (tandem_jsonwrite_is_handle(a0)) return tandem_jsonwrite_close(a0);
            tdm_rt_jsonstream_load();
            tandem_tdm_log("jsonstream close");
            return tdm_export_rt_jsonstream_jsonstream_close(V_UNDEF, 1, a0, V_UNDEF,
                                                             V_UNDEF, V_UNDEF, V_UNDEF,
                                                             V_UNDEF);
        case M_JSTREAM_POSITION:
            tdm_rt_jsonstream_load();
            tandem_tdm_log("jsonstream position");
            return tdm_export_rt_jsonstream_jsonstream_position(V_UNDEF, 1, a0,
                                                                V_UNDEF, V_UNDEF, V_UNDEF,
                                                                V_UNDEF, V_UNDEF);
        default:
            break;
        }
    }
    switch (id) {
    case M_JSTREAM_READER:
        return js_make_reader(a0);
    case M_JSTREAM_WRITER:
        return tandem_jsonwrite_writer(a0);
    case M_JSTREAM_PUSH: {
        if (tandem_jsonwrite_is_handle(a0)) return tandem_jsonwrite_push(a0, a1);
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
        if (tandem_jsonwrite_is_handle(a0)) return tandem_jsonwrite_end(a0);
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
        if (tandem_jsonwrite_is_handle(a0)) return tandem_jsonwrite_close(a0);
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
