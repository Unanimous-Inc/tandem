// Unicode text operations: normalization, case mapping, and display width.
//
// A Tandem string is UTF-8 bytes and there is no locale anywhere in the
// runtime, so "the same text" has to mean the same bytes. These functions make
// that possible: the four normalization forms of UAX #15 over tables generated
// from the Unicode database (runtime/unicode_norm_tables.h), the full case
// mappings and the case folding that a caseless comparison needs, and a
// width/truncate pair for anything that lays text out in columns.
//
// Hangul is algorithmic in UAX #15 (section 3.12), so the syllables are
// composed and decomposed here instead of in the tables, and the width
// classification keeps its three sets there too.

#define _GNU_SOURCE
#include "tandem.h"

#include <stdlib.h>
#include <string.h>

// The shapes the generated tables are written in.
typedef struct {
    uint32_t cp;
    uint32_t offset;
    uint16_t len;
    uint8_t compat;
} UniDecomp;

typedef struct {
    uint32_t cp;
    uint8_t ccc;
} UniCombining;

typedef struct {
    uint32_t first;
    uint32_t second;
    uint32_t composite;
} UniCompose;

typedef struct {
    uint32_t cp;
    uint32_t offset;
    uint8_t len;
} UniMapping;

#include "unicode_norm_tables.h"

#define TABLE_COUNT(t) ((size_t)(sizeof t / sizeof t[0]))

// ---- lookups --------------------------------------------------------------

static const UniDecomp *uni_find_decomp(uint32_t cp) {
    size_t lo = 0, hi = TABLE_COUNT(uni_decomp);
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (uni_decomp[mid].cp < cp) lo = mid + 1;
        else hi = mid;
    }
    if (lo < TABLE_COUNT(uni_decomp) && uni_decomp[lo].cp == cp) return &uni_decomp[lo];
    return NULL;
}

static int uni_combining_class(uint32_t cp) {
    size_t lo = 0, hi = TABLE_COUNT(uni_combining);
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (uni_combining[mid].cp < cp) lo = mid + 1;
        else hi = mid;
    }
    if (lo < TABLE_COUNT(uni_combining) && uni_combining[lo].cp == cp)
        return uni_combining[lo].ccc;
    return 0;
}

static const UniCompose *uni_find_compose(uint32_t first, uint32_t second) {
    size_t lo = 0, hi = TABLE_COUNT(uni_compose);
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        const UniCompose *c = &uni_compose[mid];
        if (c->first < first || (c->first == first && c->second < second))
            lo = mid + 1;
        else
            hi = mid;
    }
    const UniCompose *c = &uni_compose[lo];
    if (lo < TABLE_COUNT(uni_compose) && c->first == first && c->second == second)
        return c;
    return NULL;
}

static const UniMapping *uni_find_mapping(const UniMapping *table, size_t n,
                                          uint32_t cp) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (table[mid].cp < cp) lo = mid + 1;
        else hi = mid;
    }
    if (lo < n && table[lo].cp == cp) return &table[lo];
    return NULL;
}

static bool uni_in_ranges(const uint32_t (*ranges)[2], size_t n, uint32_t cp) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (ranges[mid][1] < cp) lo = mid + 1;
        else hi = mid;
    }
    return lo < n && ranges[lo][0] <= cp && cp <= ranges[lo][1];
}

// ---- a code point buffer --------------------------------------------------

typedef struct {
    uint32_t *cp;
    size_t len, cap;
} CpBuf;

static void cp_push(CpBuf *b, uint32_t cp) {
    if (b->len == b->cap) {
        size_t want = b->cap ? b->cap * 2 : 32;
        b->cp = (uint32_t *)realloc(b->cp, want * sizeof *b->cp);
        b->cap = want;
    }
    b->cp[b->len++] = cp;
}

static void cp_clear(CpBuf *b) {
    free(b->cp);
    b->cp = NULL;
    b->len = b->cap = 0;
}

// Decodes a whole string. Every byte ends up in the buffer: an invalid
// sequence is copied as the byte value it is, the way the string methods
// count it, so nothing is lost on the way through.
static void cp_decode(const char *s, size_t len, CpBuf *out) {
    size_t i = 0;
    while (i < len) {
        cp_push(out, tandem_utf8_next(s, len, &i));
    }
}

static Value cp_encode(const CpBuf *b) {
    size_t want = b->len * 4 + 1;
    char *buf = (char *)malloc(want);
    size_t at = 0;
    for (size_t i = 0; i < b->len; i++) at += tandem_utf8_encode(b->cp[i], buf + at);
    Value v = tandem_str_new(buf, at);
    free(buf);
    return v;
}

// ---- decomposition --------------------------------------------------------

static bool uni_is_hangul_syllable(uint32_t cp) {
    return cp >= 0xAC00 && cp <= 0xD7A3;
}

static void uni_decompose_one(uint32_t cp, bool compat, CpBuf *out) {
    if (uni_is_hangul_syllable(cp)) {
        uint32_t s = cp - 0xAC00;
        cp_push(out, 0x1100 + s / 588);
        cp_push(out, 0x1161 + (s % 588) / 28);
        if (s % 28) cp_push(out, 0x11A7 + s % 28);
        return;
    }
    const UniDecomp *d = uni_find_decomp(cp);
    if (!d || (d->compat && !compat)) {
        cp_push(out, cp);
        return;
    }
    for (uint16_t i = 0; i < d->len; i++)
        uni_decompose_one(uni_decomp_pool[d->offset + i], compat, out);
}

// Canonical ordering: a stable sort of each run of non-starters by combining
// class, which is what makes the decomposition canonical rather than merely
// decomposed.
static void uni_reorder(CpBuf *b) {
    for (size_t i = 1; i < b->len; i++) {
        uint32_t cp = b->cp[i];
        int cls = uni_combining_class(cp);
        if (cls == 0) continue;
        size_t j = i;
        while (j > 0) {
            int prev = uni_combining_class(b->cp[j - 1]);
            if (prev <= cls) break;
            b->cp[j] = b->cp[j - 1];
            j--;
        }
        b->cp[j] = cp;
    }
}

static bool uni_compose_pair(uint32_t *starter, uint32_t cp) {
    if (*starter >= 0x1100 && *starter <= 0x1112 && cp >= 0x1161 && cp <= 0x1175) {
        *starter = 0xAC00 + ((*starter - 0x1100) * 21 + (cp - 0x1161)) * 28;
        return true;
    }
    if (uni_is_hangul_syllable(*starter) && (*starter - 0xAC00) % 28 == 0 &&
        cp >= 0x11A8 && cp <= 0x11C2) {
        *starter += cp - 0x11A7;
        return true;
    }
    const UniCompose *c = uni_find_compose(*starter, cp);
    if (!c) return false;
    *starter = c->composite;
    return true;
}

// Canonical composition, in place: a starter absorbs the characters that
// follow it until another starter or a character of equal or lower combining
// class blocks the pair.
static void uni_compose_seq(CpBuf *b) {
    if (b->len == 0) return;
    size_t write = 0;
    size_t starter = (size_t)-1;
    int last = 0;
    for (size_t i = 0; i < b->len; i++) {
        uint32_t cp = b->cp[i];
        int cls = uni_combining_class(cp);
        if (starter != (size_t)-1 && (last == 0 || last < cls)) {
            uint32_t s = b->cp[starter];
            if (uni_compose_pair(&s, cp)) {
                b->cp[starter] = s;
                continue;
            }
        }
        if (cls == 0) starter = write;
        b->cp[write++] = cp;
        last = cls;
    }
    b->len = write;
}

enum { UNI_NFC, UNI_NFD, UNI_NFKC, UNI_NFKD };

static Value uni_normalize(Value text, int form) {
    CpBuf buf = {0};
    cp_decode(str_view(text)->data, str_view(text)->len, &buf);
    bool compat = form == UNI_NFKC || form == UNI_NFKD;
    bool compose = form == UNI_NFC || form == UNI_NFKC;
    CpBuf out = {0};
    for (size_t i = 0; i < buf.len; i++) uni_decompose_one(buf.cp[i], compat, &out);
    cp_clear(&buf);
    uni_reorder(&out);
    if (compose) uni_compose_seq(&out);
    Value v = cp_encode(&out);
    cp_clear(&out);
    return v;
}

// ---- case mapping ---------------------------------------------------------

// Case mapping and folding are one pass over the code points: a table hit
// writes the mapping's target from the table's pool, and a miss copies the
// character through. A mapping may expand to more than one character, which is
// why the target lives in a pool rather than in the entry.
static Value uni_map_case(Value text, const UniMapping *table, size_t n,
                          const uint32_t *pool) {
    CpBuf in = {0};
    cp_decode(str_view(text)->data, str_view(text)->len, &in);
    CpBuf out = {0};
    for (size_t i = 0; i < in.len; i++) {
        const UniMapping *m = uni_find_mapping(table, n, in.cp[i]);
        if (!m) {
            cp_push(&out, in.cp[i]);
            continue;
        }
        for (uint8_t k = 0; k < m->len; k++) cp_push(&out, pool[m->offset + k]);
    }
    Value v = cp_encode(&out);
    cp_clear(&in);
    cp_clear(&out);
    return v;
}

// ---- width ----------------------------------------------------------------

static int uni_cp_width(uint32_t cp) {
    if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) return 0;
    if (uni_in_ranges(uni_zero_ranges, TABLE_COUNT(uni_zero_ranges), cp)) return 0;
    if (uni_in_ranges(uni_wide_ranges, TABLE_COUNT(uni_wide_ranges), cp)) return 2;
    return 1;
}

// The same table the `unicode` host answers from, for the terminal painter: one
// implementation of "how wide is this code point", asked by measuring and by
// drawing alike.
int tandem_cp_width(uint32_t cp) { return uni_cp_width(cp); }

static double uni_width(Value text) {
    const char *s = str_view(text)->data;
    size_t len = str_view(text)->len, i = 0;
    double total = 0;
    while (i < len) total += uni_cp_width(tandem_utf8_next(s, len, &i));
    return total;
}

// The longest prefix that fits in `cols` columns, cut on a grapheme cluster so
// a base character never loses its marks or a joined emoji its sequence.
static Value uni_truncate(Value text, double cols) {
    const char *s = str_view(text)->data;
    size_t len = str_view(text)->len, at = 0;
    double used = 0;
    while (at < len) {
        size_t next = at + tandem_grapheme_next(s, len, at);
        double w = 0;
        size_t i = at;
        while (i < next) w += uni_cp_width(tandem_utf8_next(s, next, &i));
        if (used + w > cols) break;
        used += w;
        at = next;
    }
    return tandem_str_new(s, at);
}

// NFC by default, as the reference's String#normalize is. A form that is not
// one of the four is a RangeError there, and the text is the reference's own.
Value tandem_str_normalize(Value text, Value form_arg) {
    int form = UNI_NFC;
    if (form_arg != V_UNDEF) {
        if (!is_str(form_arg))
            tandem_throw(tandem_error_new(
                "RangeError: The normalization form should be one of NFC, NFD, "
                "NFKC, NFKD."));
        else {
            const char *f = str_view(form_arg)->data;
            if (strcmp(f, "NFC") == 0) form = UNI_NFC;
            else if (strcmp(f, "NFD") == 0) form = UNI_NFD;
            else if (strcmp(f, "NFKC") == 0) form = UNI_NFKC;
            else if (strcmp(f, "NFKD") == 0) form = UNI_NFKD;
            else
                tandem_throw(tandem_error_new(
                    "RangeError: The normalization form should be one of NFC, "
                    "NFD, NFKC, NFKD."));
        }
    }
    return uni_normalize(text, form);
}

// ---- the host surface -----------------------------------------------------

Value tandem_unicode_method(uint32_t id, int argc, Value a0, Value a1) {
    Value text = argc > 0 ? a0 : V_UNDEF;
    if (!is_str(text)) {
        char what[64];
        snprintf(what, sizeof what, "unicode method %u expects a string", (unsigned)id);
        tandem_throw(tandem_error_new(what));
        return V_UNDEF;
    }
    switch (id) {
        case M_UNICODE_NORMALIZE:
            return tandem_str_normalize(text, argc > 1 ? a1 : V_UNDEF);
        case M_UNICODE_LOWER:
            return uni_map_case(text, uni_lower, TABLE_COUNT(uni_lower), uni_lower_pool);
        case M_UNICODE_UPPER:
            return uni_map_case(text, uni_upper, TABLE_COUNT(uni_upper), uni_upper_pool);
        case M_UNICODE_FOLD:
            return uni_map_case(text, uni_fold, TABLE_COUNT(uni_fold), uni_fold_pool);
        case M_UNICODE_EQUAL_FOLD: {
            if (argc < 2 || !is_str(a1)) {
                tandem_throw(tandem_error_new("unicode.equalFold expects two strings"));
                return V_UNDEF;
            }
            Value x = uni_map_case(text, uni_fold, TABLE_COUNT(uni_fold), uni_fold_pool);
            Value y = uni_map_case(a1, uni_fold, TABLE_COUNT(uni_fold), uni_fold_pool);
            return tandem_str_eq(x, y) ? V_TRUE : V_FALSE;
        }
        case M_UNICODE_WIDTH: return from_double(uni_width(text));
        case M_UNICODE_TRUNCATE: {
            double cols = tandem_to_number(a1, "unicode.truncate", 0, 0);
            if (!(cols > 0)) return tandem_str_new("", 0);
            return uni_truncate(text, cols);
        }
        default: break;
    }
    tandem_panic("Type error: unknown unicode method", 0, 0);
    return V_UNDEF;
}
