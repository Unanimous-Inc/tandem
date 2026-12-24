// Arena memory, growable buffers, the int map and error reporting.

#include "tandemc.h"

#include <math.h>

// The runtime formatter, shared so that a folded literal and a printed value
// cannot disagree about notation.
#include "../runtime/numfmt.h"

// ---- arena ---------------------------------------------------------------

typedef struct Chunk {
    struct Chunk *next;
    size_t size;
    size_t used;
    char data[];
} Chunk;

static Chunk *chunks = NULL;

void *arena_alloc(size_t size) {
    size = (size + 15u) & ~(size_t)15u;
    Chunk *c = chunks;
    if (!c || c->size - c->used < size) {
        size_t want = (size_t)1 << 20;
        while (want < size) want *= 2;
        c = (Chunk *)malloc(sizeof(Chunk) + want);
        if (!c) {
            fprintf(stderr, "tandem: out of memory\n");
            exit(1);
        }
        c->next = chunks;
        c->size = want;
        c->used = 0;
        chunks = c;
    }
    void *p = c->data + c->used;
    c->used += size;
    return p;
}

void *arena_realloc(void *p, size_t old_size, size_t new_size) {
    void *q = arena_alloc(new_size);
    if (p && old_size) memcpy(q, p, old_size < new_size ? old_size : new_size);
    return q;
}

char *arena_strdup(const char *s) { return arena_strndup(s, strlen(s)); }

char *arena_strndup(const char *s, size_t n) {
    char *out = (char *)arena_alloc(n + 1);
    memcpy(out, s, n);
    out[n] = 0;
    return out;
}

char *str_fmt(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n < 0) n = 0;
    char *out = (char *)arena_alloc((size_t)n + 1);
    vsnprintf(out, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return out;
}

// ---- number formatting ---------------------------------------------------

// The shortest text that reads back as the same double, the way JavaScript
// prints numbers. The runtime formats values the same way.
void tandem_format_number(double d, char *buf, size_t cap) {
    if (d != d) {
        snprintf(buf, cap, "NaN");
        return;
    }
    if (d == 0.0) {
        snprintf(buf, cap, "0");
        return;
    }
    if (d == (double)INFINITY) {
        snprintf(buf, cap, "Infinity");
        return;
    }
    if (d == -(double)INFINITY) {
        snprintf(buf, cap, "-Infinity");
        return;
    }
    // Below 2^53 the double is an exact integer and "%.0f" prints the digits
    // the runtime's own small-integer path prints. At 2^53 and above the double
    // is not exact, and "%.0f" prints its binary value where the reference -- and
    // `format_double_len` in the runtime -- print the shortest text that reads
    // back as the same double: 12345678901234567890 came out ...168 here and
    // ...000 in a printed value, so the fast path stops where the runtime's does.
    if (d == floor(d) && fabs(d) < 9007199254740992.0) {
        snprintf(buf, cap, "%.0f", d);
        return;
    }
    tandem_numfmt(d, buf, cap);
}

// ---- text buffers --------------------------------------------------------

void buf_init(Buf *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void buf_reserve(Buf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return;
    size_t want = b->cap ? b->cap * 2 : 256;
    while (want < b->len + extra + 1) want *= 2;
    b->data = (char *)realloc(b->data, want);
    if (!b->data) {
        fprintf(stderr, "tandem: out of memory\n");
        exit(1);
    }
    b->cap = want;
}

void buf_add(Buf *b, const char *s, size_t n) {
    buf_reserve(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

void buf_str(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }

void buf_char(Buf *b, char c) { buf_add(b, &c, 1); }

void buf_vprintf(Buf *b, const char *fmt, va_list ap) {
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n < 0) return;
    buf_reserve(b, (size_t)n);
    vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
    b->len += (size_t)n;
}

void buf_printf(Buf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n < 0) {
        va_end(ap);
        return;
    }
    buf_reserve(b, (size_t)n);
    vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}

// ---- int map -------------------------------------------------------------

// Open addressing with linear probing; key 0 marks an empty slot, so callers
// must not use 0 as a key (symbol ids start at 1).

static uint32_t imap_hash(int key) {
    uint32_t x = (uint32_t)key;
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

void *imap_get(const IntMap *m, int key) {
    if (!m->cap) return NULL;
    int mask = m->cap - 1;
    for (int i = (int)(imap_hash(key) & (uint32_t)mask);; i = (i + 1) & mask) {
        if (m->keys[i] == key) return m->vals[i];
        if (m->keys[i] == 0) return NULL;
    }
}

void imap_put(IntMap *m, int key, void *val) {
    if (m->len * 2 >= m->cap) {
        int old_cap = m->cap;
        int *old_keys = m->keys;
        void **old_vals = m->vals;
        m->cap = old_cap ? old_cap * 2 : 16;
        m->keys = (int *)calloc((size_t)m->cap, sizeof(int));
        m->vals = (void **)calloc((size_t)m->cap, sizeof(void *));
        m->len = 0;
        for (int i = 0; i < old_cap; i++) {
            if (old_keys[i]) imap_put(m, old_keys[i], old_vals[i]);
        }
        free(old_keys);
        free(old_vals);
    }
    int mask = m->cap - 1;
    int i = (int)(imap_hash(key) & (uint32_t)mask);
    while (m->keys[i] && m->keys[i] != key) i = (i + 1) & mask;
    if (!m->keys[i]) m->len++;
    m->keys[i] = key;
    m->vals[i] = val;
}

// ---- string map ----------------------------------------------------------

static uint32_t str_hash(const char *s) {
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

void strmap_init(StrMap *m) {
    m->keys = NULL;
    m->vals = NULL;
    m->cap = 0;
    m->len = 0;
}

int strmap_get(const StrMap *m, const char *key) {
    if (!m->cap) return -1;
    int mask = m->cap - 1;
    for (int i = (int)(str_hash(key) & (uint32_t)mask);; i = (i + 1) & mask) {
        if (!m->keys[i]) return -1;
        if (strcmp(m->keys[i], key) == 0) return m->vals[i];
    }
}

void strmap_put(StrMap *m, const char *key, int val) {
    if (m->len * 2 >= m->cap) {
        int old_cap = m->cap;
        char **old_keys = m->keys;
        int *old_vals = m->vals;
        m->cap = old_cap ? old_cap * 2 : 16;
        m->keys = (char **)calloc((size_t)m->cap, sizeof(char *));
        m->vals = (int *)calloc((size_t)m->cap, sizeof(int));
        m->len = 0;
        for (int i = 0; i < old_cap; i++) {
            if (old_keys[i]) strmap_put(m, old_keys[i], old_vals[i]);
        }
        free(old_keys);
        free(old_vals);
    }
    int mask = m->cap - 1;
    int i = (int)(str_hash(key) & (uint32_t)mask);
    while (m->keys[i] && strcmp(m->keys[i], key) != 0) i = (i + 1) & mask;
    if (!m->keys[i]) {
        m->keys[i] = arena_strdup(key);
        m->len++;
    }
    m->vals[i] = val;
}

// ---- errors --------------------------------------------------------------

int g_depth = 0;
int g_parse_errors = 0;
ErrFrame *g_err_frame = NULL;
char g_err_msg[2048];
int g_err_line = 0;
int g_err_col = 0;
const char *g_err_file = NULL;

void compile_error(int line, int col, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_err_msg, sizeof g_err_msg, fmt, ap);
    va_end(ap);
    g_err_line = line;
    g_err_col = col;
    if (g_err_frame) longjmp(g_err_frame->env, 1);
    if (line > 0)
        fprintf(stderr, "%s:%d:%d: %s\n", g_err_file ? g_err_file : "tandem",
                line, col, g_err_msg);
    else
        fprintf(stderr, "%s: %s\n", g_err_file ? g_err_file : "tandem", g_err_msg);
    exit(1);
}

void fatal_error(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "tandem: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}
