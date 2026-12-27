// Builder: one growable text buffer a program appends into.
//
// The text starts inline in the Builder block so a small builder allocates
// nothing else. When it outgrows the inline area it moves into a normal Str
// block whose capacity doubles; that block is a string, so `take` hands it to
// the program without copying, and `toString` hands it out and copies only
// when the program appends again. The buffer is `BLOCK_KIND_BYTES`: it holds
// bytes, never Values, so the collector scans it like any other block and no
// all-strings or numbers flag is involved.
//
// The only heap pointer the Builder stores is `buf`, at the block start. The
// conservative marker resolves only block-start addresses, so pointing at the
// Str header (not its data) is what keeps the text alive while the builder is.

#include "tandem.h"
#include <math.h>

#define BUILD_INLINE 32u
#define BUILD_INLINE_MAX (BUILD_INLINE - 1u) // the NUL takes the last byte
#define BUILD_ASCII 1u

typedef struct Builder {
    Obj h;           // 0: tag T_BUILDER, size
    Str *buf;        // 8: NULL while inline; else the backing Str (block start)
    uint32_t len;    // 16: bytes written while inline (buf->len when buf is set)
    uint32_t cplen;  // 20: code points while inline (buf->cplen when buf is set)
    uint32_t flags;  // 24: BUILD_ASCII while inline
    uint32_t shared; // 28: buf has been handed out by toString
    char inl[BUILD_INLINE]; // 32: the inline first block
} Builder;

Value tandem_Builder_class = 0;

static inline Builder *as_builder(Value v) { return (Builder *)to_ptr(v); }

// The emitted counted-append path passes the Builder instance; the methods
// unwrap the instance themselves.
static inline Builder *inst_builder(Value inst) {
    return as_builder(as_inst(inst)->fields[0]);
}

static size_t b_len(Builder *b) { return b->buf ? b->buf->len : b->len; }
static uint32_t b_cplen(Builder *b) { return b->buf ? b->buf->cplen : b->cplen; }
static bool b_ascii(Builder *b) {
    return b->buf ? (b->buf->cap & STR_ASCII) != 0 : (b->flags & BUILD_ASCII) != 0;
}
static char *b_data(Builder *b) { return b->buf ? b->buf->data : b->inl; }
static size_t b_cap(Builder *b) {
    return b->buf ? STR_CAP(b->buf->cap) : BUILD_INLINE_MAX;
}

static void b_set_len(Builder *b, uint32_t n) {
    if (b->buf) b->buf->len = n;
    else b->len = n;
}
static void b_set_cplen(Builder *b, uint32_t n) {
    if (b->buf) b->buf->cplen = n;
    else b->cplen = n;
}
static void b_set_ascii(Builder *b, bool a) {
    if (b->buf) {
        if (a) b->buf->cap |= STR_ASCII;
        else b->buf->cap &= ~STR_ASCII;
    } else {
        if (a) b->flags |= BUILD_ASCII;
        else b->flags &= ~BUILD_ASCII;
    }
}

static size_t block_size_for(size_t cap) {
    return (sizeof(Str) + cap + 1 + 7u) & ~(size_t)7u;
}

// Move the text into a Str block with room for `need` bytes, doubling from 64.
// A buffer that was handed to the program by toString is first detached: the
// handed-out string keeps the old block and the builder continues in a copy.
static void builder_grow(Builder *b, size_t need) {
    if (!b->buf) {
        size_t cap = 64;
        while (cap < need) cap *= 2;
        Str *s = tandem_str_alloc(cap);
        s->cap = (uint32_t)cap | STR_OWNED | ((b->flags & BUILD_ASCII) ? STR_ASCII : 0);
        memcpy(s->data, b->inl, b->len);
        s->data[b->len] = 0;
        s->len = b->len;
        s->cplen = b->cplen;
        b->buf = s;
        return;
    }
    Str *s = b->buf;
    if (b->shared) {
        size_t cap = 64;
        while (cap < need || cap < (size_t)s->len * 2) cap *= 2;
        Str *n = tandem_str_alloc(cap);
        n->cap = (uint32_t)cap | STR_OWNED | (s->cap & STR_ASCII);
        memcpy(n->data, s->data, s->len);
        n->data[s->len] = 0;
        n->len = s->len;
        n->cplen = s->cplen;
        b->buf = n;
        b->shared = 0;
        return;
    }
    size_t oldcap = STR_CAP(s->cap);
    size_t cap = oldcap < 64 ? 64 : oldcap;
    while (cap < need) cap *= 2;
    uint32_t keep = s->cap & (STR_OWNED | STR_ASCII);
    if (tandem_alloc_extend_tail(s, block_size_for(oldcap), block_size_for(cap))) {
        s->cap = (uint32_t)cap | keep;
        return;
    }
    Str *n = tandem_str_alloc(cap);
    n->cap = (uint32_t)cap | keep | STR_OWNED;
    memcpy(n->data, s->data, s->len);
    n->data[s->len] = 0;
    n->len = s->len;
    n->cplen = s->cplen;
    b->buf = n;
}

// Append raw bytes. `ascii_piece` says every byte is ASCII; the code-point
// count of the piece is `piece_cp` when `piece_cp_known`, else unknown.
static void builder_put(Builder *b, const char *data, size_t n, bool ascii_piece,
                        uint32_t piece_cp, bool piece_cp_known) {
    if (n == 0) return;
    size_t len = b_len(b);
    size_t need = len + n;
    if (b->shared || need > b_cap(b)) builder_grow(b, need);
    char *dst = b_data(b) + len;
    tandem_copy_short(dst, data, n);
    uint32_t cp = b_cplen(b);
    if (cp != STR_CPLEN_UNKNOWN) {
        if (ascii_piece) cp += (uint32_t)n;
        else if (piece_cp_known) cp += piece_cp;
        else cp = STR_CPLEN_UNKNOWN;
    }
    b_set_cplen(b, cp);
    // The one line that keeps the ASCII flag honest: a piece that is not all
    // ASCII clears it and nothing sets it back until the text is reset.
    b_set_ascii(b, b_ascii(b) && ascii_piece);
    b_set_len(b, (uint32_t)need);
    b_data(b)[need] = 0;
}

// The bytes a piece stands for, and whether they are ASCII. A literal carries
// no capacity word to hold the flag, so its bytes answer for it, the same rule
// tandem_str_append follows.
static bool piece_is_ascii(Str *p) {
    if (p->cap & STR_ASCII) return true;
    if (p->cap == 0) return tandem_str_bytes_are_ascii(p->data, p->len);
    return false;
}

static Str *value_as_str(Value v) {
    if (is_str(v)) return str_view(v);
    return str_view(tandem_str_from_value(v));
}

Value tandem_builder_new(void) {
    Builder *b = (Builder *)tandem_alloc(sizeof(Builder));
    b->h.tag = T_BUILDER;
    b->h.size = sizeof(Builder);
    b->buf = NULL;
    b->len = 0;
    b->cplen = 0;
    b->flags = BUILD_ASCII;
    b->shared = 0;
    b->inl[0] = 0;
    return ptr_value(b);
}

void tandem_builder_append_value(Value bv, Value piece) {
    Builder *b = as_builder(bv);
    Str *p = value_as_str(piece);
    builder_put(b, p->data, p->len, piece_is_ascii(p), p->cplen,
                p->cplen != STR_CPLEN_UNKNOWN);
}

void tandem_builder_append_cp(Value bv, uint32_t cp) {
    Builder *b = as_builder(bv);
    char buf[4];
    size_t n = tandem_utf8_encode(cp, buf);
    builder_put(b, buf, n, n == 1 || cp < 0x80, 1, true);
}

void tandem_builder_clear(Value bv) {
    Builder *b = as_builder(bv);
    if (b->buf && b->shared) {
        // The old block belongs to the string the program was handed; the
        // builder starts over in its inline block.
        b->buf = NULL;
        b->shared = 0;
        b->len = 0;
        b->cplen = 0;
        b->flags = BUILD_ASCII;
        b->inl[0] = 0;
        return;
    }
    if (b->buf) {
        Str *s = b->buf;
        s->len = 0;
        s->cplen = 0;
        s->cap = (uint32_t)STR_CAP(s->cap) | STR_OWNED | STR_ASCII;
        s->data[0] = 0;
        return;
    }
    b->len = 0;
    b->cplen = 0;
    b->flags = BUILD_ASCII;
    b->inl[0] = 0;
}

double tandem_builder_len(Value bv) {
    Builder *b = as_builder(bv);
    uint32_t cp = b_cplen(b);
    if (cp != STR_CPLEN_UNKNOWN) return (double)cp;
    // Unknown: count the bytes that begin a code point (not a continuation).
    const unsigned char *p = (const unsigned char *)b_data(b);
    size_t n = b_len(b);
    size_t count = 0;
    for (size_t i = 0; i < n; i++)
        if ((p[i] & 0xC0) != 0x80) count++;
    b_set_cplen(b, (uint32_t)count);
    return (double)count;
}

// Copies the text into a fresh exact Str (used for an inline buffer).
static Value builder_copy_inline(Builder *b) {
    Str *s = tandem_str_alloc(b->len);
    if (b->len) memcpy(s->data, b->inl, b->len);
    s->data[b->len] = 0;
    s->len = b->len;
    s->cplen = b->cplen;
    if (b->flags & BUILD_ASCII) s->cap |= STR_ASCII;
    return ptr_value(s);
}

Value tandem_builder_to_string(Value bv) {
    Builder *b = as_builder(bv);
    if (!b->buf) return builder_copy_inline(b);
    Str *s = b->buf;
    if (!b->shared) {
        s->cap &= ~STR_OWNED;
        b->shared = 1;
    }
    return ptr_value(s);
}

Value tandem_builder_take(Value bv) {
    Builder *b = as_builder(bv);
    Value out;
    if (b->buf) {
        Str *s = b->buf;
        s->cap &= ~STR_OWNED;
        out = ptr_value(s);
    } else {
        out = builder_copy_inline(b);
    }
    b->buf = NULL;
    b->shared = 0;
    b->len = 0;
    b->cplen = 0;
    b->flags = BUILD_ASCII;
    b->inl[0] = 0;
    return out;
}

// ---- counted literal appends -----------------------------------------------
//
// The emitter reserves room for a whole counted loop of `b.append("lit")`
// before it starts, asks for the write cursor, stores the literal bytes
// itself and ends the run. Nothing allocates or can raise between begin and
// end, so the raw cursor stays inside the reserved block.
// Write `total` bytes built from repeating the `lit_bytes`-byte little-endian
// pattern in `bits`. The running loop this replaces did one 4-byte store per
// piece; a qword at a time with a tail is the same bytes without the loop.
static void builder_fill_pattern(char *dst, size_t total, uint64_t bits,
                                 int lit_bytes) {
    char pat32[32];
    for (int i = 0; i < 32; i += lit_bytes) {
        for (int j = 0; j < lit_bytes; j++) {
            pat32[i + j] = (char)((bits >> (8 * j)) & 0xffu);
        }
    }
    size_t i = 0;
    while (i + 32 <= total) {
        memcpy(dst + i, pat32, 32);
        i += 32;
    }
    if (i + 16 <= total) {
        memcpy(dst + i, pat32, 16);
        i += 16;
    }
    if (i + 8 <= total) {
        memcpy(dst + i, pat32, 8);
        i += 8;
    }
    if (i + 4 <= total) {
        memcpy(dst + i, pat32, 4);
        i += 4;
    }
    if (i + 2 <= total) {
        memcpy(dst + i, pat32, 2);
        i += 2;
    }
    if (i < total) dst[i] = pat32[0];
}

// The whole counted literal loop in one call: work out how many times the
// loop would run, reserve the space once, and fill the pattern. Returns 1 when
// it answered, including the zero-trip case; 0 when the loop has to run
// normally (a count too large to fill here, or no room).
size_t tandem_builder_lit_fill(Value bv, Value from_v, Value to_v,
                               int inclusive, uint64_t bits, int lit_bytes,
                               int ascii) {
    Builder *b = inst_builder(bv);
    double from = to_double(from_v), to = to_double(to_v);
    double count = inclusive ? floor(to - from) + 1.0 : ceil(to - from);
    if (!(count > 0)) return 1;
    if (count > 16777216.0 || lit_bytes <= 0 || lit_bytes > 8) return 0;
    size_t total = (size_t)count * (size_t)lit_bytes;
    size_t len = b_len(b);
    size_t need = len + total;
    if (need < len) return 0;
    size_t want = need > BUILD_INLINE_MAX ? need : (size_t)BUILD_INLINE + 1;
    if (!b->buf || b->shared || need > b_cap(b)) builder_grow(b, want);
    if (!b->buf || need > b_cap(b)) return 0;
    char *dst = b_data(b) + len;
    builder_fill_pattern(dst, total, bits, lit_bytes);
    if (!ascii) {
        b_set_ascii(b, false);
        b_set_cplen(b, STR_CPLEN_UNKNOWN);
    } else {
        uint32_t cp = b_cplen(b);
        if (cp != STR_CPLEN_UNKNOWN) b_set_cplen(b, cp + (uint32_t)total);
    }
    b_set_len(b, (uint32_t)need);
    dst[total] = 0;
    return 1;
}

size_t tandem_builder_lit_begin(Value bv, Value from_v, Value to_v,
                                int inclusive, int lit_bytes, int ascii) {
    Builder *b = inst_builder(bv);
    double from = to_double(from_v), to = to_double(to_v);
    double count = inclusive ? floor(to - from) + 1.0 : ceil(to - from);
    if (!(count > 0)) return 0;
    if (count > 16777216.0 || lit_bytes < 0) return 0;
    size_t total = (size_t)count * (size_t)lit_bytes;
    size_t len = b_len(b);
    size_t need = len + total;
    if (need < len) return 0;
    // The loop writes through a raw cursor into the backing Str, so the
    // builder has to be backed by one: an inline-only builder is grown even
    // for a tiny run.
    size_t want = need > BUILD_INLINE_MAX ? need : (size_t)BUILD_INLINE + 1;
    if (!b->buf || b->shared || need > b_cap(b)) builder_grow(b, want);
    if (!b->buf || need > b_cap(b)) return 0;
    if (!ascii) {
        b_set_ascii(b, false);
        b_set_cplen(b, STR_CPLEN_UNKNOWN);
    }
    return total;
}

size_t tandem_builder_lit_cursor(Value bv) {
    Builder *b = inst_builder(bv);
    return (size_t)(uintptr_t)(b_data(b) + b_len(b));
}

void tandem_builder_lit_end(Value bv, size_t total, int ascii) {
    Builder *b = inst_builder(bv);
    size_t len = b_len(b) + total;
    if (ascii) {
        uint32_t cp = b_cplen(b);
        if (cp != STR_CPLEN_UNKNOWN) b_set_cplen(b, cp + (uint32_t)total);
    }
    b_set_len(b, (uint32_t)len);
    b_data(b)[len] = 0;
}

// ---- the class -------------------------------------------------------------

#define NATIVE(name)                                                           \
    static Value name(Value self, int argc, Value a0, Value a1, Value a2,       \
                      Value a3, Value a4, Value a5)

static Value builder_native(void *code, int min, int max) {
    return tandem_closure_new(code, (uint32_t)max, FN_BUILTIN, 0, (uint32_t)min,
                              (uint32_t)max);
}

NATIVE(builder_ctor) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    as_inst(self)->fields[0] = tandem_builder_new();
    return V_UNDEF;
}

NATIVE(builder_append_m) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    tandem_builder_append_value(as_inst(self)->fields[0], a0);
    return self;
}

NATIVE(builder_clear_m) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    tandem_builder_clear(as_inst(self)->fields[0]);
    return V_UNDEF;
}

NATIVE(builder_len_m) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return from_double(tandem_builder_len(as_inst(self)->fields[0]));
}

NATIVE(builder_to_string_m) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_builder_to_string(as_inst(self)->fields[0]);
}

NATIVE(builder_take_m) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_builder_take(as_inst(self)->fields[0]);
}

void tandem_builder_init(void) {
    static const char *builder_fields[] = {"__buf"};
    tandem_Builder_class =
        tandem_class_new("Builder", V_UNDEF, 1, builder_fields, 0, NULL);
    tandem_class_set_ctor(tandem_Builder_class,
                          builder_native((void *)builder_ctor, 0, 0));
    tandem_class_add_method(tandem_Builder_class, "append",
                            builder_native((void *)builder_append_m, 1, 1),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Builder_class, "clear",
                            builder_native((void *)builder_clear_m, 0, 0),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Builder_class, "len",
                            builder_native((void *)builder_len_m, 0, 0),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Builder_class, "toString",
                            builder_native((void *)builder_to_string_m, 0, 0),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Builder_class, "take",
                            builder_native((void *)builder_take_m, 0, 0),
                            METHOD_INSTANCE);
}
