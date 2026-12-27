// Regular expressions: the literal object, a backtracking matcher, and the
// methods on it (test, exec, match, matchAll, replace, split, toString).
//
// The matcher works on bytes, which is exact for ASCII and for byte-oriented
// text; it supports literals, ., character classes, groups (named and plain),
// alternation, anchors, word boundaries, greedy and lazy quantifiers,
// backreferences (numbered and named), lookahead, lookbehind and Unicode
// property escapes. Property escapes decode whole UTF-8 code points; the rest
// of the matcher is byte-oriented. Unicode property escapes inside character
// classes and script properties are not supported.

#include "tandem.h"
#include "unicode_tables.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_GROUPS REGEX_MAX_GROUPS
#define MAX_CAPS (MAX_GROUPS + 1)

// ---- pattern tree --------------------------------------------------------

typedef enum {
    RN_ALT,
    RN_SEQ,
    RN_CHAR,
    RN_LIT,
    RN_ANY,
    RN_CLASS,
    RN_GROUP,
    RN_BOL,
    RN_EOL,
    RN_WORDB,
    RN_BACKREF,
    RN_LOOK,
    RN_PROPERTY,
    RN_REPEAT,
} RKind;

// A \p{...} escape folded into a character class: the class's byte set cannot
// hold a code-point property, so the class keeps the property tables beside it.
typedef struct {
    const uint32_t (*ranges)[2];
    int nranges;
    bool neg;
    bool canon; // members compare by upper case, the way `i` folds a literal
} RProp;

typedef struct RNode RNode;

struct RNode {
    RKind kind;
    RNode **kids;
    int nkids, cap;
    unsigned char cls[32]; // 256-bit set for RN_CLASS
    RProp *props; // RN_CLASS properties, matched by code point
    int nprops;
    int ch;
    uint32_t cp; // RN_LIT: the literal's code point
    int group; // capture index, or backreference number
    char *name; // named backreference
    const uint32_t (*ranges)[2]; // RN_PROPERTY
    int nranges;
    bool neg;  // negated class, property or lookaround
    bool behind; // lookbehind
    bool greedy;
    int min, max;
};

typedef struct {
    const char *p;
    const char *src; // the whole pattern, for decoding a literal code point
    size_t srclen;
    bool icase;
    int ngroups;
    const char *err;
    char *names[MAX_GROUPS];
    int name_group[MAX_GROUPS];
    int nnames;
    bool usets; // the `v` flag: set notation is refused until it is implemented
    int depth;
} RParse;

#define REGEX_MAX_DEPTH 256

static RNode *rnode_new(RKind kind) {
    RNode *n = (RNode *)calloc(1, sizeof *n);
    if (!n) return NULL;
    n->kind = kind;
    n->max = 1;
    n->greedy = true;
    return n;
}

static void rnode_add(RNode *n, RNode *kid) {
    if (!kid) return;
    if (n->nkids == n->cap) {
        int cap = n->cap ? n->cap * 2 : 4;
        RNode **grown = (RNode **)realloc(n->kids, (size_t)cap * sizeof *grown);
        if (!grown) return;
        n->kids = grown;
        n->cap = cap;
    }
    n->kids[n->nkids++] = kid;
}

static void rnode_free(RNode *n) {
    if (!n) return;
    for (int i = 0; i < n->nkids; i++) rnode_free(n->kids[i]);
    free(n->kids);
    for (int i = 0; i < n->nprops; i++)
        if (n->props[i].canon) free((void *)n->props[i].ranges);
    free(n->props);
    free(n->name);
    free(n);
}

static void set_bit(unsigned char *set, int c) {
    set[(unsigned char)c >> 3] |= (unsigned char)(1u << (c & 7));
}

static bool get_bit(const unsigned char *set, int c) {
    return (set[(unsigned char)c >> 3] >> (c & 7)) & 1u;
}

static void parse_error(RParse *rp, const char *msg) {
    if (!rp->err) rp->err = msg;
}

static bool parse_alt(RParse *rp, RNode **out);
static bool parse_seq(RParse *rp, RNode **out);
static uint32_t utf8_decode_at(const unsigned char *s, size_t len, size_t at,
                               int *nbytes);

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// A code point as a sequence of byte literals (strings are UTF-8). Outside a
// class a multi-byte code point becomes one RN_LIT, so `i` can fold the whole
// character; inside one the bytes are a byte set, which is what a class is.
static RNode *utf8_node(uint32_t cp, bool in_class) {
    if (!in_class && cp >= 0x80) {
        RNode *n = rnode_new(RN_LIT);
        n->cp = cp;
        return n;
    }
    char buf[4];
    int n;
    if (cp < 0x80) {
        buf[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        buf[0] = (char)(0xC0 | (cp >> 6));
        buf[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        buf[0] = (char)(0xE0 | (cp >> 12));
        buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        buf[0] = (char)(0xF0 | (cp >> 18));
        buf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        buf[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    RNode *seq = rnode_new(RN_SEQ);
    for (int i = 0; i < n; i++) {
        RNode *c = rnode_new(RN_CHAR);
        c->ch = (unsigned char)buf[i];
        rnode_add(seq, c);
    }
    return seq;
}

static RNode *class_node(const unsigned char *set, bool neg) {
    RNode *n = rnode_new(RN_CLASS);
    memcpy(n->cls, set, 32);
    n->neg = neg;
    return n;
}

// Maps a \p{...} name (including common aliases) to its generated table.
// The seven Unicode properties whose members are strings rather than single code
// points. They are the whole reason a `v` class needs members that are
// sequences, so until that lands each of them is refused by name rather than
// reported as an unknown property.
static bool is_string_property(const char *name, size_t len) {
    static const char *const names[] = {
        "Basic_Emoji",                 "Emoji_Keycap_Sequence",
        "RGI_Emoji_Modifier_Sequence", "RGI_Emoji_Flag_Sequence",
        "RGI_Emoji_Tag_Sequence",      "RGI_Emoji_ZWJ_Sequence",
        "RGI_Emoji",
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strlen(names[i]) == len && !strncmp(names[i], name, len)) return true;
    return false;
}

static bool prop_lookup(const char *name, size_t len, const uint32_t (**ranges)[2],
                        int *count) {
    static const struct {
        const char *alias;
        const char *canonical;
    } aliases[] = {
        {"Letter", "L"}, {"Uppercase_Letter", "Lu"},
        {"Lowercase_Letter", "Ll"}, {"Titlecase_Letter", "Lt"},
        {"Modifier_Letter", "Lm"}, {"Other_Letter", "Lo"},
        {"Mark", "M"}, {"Nonspacing_Mark", "Mn"}, {"Spacing_Mark", "Mc"},
        {"Enclosing_Mark", "Me"}, {"Number", "N"}, {"Decimal_Number", "Nd"},
        {"digit", "Nd"}, {"Letter_Number", "Nl"}, {"Other_Number", "No"},
        {"Punctuation", "P"}, {"punct", "P"}, {"Connector_Punctuation", "Pc"},
        {"Dash_Punctuation", "Pd"}, {"Open_Punctuation", "Ps"},
        {"Close_Punctuation", "Pe"}, {"Initial_Punctuation", "Pi"},
        {"Final_Punctuation", "Pf"}, {"Other_Punctuation", "Po"},
        {"Symbol", "S"}, {"Math_Symbol", "Sm"}, {"Currency_Symbol", "Sc"},
        {"Modifier_Symbol", "Sk"}, {"Other_Symbol", "So"},
        {"Separator", "Z"}, {"Space_Separator", "Zs"},
        {"Line_Separator", "Zl"}, {"Paragraph_Separator", "Zp"},
        {"Other", "C"}, {"Control", "Cc"}, {"cntrl", "Cc"},
        {"Format", "Cf"}, {"Private_Use", "Co"}, {"Surrogate", "Cs"},
        {"space", "White_Space"}, {"Alpha", "Alphabetic"},
        {"Upper", "Uppercase"}, {"Lower", "Lowercase"}, {"Hex", "Hex_Digit"},
        {NULL, NULL},
    };
    // `\p{gc=Nd}` and `\p{General_Category=Nd}` name the same tables as `\p{Nd}`.
    static const char gc_prefix[] = "gc=";
    static const char gc_long[] = "General_Category=";
    if (len > sizeof gc_prefix - 1 &&
        !memcmp(name, gc_prefix, sizeof gc_prefix - 1)) {
        name += sizeof gc_prefix - 1;
        len -= sizeof gc_prefix - 1;
    } else if (len > sizeof gc_long - 1 &&
               !memcmp(name, gc_long, sizeof gc_long - 1)) {
        name += sizeof gc_long - 1;
        len -= sizeof gc_long - 1;
    }
    char buf[64];
    if (len == 0 || len >= sizeof buf) return false;
    memcpy(buf, name, len);
    buf[len] = 0;
    for (int i = 0; aliases[i].alias; i++) {
        if (!strcmp(aliases[i].alias, buf)) {
            strcpy(buf, aliases[i].canonical);
            break;
        }
    }
    // `\p{sc=Greek}` is `\p{Script=Greek}`: the registry names a script by its
    // full property, so the short prefix is rewritten before the lookup.
    if (!strncmp(buf, "sc=", 3)) {
        char full[64];
        if (strlen(buf + 3) + sizeof "Script=" >= sizeof full) return false;
        strcpy(full, "Script=");
        strcat(full, buf + 3);
        strcpy(buf, full);
    }
    for (size_t i = 0; i < sizeof unicode_props / sizeof unicode_props[0]; i++) {
        if (!strcmp(unicode_props[i].name, buf)) {
            *ranges = unicode_props[i].ranges;
            *count = (int)unicode_props[i].count;
            return true;
        }
    }
    return false;
}

// `\s` in JavaScript is WhiteSpace -- Unicode's White_Space plus U+FEFF -- and
// the four line terminators, which is more than ASCII and more than Tandem used
// to match. The ASCII members are in this table too, so `\s` needs no byte set.
static const uint32_t js_space_ranges[][2] = {
    {0x9, 0xD},       {0x20, 0x20},     {0xA0, 0xA0},    {0x1680, 0x1680},
    {0x2000, 0x200A}, {0x2028, 0x2029}, {0x202F, 0x202F},
    {0x205F, 0x205F}, {0x3000, 0x3000}, {0xFEFF, 0xFEFF},
};

// Reads one escape; the backslash has already been consumed. Returns a node
// for sets and zero-width escapes, or NULL with *lit set for a plain byte.
static RNode *parse_escape(RParse *rp, bool in_class, int *lit, bool *is_lit) {
    int c = (unsigned char)*rp->p++;
    *is_lit = false;
    // `\q{...}` is a `v`-only escape and only inside a class: outside one it is
    // not an escape JavaScript has, so under `v` it is refused rather than read
    // as a literal "q".
    if (c == 'q' && rp->usets) {
        parse_error(rp, "a `\\q{...}` string member is not supported under the "
                        "`v` flag yet");
        return NULL;
    }
    unsigned char set[32];
    memset(set, 0, sizeof set);
    switch (c) {
        case 'd':
            for (int i = '0'; i <= '9'; i++) set_bit(set, i);
            return class_node(set, false);
        case 'D':
            for (int i = 0; i < 256; i++)
                if (!(i >= '0' && i <= '9')) set_bit(set, i);
            return class_node(set, false);
        case 'w':
            for (int i = '0'; i <= '9'; i++) set_bit(set, i);
            for (int i = 'a'; i <= 'z'; i++) set_bit(set, i);
            for (int i = 'A'; i <= 'Z'; i++) set_bit(set, i);
            set_bit(set, '_');
            return class_node(set, false);
        case 'W':
            for (int i = 0; i < 256; i++) {
                bool w = (i >= '0' && i <= '9') || (i >= 'a' && i <= 'z') ||
                         (i >= 'A' && i <= 'Z') || i == '_';
                if (!w) set_bit(set, i);
            }
            return class_node(set, false);
        case 's': {
            RNode *n = rnode_new(RN_PROPERTY);
            n->ranges = js_space_ranges;
            n->nranges = (int)(sizeof js_space_ranges / sizeof js_space_ranges[0]);
            return n;
        }
        case 'S': {
            RNode *n = rnode_new(RN_PROPERTY);
            n->ranges = js_space_ranges;
            n->nranges = (int)(sizeof js_space_ranges / sizeof js_space_ranges[0]);
            n->neg = true;
            return n;
        }
        case 'b':
            if (in_class) {
                *lit = 8;
                *is_lit = true;
                return NULL;
            }
            {
                RNode *n = rnode_new(RN_WORDB);
                n->neg = false;
                return n;
            }
        case 'B': {
            RNode *n = rnode_new(RN_WORDB);
            n->neg = true;
            return n;
        }
        case 'n': *lit = '\n'; *is_lit = true; return NULL;
        case 'r': *lit = '\r'; *is_lit = true; return NULL;
        case 't': *lit = '\t'; *is_lit = true; return NULL;
        case 'f': *lit = '\f'; *is_lit = true; return NULL;
        case 'v': *lit = '\v'; *is_lit = true; return NULL;
        case '0': *lit = 0; *is_lit = true; return NULL;
        case 'x': {
            int hi = hexval((unsigned char)rp->p[0]);
            int lo = hexval((unsigned char)rp->p[1]);
            if (hi < 0 || lo < 0) {
                parse_error(rp, "invalid \\x escape");
                return NULL;
            }
            rp->p += 2;
            *lit = hi * 16 + lo;
            *is_lit = true;
            return NULL;
        }
        case 'u': {
            uint32_t cp = 0;
            if (*rp->p == '{') {
                rp->p++;
                int digits = 0;
                while (hexval((unsigned char)*rp->p) >= 0) {
                    cp = cp * 16 + (uint32_t)hexval((unsigned char)*rp->p++);
                    digits++;
                }
                if (*rp->p != '}' || digits == 0) {
                    parse_error(rp, "invalid \\u{...} escape");
                    return NULL;
                }
                rp->p++;
            } else {
                for (int i = 0; i < 4; i++) {
                    int h = hexval((unsigned char)rp->p[i]);
                    if (h < 0) {
                        parse_error(rp, "invalid \\u escape");
                        return NULL;
                    }
                    cp = cp * 16 + (uint32_t)h;
                }
                rp->p += 4;
            }
            if (cp > 0x10FFFF) {
                parse_error(rp, "invalid code point");
                return NULL;
            }
            return utf8_node(cp, in_class);
        }
        case 'k': {
            if (*rp->p != '<') {
                parse_error(rp, "invalid named backreference");
                return NULL;
            }
            rp->p++;
            const char *start = rp->p;
            while (*rp->p && *rp->p != '>') rp->p++;
            if (*rp->p != '>') {
                parse_error(rp, "unterminated named backreference");
                return NULL;
            }
            size_t n = (size_t)(rp->p - start);
            rp->p++;
            RNode *node = rnode_new(RN_BACKREF);
            node->group = -1;
            node->name = (char *)malloc(n + 1);
            if (!node->name) {
                parse_error(rp, "out of memory");
                rnode_free(node);
                return NULL;
            }
            memcpy(node->name, start, n);
            node->name[n] = 0;
            return node;
        }
        case 'p':
        case 'P': {
            bool neg = c == 'P';
            if (*rp->p != '{') { // without braces this is a literal 'p'
                *lit = c;
                *is_lit = true;
                return NULL;
            }
            const char *start = ++rp->p;
            while (*rp->p && *rp->p != '}') rp->p++;
            if (*rp->p != '}') {
                parse_error(rp, "unterminated Unicode property escape");
                return NULL;
            }
            size_t n = (size_t)(rp->p - start);
            rp->p++;
            const uint32_t (*ranges)[2] = NULL;
            int count = 0;
            if (rp->usets && is_string_property(start, n)) {
                parse_error(rp, "a property of strings is not supported under the "
                                "`v` flag yet");
                return NULL;
            }
            if (!prop_lookup(start, n, &ranges, &count)) {
                parse_error(rp, "unknown Unicode property");
                return NULL;
            }
            RNode *node = rnode_new(RN_PROPERTY);
            node->ranges = ranges;
            node->nranges = count;
            node->neg = neg;
            return node;
        }
        default:
            if (c >= '1' && c <= '9') {
                RNode *n = rnode_new(RN_BACKREF);
                n->group = c - '0';
                return n;
            }
            *lit = c;
            *is_lit = true;
            return NULL;
    }
}

typedef struct {
    RProp *items;
    int len, cap;
} RPropList;

static void prop_list_push(RPropList *l, RProp p) {
    if (l->len == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 4;
        l->items = (RProp *)realloc(l->items, (size_t)l->cap * sizeof *l->items);
    }
    l->items[l->len++] = p;
}

// One class member, or a non-ASCII range, as a property: a pair of code points
// compared by upper case under `i`. The ranges are owned by the node.
static RProp cp_range_prop(uint32_t lo, uint32_t hi) {
    RProp p;
    uint32_t (*rs)[2] = (uint32_t(*)[2])calloc(1, sizeof *rs);
    if (rs) {
        rs[0][0] = lo;
        rs[0][1] = hi;
    }
    p.ranges = rs;
    p.nranges = rs ? 1 : 0;
    p.neg = false;
    p.canon = true;
    return p;
}

// One class member. A property escape is not a byte set, so it is handed back
// through the `prop` fields for the class to keep beside its set.
static bool parse_class_atom(RParse *rp, unsigned char *set, int *single,
                             bool *has_single, bool *single_is_cp, RProp *prop,
                             bool *has_prop) {
    *has_single = false;
    *has_prop = false;
    *single_is_cp = false;
    int c = (unsigned char)*rp->p;
    if (c == '\\') {
        rp->p++;
        int lit = 0;
        bool is_lit = false;
        RNode *n = parse_escape(rp, true, &lit, &is_lit);
        if (n) {
            if (n->kind == RN_CLASS) {
                for (int i = 0; i < 256; i++)
                    if (get_bit(n->cls, i)) set_bit(set, i);
            } else if (n->kind == RN_CHAR) {
                set_bit(set, n->ch);
            } else if (n->kind == RN_SEQ) {
                char buf[4];
                int nb = 0;
                bool all_chars = true;
                for (int k = 0; k < n->nkids && k < 4; k++) {
                    if (n->kids[k]->kind != RN_CHAR) all_chars = false;
                    else buf[nb++] = (char)n->kids[k]->ch;
                }
                if (all_chars && nb > 1) {
                    int seq = 0;
                    uint32_t cp = utf8_decode_at((const unsigned char *)buf,
                                                 (size_t)nb, 0, &seq);
                    if (seq > 1) {
                        *single = (int)cp;
                        *has_single = true;
                        *single_is_cp = true;
                        rnode_free(n);
                        return true;
                    }
                }
                for (int k = 0; k < n->nkids; k++) {
                    if (n->kids[k]->kind == RN_CHAR)
                        set_bit(set, n->kids[k]->ch);
                }
            } else if (n->kind == RN_PROPERTY) {
                prop->ranges = n->ranges;
                prop->nranges = n->nranges;
                prop->neg = n->neg;
                *has_prop = true;
            }
            rnode_free(n);
            return true;
        }
        if (!is_lit) return false;
        *single = lit;
        *has_single = true;
        return true;
    }
    if (c >= 0x80) {
        int nb = 0;
        uint32_t cp = utf8_decode_at((const unsigned char *)rp->src, rp->srclen,
                                     (size_t)(rp->p - rp->src), &nb);
        if (nb > 1) {
            rp->p += nb;
            *single = (int)cp;
            *has_single = true;
            *single_is_cp = true;
            return true;
        }
    }
    rp->p++;
    *single = c;
    *has_single = true;
    return true;
}


// ---- the `v` class: set algebra over code points ---------------------------

#define V_CP_MAX 0x10FFFF

// A set of code points as sorted, disjoint, inclusive ranges. Under `v` a class
// is built from these rather than from a 256-bit byte set, because a member may
// be a code point above ASCII and a part may be complemented.
typedef struct {
    uint32_t (*r)[2];
    int n, cap;
} RangeSet;

// What an operand of a `v` class is: a set, or its complement. The algebra
// closes in this pair -- a union, difference or intersection of complements is
// again a set or a complement -- which is why one flag is enough.
typedef struct {
    RangeSet set;
    bool neg;
} VSet;

static void rs_push(RangeSet *s, uint32_t lo, uint32_t hi) {
    if (hi > V_CP_MAX) hi = V_CP_MAX;
    if (lo > hi) return;
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 8;
        s->r = (uint32_t(*)[2])realloc(s->r, (size_t)s->cap * sizeof *s->r);
    }
    s->r[s->n][0] = lo;
    s->r[s->n][1] = hi;
    s->n++;
}

static int rs_cmp(const void *a, const void *b) {
    const uint32_t *x = (const uint32_t *)a, *y = (const uint32_t *)b;
    return x[0] < y[0] ? -1 : x[0] > y[0] ? 1 : 0;
}

// Sorts and merges touching ranges, so every set in the algebra is canonical and
// set operations can walk two lists in step.
static void rs_normalize(RangeSet *s) {
    if (s->n < 1) return;
    qsort(s->r, (size_t)s->n, sizeof *s->r, rs_cmp);
    int w = 1;
    for (int i = 1; i < s->n; i++) {
        if ((uint64_t)s->r[w - 1][1] + 1 >= (uint64_t)s->r[i][0]) {
            if (s->r[i][1] > s->r[w - 1][1]) s->r[w - 1][1] = s->r[i][1];
        } else {
            s->r[w][0] = s->r[i][0];
            s->r[w][1] = s->r[i][1];
            w++;
        }
    }
    s->n = w;
}

static RangeSet rs_union(const RangeSet *a, const RangeSet *b) {
    RangeSet out = {0};
    for (int i = 0; i < a->n; i++) rs_push(&out, a->r[i][0], a->r[i][1]);
    for (int i = 0; i < b->n; i++) rs_push(&out, b->r[i][0], b->r[i][1]);
    rs_normalize(&out);
    return out;
}

static RangeSet rs_intersect(const RangeSet *a, const RangeSet *b) {
    RangeSet out = {0};
    int i = 0, j = 0;
    while (i < a->n && j < b->n) {
        uint32_t lo = a->r[i][0] > b->r[j][0] ? a->r[i][0] : b->r[j][0];
        uint32_t hi = a->r[i][1] < b->r[j][1] ? a->r[i][1] : b->r[j][1];
        if (lo <= hi) rs_push(&out, lo, hi);
        if (a->r[i][1] < b->r[j][1]) i++;
        else j++;
    }
    rs_normalize(&out);
    return out;
}

// `a` minus `b`, both canonical.
static RangeSet rs_subtract(const RangeSet *a, const RangeSet *b) {
    RangeSet out = {0};
    for (int i = 0; i < a->n; i++) {
        uint32_t lo = a->r[i][0], hi = a->r[i][1];
        // `spent` and not `lo = hi` at the end of the range: a range whose last
        // code point b also ends on would otherwise survive as itself, which is
        // what made `[[a]--[a]]` match "a".
        bool spent = false;
        for (int j = 0; j < b->n && lo <= hi; j++) {
            if (b->r[j][1] < lo || b->r[j][0] > hi) continue;
            if (b->r[j][0] > lo) rs_push(&out, lo, b->r[j][0] - 1);
            if (b->r[j][1] >= hi) { spent = true; break; }
            lo = b->r[j][1] + 1;
        }
        if (!spent && lo <= hi) rs_push(&out, lo, hi);
    }
    rs_normalize(&out);
    return out;
}

static RangeSet rs_complement(const RangeSet *a) {
    RangeSet full = {0};
    rs_push(&full, 0, V_CP_MAX);
    RangeSet out = rs_subtract(&full, a);
    free(full.r);
    return out;
}

static void rs_free(RangeSet *s) {
    free(s->r);
    s->r = NULL;
    s->n = s->cap = 0;
}

// VOP_UNION, VOP_INTERSECT (`&&`) and VOP_SUBTRACT (`--`). Each is written for
// both signs of both operands, because a member may be `[^\p{L}]` and the result
// has to stay one set or one complement of a set.
enum { VOP_UNION, VOP_INTERSECT, VOP_SUBTRACT };

static VSet v_combine(VSet a, VSet b, int op) {
    VSet out = {0};
    if (op == VOP_SUBTRACT) { // a \ b is a intersected with the complement of b
        b.neg = !b.neg;
        op = VOP_INTERSECT;
    }
    if (op == VOP_UNION) {
        if (!a.neg && !b.neg) out.set = rs_union(&a.set, &b.set);
        else if (a.neg && b.neg) { out.set = rs_intersect(&a.set, &b.set); out.neg = true; }
        else if (a.neg) { out.set = rs_subtract(&a.set, &b.set); out.neg = true; }
        else { out.set = rs_subtract(&b.set, &a.set); out.neg = true; }
    } else {
        if (!a.neg && !b.neg) out.set = rs_intersect(&a.set, &b.set);
        else if (a.neg && b.neg) { out.set = rs_union(&a.set, &b.set); out.neg = true; }
        else if (a.neg) out.set = rs_subtract(&b.set, &a.set);
        else out.set = rs_subtract(&a.set, &b.set);
    }
    rs_free(&a.set);
    rs_free(&b.set);
    return out;
}

static bool v_atom(RParse *rp, bool *is_single, uint32_t *cp, RangeSet *set);
static bool parse_v_class_body(RParse *rp, VSet *out);

// One operand of a union: members juxtaposed. Returns the union of them.
static bool parse_v_union(RParse *rp, VSet *out) {
    VSet acc = {0};
    bool any = false;
    for (;;) {
        if (!*rp->p || *rp->p == ']') break;
        if (rp->p[0] == '&' && rp->p[1] == '&') break;
        if (rp->p[0] == '-' && rp->p[1] == '-') break;
        VSet m = {0};
        if (rp->p[0] == '[') {
            if (!parse_v_class_body(rp, &m)) { rs_free(&acc.set); return false; }
        } else {
            bool single = false;
            uint32_t lo = 0;
            RangeSet one = {0};
            if (!v_atom(rp, &single, &lo, &one)) { rs_free(&acc.set); return false; }
            if (single) {
                // A range is a member too: `a-z` inside a `v` class.
                if (rp->p[0] == '-' && rp->p[1] && rp->p[1] != ']' && rp->p[1] != '-') {
                    const char *save = rp->p;
                    rp->p++;
                    bool is_single2 = false;
                    uint32_t hi = 0;
                    RangeSet one2 = {0};
                    if (!v_atom(rp, &is_single2, &hi, &one2)) {
                        rs_free(&acc.set);
                        return false;
                    }
                    if (!is_single2) {
                        rs_free(&one2);
                        rs_free(&acc.set);
                        parse_error(rp, "invalid character class range");
                        return false;
                    }
                    if (hi < lo) {
                        rp->p = save;
                        rs_free(&acc.set);
                        parse_error(rp, "character class range out of order");
                        return false;
                    }
                    rs_push(&one, lo, hi);
                } else {
                    rs_push(&one, lo, lo);
                }
            }
            m.set = one;
            m.neg = false;
        }
        acc = v_combine(acc, m, VOP_UNION);
        any = true;
    }
    if (!any) {
        acc.set = (RangeSet){0};
        acc.neg = false;
    }
    *out = acc;
    return true;
}

// A whole `v` class: `[` a union, then `&&`/`--` with further unions `]`.
static bool parse_v_class_body(RParse *rp, VSet *out) {
    rp->p++; // '['
    bool neg = false;
    if (*rp->p == '^') {
        neg = true;
        rp->p++;
    }
    VSet acc = {0};
    if (!parse_v_union(rp, &acc)) {
        if (neg) rs_free(&acc.set);
        return false;
    }
    // A negated class is the complement of what it lists, and it stays written
    // that way: the matcher already negates, and folding a complement beats
    // listing every code point outside the set.
    if (neg) acc.neg = !acc.neg;
    // `&&` and `--` do not mix without grouping, which is a SyntaxError in
    // JavaScript rather than a precedence nobody could remember.
    int op = -1;
    for (;;) {
        if (rp->p[0] == '&' && rp->p[1] == '&') {
            if (op == VOP_SUBTRACT) {
                rs_free(&acc.set);
                parse_error(rp, "`&&` and `--` cannot be mixed without grouping");
                return false;
            }
            op = VOP_INTERSECT;
            rp->p += 2;
        } else if (rp->p[0] == '-' && rp->p[1] == '-') {
            if (op == VOP_INTERSECT) {
                rs_free(&acc.set);
                parse_error(rp, "`&&` and `--` cannot be mixed without grouping");
                return false;
            }
            op = VOP_SUBTRACT;
            rp->p += 2;
        } else {
            break;
        }
        VSet rhs = {0};
        if (!parse_v_union(rp, &rhs)) {
            rs_free(&acc.set);
            return false;
        }
        acc = v_combine(acc, rhs, op);
    }
    if (*rp->p != ']') {
        rs_free(&acc.set);
        parse_error(rp, "unterminated character class");
        return false;
    }
    rp->p++;
    *out = acc;
    return true;
}

// The node a `v` class becomes: the ASCII half in the byte set, every code point
// above it in the class's ranges. A complement stays a complement, which is what
// the matcher's negation and `i` folding already understand.
static RNode *v_class_node(VSet v) {
    unsigned char set[32];
    memset(set, 0, sizeof set);
    RangeSet rest = {0};
    for (int i = 0; i < v.set.n; i++) {
        uint32_t lo = v.set.r[i][0], hi = v.set.r[i][1];
        uint32_t below = hi < 0x80 ? hi : 0x7F;
        if (lo <= below)
            for (uint32_t c = lo; c <= below; c++) set_bit(set, (int)c);
        if (hi >= 0x80) rs_push(&rest, lo < 0x80 ? 0x80 : lo, hi);
    }
    rs_free(&v.set);
    RNode *n = class_node(set, v.neg);
    if (rest.n) {
        n->props = (RProp *)malloc(sizeof *n->props);
        n->props[0].ranges = rest.r;
        n->props[0].nranges = rest.n;
        n->props[0].neg = false;
        // The set is exact code points, so under `i` it folds by case folding
        // like a property rather than by upper case like a single member.
        n->props[0].canon = false;
        n->nprops = 1;
    }
    return n;
}

// One member of a `v` class, either a single code point or a set: an escape like
// `\d`, a property, or any other character.
static bool v_atom(RParse *rp, bool *is_single, uint32_t *cp, RangeSet *set) {
    *is_single = false;
    int c = (unsigned char)*rp->p++;
    if (c != '\\') {
        if (c < 0x80) {
            *is_single = true;
            *cp = (uint32_t)c;
            return true;
        }
        rp->p--;
        int nb = 0;
        uint32_t point = utf8_decode_at((const unsigned char *)rp->src, rp->srclen,
                                        (size_t)(rp->p - rp->src), &nb);
        if (nb <= 1) {
            parse_error(rp, "invalid character in a character class");
            return false;
        }
        rp->p += nb;
        *is_single = true;
        *cp = point;
        return true;
    }
    int e = (unsigned char)*rp->p;
    switch (e) {
        case 'd': case 'D':
        case 'w': case 'W':
        case 's': case 'S': {
            rp->p++;
            bool negated = e == 'D' || e == 'W' || e == 'S';
            if (e == 's' || e == 'S') {
                for (size_t i = 0; i < sizeof js_space_ranges / sizeof js_space_ranges[0]; i++)
                    rs_push(set, js_space_ranges[i][0], js_space_ranges[i][1]);
            } else if (e == 'd' || e == 'D') {
                rs_push(set, '0', '9');
            } else {
                rs_push(set, '0', '9');
                rs_push(set, 'A', 'Z');
                rs_push(set, 'a', 'z');
                rs_push(set, '_', '_');
            }
            rs_normalize(set);
            if (negated) {
                RangeSet comp = rs_complement(set);
                rs_free(set);
                *set = comp;
            }
            return true;
        }
        case 'p': case 'P': {
            bool negated = e == 'P';
            if (rp->p[1] != '{') {
                rp->p++;
                *is_single = true;
                *cp = (uint32_t)e;
                return true;
            }
            rp->p += 2;
            const char *start = rp->p;
            while (*rp->p && *rp->p != '}') rp->p++;
            if (*rp->p != '}') {
                parse_error(rp, "unterminated Unicode property escape");
                return false;
            }
            size_t n = (size_t)(rp->p - start);
            rp->p++;
            if (is_string_property(start, n)) {
                parse_error(rp, "a property of strings is not supported under the "
                                "`v` flag yet");
                return false;
            }
            const uint32_t (*ranges)[2] = NULL;
            int count = 0;
            if (!prop_lookup(start, n, &ranges, &count)) {
                parse_error(rp, "unknown Unicode property");
                return false;
            }
            for (int i = 0; i < count; i++) rs_push(set, ranges[i][0], ranges[i][1]);
            rs_normalize(set);
            if (negated) {
                RangeSet comp = rs_complement(set);
                rs_free(set);
                *set = comp;
            }
            return true;
        }
        case 'q':
            parse_error(rp, "a `\\q{...}` string member is not supported under the "
                            "`v` flag yet");
            return false;
        default: {
            // `parse_escape` reads the escape letter, which is where `rp->p`
            // already points: the backslash was consumed two lines up.
            int lit = 0;
            bool is_lit = false;
            RNode *node = parse_escape(rp, true, &lit, &is_lit);
            if (!node) {
                if (!is_lit) {
                    parse_error(rp, "invalid escape in a character class");
                    return false;
                }
                *is_single = true;
                *cp = (uint32_t)(unsigned char)lit;
                return true;
            }
            // `parse_escape` hands back a node for the escapes that are a set or
            // a code point: `\u{...}` arrives as the character's bytes, which is
            // why an above-ASCII member has to be decoded back into a code point
            // here rather than taken as a byte.
            bool ok = true;
            if (node->kind == RN_CHAR) {
                *is_single = true;
                *cp = (uint32_t)(unsigned char)node->ch;
            } else if (node->kind == RN_LIT) {
                *is_single = true;
                *cp = node->cp;
            } else if (node->kind == RN_SEQ) {
                // `\u{...}` arrives as the character's own bytes: one char below
                // ASCII, several above it, which decode back to the code point.
                char buf[4];
                int nb = 0;
                bool bytes = node->nkids >= 1 && node->nkids <= 4;
                for (int k = 0; k < node->nkids && bytes; k++) {
                    if (node->kids[k]->kind != RN_CHAR) bytes = false;
                    else buf[nb++] = (char)node->kids[k]->ch;
                }
                if (bytes && nb == 1) {
                    *is_single = true;
                    *cp = (uint32_t)(unsigned char)buf[0];
                } else if (bytes) {
                    int seq = 0;
                    uint32_t point = utf8_decode_at((const unsigned char *)buf,
                                                    (size_t)nb, 0, &seq);
                    if (seq == nb) {
                        *is_single = true;
                        *cp = point;
                    } else {
                        ok = false;
                    }
                } else {
                    ok = false;
                }
            } else if (node->kind == RN_CLASS) {
                for (int i = 0; i < 256; i++)
                    if (get_bit(node->cls, i)) rs_push(set, (uint32_t)i, (uint32_t)i);
                rs_normalize(set);
            } else if (node->kind == RN_PROPERTY) {
                for (int i = 0; i < node->nranges; i++)
                    rs_push(set, node->ranges[i][0], node->ranges[i][1]);
                rs_normalize(set);
                if (node->neg) {
                    RangeSet comp = rs_complement(set);
                    rs_free(set);
                    *set = comp;
                }
            } else {
                ok = false;
            }
            rnode_free(node);
            if (!ok) {
                parse_error(rp, "invalid member of a character class");
                return false;
            }
            return true;
        }
    }
}

static RNode *parse_class(RParse *rp) {
    if (rp->usets) {
        VSet v = {0};
        if (!parse_v_class_body(rp, &v)) return NULL;
        return v_class_node(v);
    }
    unsigned char set[32];
    memset(set, 0, sizeof set);
    RPropList props = {NULL, 0, 0};
    rp->p++; // '['
    bool neg = false;
    if (*rp->p == '^') {
        neg = true;
        rp->p++;
    }
    bool first = true;
    if (*rp->p == ']') { // `[]` matches nothing, `[^]` matches anything
        rp->p++;
        return class_node(set, neg);
    }
    while (*rp->p && (*rp->p != ']' || first)) {
        first = false;
        int lo = 0;
        bool has_lo = false, lo_cp = false;
        RProp prop;
        bool has_prop = false;
        if (!parse_class_atom(rp, set, &lo, &has_lo, &lo_cp, &prop, &has_prop)) {
            free(props.items);
            return NULL;
        }
        if (has_prop) {
            if (rp->p[0] == '-' && rp->p[1] && rp->p[1] != ']') {
                free(props.items);
                parse_error(rp, "invalid character class range");
                return NULL;
            }
            prop_list_push(&props, prop);
            continue;
        }
        if (has_lo && rp->p[0] == '-' && rp->p[1] && rp->p[1] != ']') {
            rp->p++;
            int hi = 0;
            bool has_hi = false, hi_cp = false;
            RProp hi_prop;
            bool hi_is_prop = false;
            if (!parse_class_atom(rp, set, &hi, &has_hi, &hi_cp, &hi_prop, &hi_is_prop)) {
                free(props.items);
                return NULL;
            }
            if (!has_hi) {
                free(props.items);
                parse_error(rp, "invalid character class range");
                return NULL;
            }
            if (lo > hi) {
                free(props.items);
                parse_error(rp, "character class range out of order");
                return NULL;
            }
            if (lo_cp || hi_cp) {
                // A range outside ASCII is a code-point range, matched with the
                // same upper-case rule a literal uses under `i`.
                if (lo_cp != hi_cp) {
                    free(props.items);
                    parse_error(rp, "character class range mixes ASCII and Unicode");
                    return NULL;
                }
                prop_list_push(&props, cp_range_prop((uint32_t)lo, (uint32_t)hi));
            } else {
                for (int c = lo; c <= hi; c++) set_bit(set, c);
            }
        } else if (has_lo) {
            if (lo_cp) prop_list_push(&props, cp_range_prop((uint32_t)lo, (uint32_t)lo));
            else set_bit(set, lo);
        }
    }
    if (*rp->p != ']') {
        free(props.items);
        parse_error(rp, "unterminated character class");
        return NULL;
    }
    rp->p++;
    RNode *n = class_node(set, neg);
    n->props = props.items;
    n->nprops = props.len;
    return n;
}

static RNode *parse_atom(RParse *rp) {
    int c = (unsigned char)*rp->p;
    if (c == '(') {
        rp->p++;
        bool capture = true;
        bool look = false, look_neg = false, look_behind = false;
        char *group_name = NULL;
        if (rp->p[0] == '?' && rp->p[1] == ':') {
            capture = false;
            rp->p += 2;
        } else if (rp->p[0] == '?' && rp->p[1] == '=') {
            capture = false;
            look = true;
            rp->p += 2;
        } else if (rp->p[0] == '?' && rp->p[1] == '!') {
            capture = false;
            look = true;
            look_neg = true;
            rp->p += 2;
        } else if (rp->p[0] == '?' && rp->p[1] == '<') {
            if (rp->p[2] == '=' || rp->p[2] == '!') {
                capture = false;
                look = true;
                look_behind = true;
                look_neg = rp->p[2] == '!';
                rp->p += 3;
            } else {
                // Named capture.
                rp->p += 2;
                const char *start = rp->p;
                while (*rp->p && *rp->p != '>') rp->p++;
                if (*rp->p != '>') {
                    parse_error(rp, "unterminated group name");
                    return NULL;
                }
                size_t n = (size_t)(rp->p - start);
                group_name = (char *)malloc(n + 1);
                if (!group_name) {
                    parse_error(rp, "out of memory");
                    return NULL;
                }
                memcpy(group_name, start, n);
                group_name[n] = 0;
                rp->p++;
            }
        }
        int group = capture ? ++rp->ngroups : -1;
        if (group_name) {
            if (rp->nnames >= MAX_GROUPS) {
                free(group_name);
                parse_error(rp, "too many named groups");
                return NULL;
            }
            rp->names[rp->nnames] = group_name;
            rp->name_group[rp->nnames] = group;
            rp->nnames++;
        }
        if (rp->depth >= REGEX_MAX_DEPTH) {
            free(group_name);
            parse_error(rp, "the pattern nests too deeply");
            return NULL;
        }
        rp->depth++;
        RNode *inner = NULL;
        bool inner_ok = parse_alt(rp, &inner);
        rp->depth--;
        if (!inner_ok) return NULL;
        if (*rp->p != ')') {
            parse_error(rp, "missing ')'");
            return NULL;
        }
        rp->p++;
        if (look) {
            RNode *n = rnode_new(RN_LOOK);
            n->neg = look_neg;
            n->behind = look_behind;
            rnode_add(n, inner);
            return n;
        }
        if (!capture) return inner;
        RNode *n = rnode_new(RN_GROUP);
        n->group = group;
        rnode_add(n, inner);
        return n;
    }
    if (c == '[') return parse_class(rp);
    if (c == '.') {
        rp->p++;
        return rnode_new(RN_ANY);
    }
    if (c == '^') {
        rp->p++;
        return rnode_new(RN_BOL);
    }
    if (c == '$') {
        rp->p++;
        return rnode_new(RN_EOL);
    }
    if (c == '\\') {
        rp->p++;
        int lit = 0;
        bool is_lit = false;
        RNode *n = parse_escape(rp, false, &lit, &is_lit);
        if (n) return n;
        if (!is_lit) return NULL;
        RNode *ch = rnode_new(RN_CHAR);
        ch->ch = lit;
        return ch;
    }
    if (c >= 0x80) {
        int nb = 0;
        uint32_t cp = utf8_decode_at((const unsigned char *)rp->src, rp->srclen,
                                     (size_t)(rp->p - rp->src), &nb);
        if (nb > 1) {
            rp->p += nb;
            RNode *n = rnode_new(RN_LIT);
            n->cp = cp;
            return n;
        }
    }
    rp->p++;
    RNode *n = rnode_new(RN_CHAR);
    n->ch = c;
    return n;
}

static RNode *parse_term(RParse *rp) {
    RNode *atom = parse_atom(rp);
    if (!atom) return NULL;
    int min = 1, max = 1;
    bool quant = false;
    int c = (unsigned char)*rp->p;
    if (c == '*') {
        min = 0;
        max = INT_MAX;
        quant = true;
        rp->p++;
    } else if (c == '+') {
        min = 1;
        max = INT_MAX;
        quant = true;
        rp->p++;
    } else if (c == '?') {
        min = 0;
        max = 1;
        quant = true;
        rp->p++;
    } else if (c == '{') {
        const char *save = rp->p;
        const char *q = rp->p + 1;
        int lo = 0, digits = 0;
        while (isdigit((unsigned char)*q)) {
            if (lo < 1000000) lo = lo * 10 + (*q - '0');
            q++;
            digits++;
        }
        int hi = lo;
        bool ok = digits > 0;
        if (ok && *q == ',') {
            q++;
            if (isdigit((unsigned char)*q)) {
                hi = 0;
                while (isdigit((unsigned char)*q)) {
                    if (hi < 1000000) hi = hi * 10 + (*q - '0');
                    q++;
                }
            } else {
                hi = INT_MAX;
            }
        }
        if (ok && *q == '}') {
            min = lo;
            max = hi;
            quant = true;
            rp->p = q + 1;
        } else {
            rp->p = save;
        }
    }
    if (quant) {
        if (*rp->p == '?') {
            rp->p++;
            RNode *rep = rnode_new(RN_REPEAT);
            rep->min = min;
            rep->max = max;
            rep->greedy = false;
            rnode_add(rep, atom);
            return rep;
        }
        RNode *rep = rnode_new(RN_REPEAT);
        rep->min = min;
        rep->max = max;
        rep->greedy = true;
        rnode_add(rep, atom);
        return rep;
    }
    return atom;
}

static bool parse_seq(RParse *rp, RNode **out) {
    RNode *seq = rnode_new(RN_SEQ);
    while (*rp->p && *rp->p != '|' && *rp->p != ')') {
        RNode *term = parse_term(rp);
        if (!term) {
            rnode_free(seq);
            return false;
        }
        rnode_add(seq, term);
    }
    *out = seq;
    return true;
}

static bool parse_alt(RParse *rp, RNode **out) {
    RNode *first = NULL;
    if (!parse_seq(rp, &first)) return false;
    if (*rp->p != '|') {
        *out = first;
        return true;
    }
    RNode *alt = rnode_new(RN_ALT);
    rnode_add(alt, first);
    while (*rp->p == '|') {
        rp->p++;
        RNode *next = NULL;
        if (!parse_seq(rp, &next)) {
            rnode_free(alt);
            return false;
        }
        rnode_add(alt, next);
    }
    *out = alt;
    return true;
}

// ---- matcher -------------------------------------------------------------
//
// The matcher is continuation-passing. Every match of a node is given the
// continuation that must match after it, so a quantified or alternated node
// can hand a position back to a continuation that lives in any *enclosing*
// group, not only in its own sequence. Before this, the "rest of the pattern"
// was a (sequence, index) pair belonging to the immediate parent sequence:
// /(a+)(a+)/ could not match "aaa", because the first group's repeat had
// nowhere to hand back the third "a" -- its own sequence was finished, and the
// parent's continuation was invisible from inside the group.

typedef struct RCont RCont;

enum { RC_SEQ, RC_GROUP, RC_REPEAT };

struct RCont {
    int kind;
    RNode *seq;   // RC_SEQ: the sequence to continue
    int next;     // RC_SEQ: index within that sequence
    int group;    // RC_GROUP: capture whose end this frame records
    RNode *rep;   // RC_REPEAT: the repeat to keep iterating
    int count;    // RC_REPEAT: iterations already taken
    size_t start; // RC_REPEAT: where the last iteration began
    RCont *up;
};

typedef struct {
    const unsigned char *s;
    size_t len;
    int caps[2 * MAX_CAPS];
    int ncaps;
    bool icase, dotall, multiline, unicode;
    int depth;
} Match;

static bool m_match(Match *m, RNode *n, size_t pos, RCont *k, size_t *out);
static bool m_resume(Match *m, RCont *k, size_t pos, size_t *out);
static bool m_seq(Match *m, RNode *seq, int i, size_t pos, RCont *k, size_t *out);
static bool m_repeat(Match *m, RNode *rep, int count, size_t pos, RCont *k,
                     size_t *out);

static void save_caps(const Match *m, int *saved) {
    memcpy(saved, m->caps, sizeof(int) * (size_t)m->ncaps);
}

// A repetition resets the captures inside its own atom, so what a group ends up
// holding is what its last participating iteration gave it -- JavaScript's rule,
// and the reason `/(?:(a)|b)+/` on "ab" reports an undefined group 1.
static void reset_atom_caps(Match *m, const RNode *n) {
    if (!n) return;
    if (n->kind == RN_GROUP && n->group >= 0 && 2 * n->group + 1 < m->ncaps) {
        m->caps[2 * n->group] = -1;
        m->caps[2 * n->group + 1] = -1;
    }
    for (int i = 0; i < n->nkids; i++) reset_atom_caps(m, n->kids[i]);
}
static void restore_caps(Match *m, const int *saved) {
    memcpy(m->caps, saved, sizeof(int) * (size_t)m->ncaps);
}

static bool byte_eq(const Match *m, int a, int b) {
    if (a == b) return true;
    if (!m->icase) return false;
    return tolower(a) == tolower(b);
}

static bool is_word(int c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') || c == '_';
}

// One UTF-8 code point at `at`; invalid sequences are read as a single byte.
static uint32_t utf8_decode_at(const unsigned char *s, size_t len, size_t at,
                               int *nbytes) {
    unsigned char c = s[at];
    if (c < 0x80) {
        *nbytes = 1;
        return c;
    }
    int need;
    uint32_t cp;
    if ((c & 0xE0) == 0xC0) {
        need = 1;
        cp = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
        need = 2;
        cp = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
        need = 3;
        cp = c & 0x07;
    } else {
        *nbytes = 1;
        return c;
    }
    if (at + (size_t)need >= len) {
        *nbytes = 1;
        return c;
    }
    for (int i = 1; i <= need; i++) {
        unsigned char cc = s[at + (size_t)i];
        if ((cc & 0xC0) != 0x80) {
            *nbytes = 1;
            return c;
        }
        cp = (cp << 6) | (cc & 0x3F);
    }
    *nbytes = need + 1;
    return cp;
}

// The code point that a match starting at `pos` sees, or false when `pos` is a
// stray continuation byte: a property, and a dot under `u`, match characters,
// so they never match the middle of one.
static bool char_at(const Match *m, size_t pos, uint32_t *cp, int *nbytes) {
    *cp = utf8_decode_at(m->s, m->len, pos, nbytes);
    return !(*nbytes == 1 && (*cp & 0xC0) == 0x80);
}

static bool range_has(const uint32_t (*ranges)[2], int count, uint32_t cp) {
    int lo = 0, hi = count - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (cp < ranges[mid][0]) hi = mid - 1;
        else if (cp > ranges[mid][1]) lo = mid + 1;
        else return true;
    }
    return false;
}

// The repeat fast path advances one byte per atom, so an atom that can match a
// whole code point -- a dot under `u`, or a class that carries a property --
// takes the general one.
static bool simple_atom(const Match *m, const RNode *n) {
    // A literal byte advances one byte unless `i` lets it reach a code point
    // above ASCII, which is two bytes or more.
    if (n->kind == RN_CHAR) return !m->icase;
    if (n->kind == RN_LIT) return false;
    if (n->kind == RN_ANY) return !m->unicode;
    // Under `i` a class reaches a code point above ASCII, which is two bytes or
    // more, so the one-byte advance this path takes is wrong for it.
    return n->kind == RN_CLASS && n->nprops == 0 && !m->icase;
}

// The code point a character folds to under simple case folding, or itself.
static uint32_t fold_of(uint32_t cp) {
    int lo = 0, hi = (int)(sizeof unicode_folds / sizeof unicode_folds[0]) - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (cp < unicode_folds[mid].cp) hi = mid - 1;
        else if (cp > unicode_folds[mid].cp) lo = mid + 1;
        else return unicode_folds[mid].fold;
    }
    return cp;
}

// Does any member of `cp`'s folding class fall inside the set? JavaScript
// compares canonicalized code points, so under `i` a `\p{Lu}` set also holds the
// lowercase members of its letters -- `ï` included, not just ASCII.
// The character's upper case when that is one code point, or itself. `i` on a
// literal folds by this, not by case folding: `/k/i` does not match the Kelvin
// sign and `/ß/i` does not match "ẞ", because their upper case is themselves or
// two code points. A property folds differently -- see fold_in_range.
static uint32_t upper_of(uint32_t cp) {
    int lo = 0, hi = (int)(sizeof unicode_upper / sizeof unicode_upper[0]) - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (cp < unicode_upper[mid].cp) hi = mid - 1;
        else if (cp > unicode_upper[mid].cp) lo = mid + 1;
        else return unicode_upper[mid].fold;
    }
    return cp;
}

// The code point a case-insensitive comparison sees. Without `u` that is the
// simple upper case, with one exception JavaScript keeps: a character above
// ASCII whose upper case falls back into ASCII stays itself, so `/\u017f/i`
// does not match "s". With `u` it is simple case folding instead, which is the
// pair `ſ`/`s`, the Kelvin sign and "k", and the Angstrom sign and "å" -- all
// of which the upper case alone cannot reach.
static uint32_t canon_cp(uint32_t cp, bool unicode) {
    if (unicode) return fold_of(cp);
    uint32_t up = upper_of(cp);
    if (cp >= 0x80 && up < 0x80) return cp;
    return up;
}

// Does a code-point member of these ranges equal `cp` under `i`? The rule is the
// one every other comparison uses: under `u` it is simple case folding, without
// `u` it is the upper case with JavaScript's guard holding back a character whose
// upper case falls into ASCII. Both sides go through it, so a member written as
// `[\u{212a}]` folds exactly like `[k]` -- `/[k\u{212a}]/iu` matches both -- and
// `[ſ]` does not match "s" without `u`.
static bool canon_in_range(const uint32_t (*ranges)[2], int count, uint32_t cp,
                           bool unicode) {
    uint32_t c = canon_cp(cp, unicode);
    if (range_has(ranges, count, c)) return true;
    const UnicodeFold *by =
        unicode ? unicode_folds_by_result : unicode_upper_by_result;
    int n = unicode
                ? (int)(sizeof unicode_folds_by_result / sizeof unicode_folds_by_result[0])
                : (int)(sizeof unicode_upper_by_result / sizeof unicode_upper_by_result[0]);
    int lo = 0, hi = n - 1, first = -1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (by[mid].fold < c) lo = mid + 1;
        else { first = mid; hi = mid - 1; }
    }
    if (first < 0) return false;
    // A member may be the other half of the pair, and the guard holds a member
    // back exactly as it holds the subject back.
    for (int i = first; i < n && by[i].fold == c; i++)
        if (canon_cp(by[i].cp, unicode) == c && range_has(ranges, count, by[i].cp))
            return true;
    return false;
}

static bool fold_in_range(const uint32_t (*ranges)[2], int count, uint32_t cp) {
    uint32_t f = fold_of(cp);
    if (range_has(ranges, count, f)) return true;
    int n = (int)(sizeof unicode_folds_by_result /
                  sizeof unicode_folds_by_result[0]);
    int lo = 0, hi = n - 1, first = -1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (unicode_folds_by_result[mid].fold < f) lo = mid + 1;
        else { first = mid; hi = mid - 1; }
    }
    if (first < 0) return false;
    for (int i = first; i < n && unicode_folds_by_result[i].fold == f; i++)
        if (range_has(ranges, count, unicode_folds_by_result[i].cp)) return true;
    return false;
}

// JavaScript's line terminators are LF, CR, U+2028 and U+2029; `^` and `$` count
// every one of them under `m`, not just the two ASCII bytes.
static bool terminator_ends_at(const Match *m, size_t pos) {
    if (pos == 0) return false;
    unsigned char c = m->s[pos - 1];
    if (c == '\n' || c == '\r') return true;
    return pos >= 3 && m->s[pos - 3] == 0xE2 && m->s[pos - 2] == 0x80 &&
           (c == 0xA8 || c == 0xA9);
}

static bool terminator_starts_at(const Match *m, size_t pos) {
    if (pos >= m->len) return false;
    unsigned char c = m->s[pos];
    if (c == '\n' || c == '\r') return true;
    return pos + 2 < m->len && c == 0xE2 && m->s[pos + 1] == 0x80 &&
           (m->s[pos + 2] == 0xA8 || m->s[pos + 2] == 0xA9);
}

// A backreference compares its captured text the way a literal compares the
// subject: code point by code point, folding through the same rule. It walked
// bytes with the C library's ASCII fold, so `/(é)\1/i` never matched "éÉ" while
// `/é/i` did match "É" -- the fold stopped at the first byte above ASCII.
// Returns the bytes the subject contributed, which need not equal the capture's
// length once a fold crosses a byte boundary.
static bool backref_same(const Match *m, size_t a, size_t b, size_t len,
                         size_t *consumed) {
    size_t i = 0, j = b;
    while (i < len) {
        uint32_t ca = 0, cb = 0;
        int na = 0, nb = 0;
        if (j >= m->len) return false;
        if (!char_at(m, a + i, &ca, &na)) return false;
        if (!char_at(m, j, &cb, &nb)) return false;
        if (ca != cb &&
            !(m->icase && canon_cp(ca, m->unicode) == canon_cp(cb, m->unicode)))
            return false;
        i += (size_t)na;
        j += (size_t)nb;
    }
    *consumed = j - b;
    return true;
}

static bool prop_has(const RProp *p, uint32_t cp, bool icase, bool unicode) {
    bool hit = range_has(p->ranges, p->nranges, cp);
    if (!hit && icase)
        hit = p->canon ? canon_in_range(p->ranges, p->nranges, cp, unicode)
                       : fold_in_range(p->ranges, p->nranges, cp);
    return p->neg ? !hit : hit;
}

// Does the class match the character at `pos`, and how many bytes is that
// character? A class with a property in it matches whole code points, so a
// stray continuation byte is not one and the class does not match there.
static bool class_match_at(const Match *m, RNode *n, size_t pos, int *nbytes) {
    int b = (unsigned char)m->s[pos];
    *nbytes = 1;
    // A continuation byte is the middle of a character, not a character: no
    // class matches there, negated ones included, or `/[^a-z]/iu` finds the
    // second byte of "ſ" and reports a match the whole character rules out.
    if ((b & 0xC0) == 0x80) return false;
    bool hit = get_bit(n->cls, b);
    if (!hit && m->icase) {
        int lo = tolower(b), up = toupper(b);
        hit = get_bit(n->cls, lo) || get_bit(n->cls, up);
    }
    if (!hit && m->icase && b >= 0x80) {
        // `/[a-z]/iu` holds the long s because `u` folds it to "s", and a byte
        // set cannot hold that: the member is reached by folding the subject's
        // code point. The set's own members fold too, or `/[K]/iu` would miss
        // the Kelvin sign by holding the capital and comparing the lowercase.
        uint32_t cp = 0;
        int nb = 0;
        if (char_at(m, pos, &cp, &nb)) {
            uint32_t folded = canon_cp(cp, m->unicode);
            if (folded < 0x80 &&
                (get_bit(n->cls, (int)folded) ||
                 get_bit(n->cls, tolower((int)folded)) ||
                 get_bit(n->cls, toupper((int)folded)))) {
                hit = true;
                *nbytes = nb;
            }
        }
    }
    if (n->nprops) {
        uint32_t cp = 0;
        int nb = 0;
        if (!char_at(m, pos, &cp, &nb)) return false;
        *nbytes = nb; // a negated class matches the whole code point too
        for (int i = 0; i < n->nprops; i++) {
            if (prop_has(&n->props[i], cp, m->icase, m->unicode)) {
                hit = true;
                break;
            }
        }
    }
    return n->neg ? !hit : hit;
}

// Does the literal code point `lit` match the subject at `pos`, and how many
// bytes does that consume? A literal below ASCII compares by byte; above it, and
// for a subject above ASCII, `i` compares through canon_cp -- which is where the
// Kelvin sign folds onto "k" under `u` and, without `u`, where a device letter
// whose upper case fell into ASCII is held back. One rule for the matcher and for
// the repeat's probe, so a repetition counts what a single match would take.
static bool lit_at(const Match *m, uint32_t lit, size_t pos, int *nbytes) {
    if (pos >= m->len) return false;
    uint32_t cp = 0;
    int nb = 0;
    if (!char_at(m, pos, &cp, &nb)) return false;
    if (cp != lit && !(m->icase && canon_cp(cp, m->unicode) == canon_cp(lit, m->unicode)))
        return false;
    *nbytes = nb;
    return true;
}

static bool atom_at(Match *m, RNode *n, size_t pos) {
    if (pos >= m->len) return false;
    int c = m->s[pos];
    if (n->kind == RN_CHAR || n->kind == RN_LIT) {
        uint32_t lit = n->kind == RN_CHAR ? (uint32_t)(unsigned char)n->ch : n->cp;
        int nb = 0;
        return lit_at(m, lit, pos, &nb);
    }
    if (n->kind == RN_ANY) return m->dotall || (c != '\n' && c != '\r');
    int nbytes = 1;
    return class_match_at(m, n, pos, &nbytes);
}

// Continues with whatever must follow the node just matched, at `pos`.
static bool m_resume(Match *m, RCont *k, size_t pos, size_t *out) {
    if (!k) {
        *out = pos;
        return true;
    }
    switch (k->kind) {
        case RC_SEQ:
            return m_seq(m, k->seq, k->next, pos, k->up, out);
        case RC_GROUP: {
            int g = k->group;
            int old_end = 2 * g + 1 < m->ncaps ? m->caps[2 * g + 1] : -1;
            if (2 * g + 1 < m->ncaps) m->caps[2 * g + 1] = (int)pos;
            if (m_resume(m, k->up, pos, out)) return true;
            if (2 * g + 1 < m->ncaps) m->caps[2 * g + 1] = old_end;
            return false;
        }
        case RC_REPEAT:
            // An iteration that consumed nothing cannot be repeated: one empty
            // pass already proved there is nothing here to consume.
            if (pos == k->start) return m_resume(m, k->up, pos, out);
            return m_repeat(m, k->rep, k->count, pos, k->up, out);
    }
    return false;
}

// A plain atom repeated: the skips do not recurse, so a long string does not
// build a long stack of repeat frames.
static bool m_repeat_simple(Match *m, RNode *rep, size_t pos, RCont *k,
                            size_t *out) {
    size_t start = pos;
    size_t count = 0;
    while (count < (size_t)rep->max && atom_at(m, rep->kids[0], pos)) {
        pos++;
        count++;
    }
    if (count < (size_t)rep->min) return false;
    if (rep->greedy) {
        for (size_t take = count;; take--) {
            if (m_resume(m, k, start + take, out)) return true;
            if (take <= (size_t)rep->min) break;
        }
    } else {
        for (size_t take = (size_t)rep->min; take <= count; take++) {
            if (m_resume(m, k, start + take, out)) return true;
        }
    }
    return false;
}

static bool m_repeat(Match *m, RNode *rep, int count, size_t pos, RCont *k,
                     size_t *out) {
    if (simple_atom(m, rep->kids[0]))
        return m_repeat_simple(m, rep, pos, k, out);

    if (rep->greedy) {
        if (count < rep->max) {
            int saved[2 * MAX_CAPS];
            save_caps(m, saved);
            reset_atom_caps(m, rep->kids[0]);
            RCont frame = {RC_REPEAT, NULL, 0, -1, rep, count + 1, pos, k};
            if (m_match(m, rep->kids[0], pos, &frame, out)) return true;
            restore_caps(m, saved);
        }
        if (count >= rep->min) return m_resume(m, k, pos, out);
        return false;
    }
    if (count >= rep->min && m_resume(m, k, pos, out)) return true;
    if (count < rep->max) {
        int saved[2 * MAX_CAPS];
        save_caps(m, saved);
        reset_atom_caps(m, rep->kids[0]);
        RCont frame = {RC_REPEAT, NULL, 0, -1, rep, count + 1, pos, k};
        if (m_match(m, rep->kids[0], pos, &frame, out)) return true;
        restore_caps(m, saved);
    }
    return false;
}

static bool m_group(Match *m, RNode *n, size_t pos, RCont *k, size_t *out) {
    int g = n->group;
    int old_start = g >= 0 && 2 * g < m->ncaps ? m->caps[2 * g] : -1;
    int old_end = g >= 0 && 2 * g + 1 < m->ncaps ? m->caps[2 * g + 1] : -1;
    if (g >= 0 && 2 * g + 1 < m->ncaps) m->caps[2 * g] = (int)pos;
    RCont frame = {RC_GROUP, NULL, 0, g, NULL, 0, 0, k};
    if (m_match(m, n->kids[0], pos, &frame, out)) return true;
    if (g >= 0 && 2 * g + 1 < m->ncaps) {
        m->caps[2 * g] = old_start;
        m->caps[2 * g + 1] = old_end;
    }
    return false;
}

static bool m_look(Match *m, RNode *n, size_t pos, RCont *k, size_t *out) {
    int initial[2 * MAX_CAPS];
    save_caps(m, initial);
    bool hit = false;
    if (n->behind) {
        // Try every start whose match ends exactly here.
        for (size_t start = pos + 1; start-- > 0;) {
            int saved[2 * MAX_CAPS];
            save_caps(m, saved);
            size_t end = 0;
            if (m_match(m, n->kids[0], start, NULL, &end) && end == pos) {
                hit = true;
                break;
            }
            restore_caps(m, saved);
        }
    } else {
        size_t ignored = 0;
        hit = m_match(m, n->kids[0], pos, NULL, &ignored);
    }
    if (n->neg || !hit) restore_caps(m, initial);
    if (n->neg ? !hit : hit) return m_resume(m, k, pos, out);
    return false;
}

static bool m_match(Match *m, RNode *n, size_t pos, RCont *k, size_t *out) {
    if (m->depth++ > 10000) {
        m->depth--;
        return false;
    }
    bool ok = false;
    switch (n->kind) {
        case RN_ALT: {
            int saved[2 * MAX_CAPS];
            for (int i = 0; i < n->nkids && !ok; i++) {
                save_caps(m, saved);
                if (!m_match(m, n->kids[i], pos, k, out)) restore_caps(m, saved);
                else ok = true;
            }
            break;
        }
        case RN_SEQ:
            ok = m_seq(m, n, 0, pos, k, out);
            break;
        case RN_CHAR:
        case RN_LIT: {
            int nb = 0;
            uint32_t lit = n->kind == RN_CHAR ? (uint32_t)(unsigned char)n->ch : n->cp;
            if (lit_at(m, lit, pos, &nb)) ok = m_resume(m, k, pos + (size_t)nb, out);
            break;
        }
        case RN_ANY: {
            if (pos >= m->len) break;
            if (!m->unicode) {
                if (m->dotall || (m->s[pos] != '\n' && m->s[pos] != '\r'))
                    ok = m_resume(m, k, pos + 1, out);
                break;
            }
            uint32_t cp = 0;
            int nb = 0;
            if (!char_at(m, pos, &cp, &nb)) break;
            bool terminator =
                cp == '\n' || cp == '\r' || cp == 0x2028 || cp == 0x2029;
            if (m->dotall || !terminator) ok = m_resume(m, k, pos + (size_t)nb, out);
            break;
        }
        case RN_CLASS: {
            int nbytes = 1;
            if (pos < m->len && class_match_at(m, n, pos, &nbytes))
                ok = m_resume(m, k, pos + (size_t)nbytes, out);
            break;
        }
        case RN_GROUP:
            ok = m_group(m, n, pos, k, out);
            break;
        case RN_BOL:
            if (pos == 0 || (m->multiline && terminator_ends_at(m, pos)))
                ok = m_resume(m, k, pos, out);
            break;
        case RN_EOL:
            if (pos == m->len || (m->multiline && terminator_starts_at(m, pos)))
                ok = m_resume(m, k, pos, out);
            break;
        case RN_WORDB: {
            bool before = pos > 0 && is_word(m->s[pos - 1]);
            bool after = pos < m->len && is_word(m->s[pos]);
            bool boundary = before != after;
            if (n->neg) boundary = !boundary;
            if (boundary) ok = m_resume(m, k, pos, out);
            break;
        }
        case RN_BACKREF: {
            int g = n->group;
            if (g < 0 || 2 * g + 1 >= m->ncaps) break;
            if (m->caps[2 * g] < 0 || m->caps[2 * g + 1] < 0) {
                // A group that did not take part matches the empty string.
                ok = m_resume(m, k, pos, out);
                break;
            }
            size_t a = (size_t)m->caps[2 * g], b = (size_t)m->caps[2 * g + 1];
            size_t consumed = 0;
            if (backref_same(m, a, pos, b - a, &consumed))
                ok = m_resume(m, k, pos + consumed, out);
            break;
        }
        case RN_PROPERTY: {
            uint32_t cp = 0;
            int nb = 0;
            if (pos < m->len && char_at(m, pos, &cp, &nb)) {
                RProp p = {n->ranges, n->nranges, n->neg};
                if (prop_has(&p, cp, m->icase, m->unicode))
                    ok = m_resume(m, k, pos + (size_t)nb, out);
            }
            break;
        }
        case RN_LOOK:
            ok = m_look(m, n, pos, k, out);
            break;
        case RN_REPEAT:
            ok = m_repeat(m, n, 0, pos, k, out);
            break;
    }
    m->depth--;
    return ok;
}

static bool m_seq(Match *m, RNode *seq, int i, size_t pos, RCont *k,
                  size_t *out) {
    if (!seq || i >= seq->nkids) return m_resume(m, k, pos, out);
    RCont frame = {RC_SEQ, seq, i + 1, -1, NULL, 0, 0, k};
    return m_match(m, seq->kids[i], pos, &frame, out);
}

// ---- running a pattern ---------------------------------------------------

typedef struct {
    bool ok;
    size_t start, end;
    int caps[2 * MAX_CAPS];
} Run;

static void resolve_names(RNode *n, RParse *rp) {
    if (!n) return;
    if (n->kind == RN_BACKREF && n->name) {
        int group = -1;
        for (int i = 0; i < rp->nnames; i++) {
            if (!strcmp(rp->names[i], n->name)) {
                group = rp->name_group[i];
                break;
            }
        }
        if (group < 0) {
            parse_error(rp, "invalid named capture referenced");
            return;
        }
        n->group = group;
        free(n->name);
        n->name = NULL;
    }
    for (int i = 0; i < n->nkids; i++) resolve_names(n->kids[i], rp);
}

static void free_names(RParse *rp) {
    for (int i = 0; i < rp->nnames; i++) free(rp->names[i]);
    rp->nnames = 0;
}

// Parses the pattern. `names`, when given, receives a map of capture name to
// capture number (undefined when the pattern names no capture); the caller
// keeps it on the object, and a search that only needs the tree passes NULL.
static bool regex_parse(const Regex *re, RNode **root, int *ngroups,
                        Value *names, const char **why) {
    const char *src = str_view(re->source)->data;
    RParse rp = {src, src, strlen(src), re->ignore_case, 0, NULL, {NULL}, {0}, 0,
                 re->unicode_sets, 0};
    if (why) *why = NULL;
    if (!parse_alt(&rp, root)) {
        rnode_free(*root);
        *root = NULL;
        if (why) *why = rp.err;
        free_names(&rp);
        return false;
    }
    resolve_names(*root, &rp);
    if (rp.err || *rp.p != 0) {
        rnode_free(*root);
        *root = NULL;
        if (why) *why = rp.err;
        free_names(&rp);
        return false;
    }
    *ngroups = rp.ngroups;
    if (names) {
        *names = V_UNDEF;
        if (rp.nnames > 0) {
            Value map = tandem_objmap_new();
            for (int i = 0; i < rp.nnames; i++)
                tandem_objmap_set(map, rp.names[i],
                                  from_double((double)rp.name_group[i]));
            *names = map;
        }
    }
    free_names(&rp);
    return true;
}

// ---- the compiled program, kept -------------------------------------------
//
// `regex_run` used to parse the pattern on every attempt, so two hundred
// thousand tests of one `/re/` parsed it two hundred thousand times: the parse
// was most of what a short match cost, and it was pure repetition. A program is
// now kept for the patterns this process has already built, keyed by the source
// text and the flags.
//
// The cache is bounded, so a program that forms patterns from input cannot grow
// it without limit, and a pattern that names its captures is not cached: the
// name table belongs to the object that owns it, and a cached tree would be
// shared with an object whose names were never filled in. Those patterns take
// the parse they always took.
#define PROG_CACHE_MAX 32

typedef struct {
    char *key;   // "pattern/flags", malloc'd; the object's strings are collected
    size_t klen;
    RNode *root;
    int ngroups;
} ProgEntry;

static ProgEntry prog_cache[PROG_CACHE_MAX];
static int prog_cache_count;

static char *prog_key(const Regex *re, size_t *klen) {
    Str *p = str_view(re->source), *f = str_view(re->flags);
    char *k = malloc(p->len + f->len + 2);
    if (!k) return NULL;
    memcpy(k, p->data, p->len);
    k[p->len] = '/';
    memcpy(k + p->len + 1, f->data, f->len);
    *klen = (size_t)p->len + 1 + f->len;
    return k;
}

static RNode *prog_find(const Regex *re, int *ngroups) {
    size_t klen = 0;
    char *k = prog_key(re, &klen);
    if (!k) return NULL;
    RNode *root = NULL;
    for (int i = 0; i < prog_cache_count; i++) {
        if (prog_cache[i].klen == klen &&
            memcmp(prog_cache[i].key, k, klen) == 0) {
            root = prog_cache[i].root;
            *ngroups = prog_cache[i].ngroups;
            break;
        }
    }
    free(k);
    return root;
}

// Keeps `root` for later runs of the same pattern.
static void prog_keep(const Regex *re, RNode *root, int ngroups) {
    if (prog_cache_count >= PROG_CACHE_MAX) return;
    size_t klen = 0;
    char *k = prog_key(re, &klen);
    if (!k) return;
    prog_cache[prog_cache_count].key = k;
    prog_cache[prog_cache_count].klen = klen;
    prog_cache[prog_cache_count].root = root;
    prog_cache[prog_cache_count].ngroups = ngroups;
    prog_cache_count++;
}

// Whether the pattern can only match at byte zero: it starts with `^` and the
// `m` flag is off. A scan that tries every offset pays for a match attempt per
// byte of every line that does not match, which for an anchored pattern is all
// of them but the first.
static bool prog_starts_at_zero(const RNode *n) {
    if (!n) return false;
    if (n->kind == RN_BOL) return true;
    if (n->kind == RN_GROUP && n->nkids == 1) return prog_starts_at_zero(n->kids[0]);
    if (n->kind == RN_SEQ && n->nkids > 0) return prog_starts_at_zero(n->kids[0]);
    return false;
}

// Runs the pattern at or after `start`; with `anchored` only at `start`.
static bool regex_run(const Regex *re, const char *str, size_t len, size_t start,
                      bool anchored, Run *run) {
    RNode *root = NULL;
    int ngroups = 0;
    bool owned = false;
    root = prog_find(re, &ngroups);
    if (!root) {
        if (!regex_parse(re, &root, &ngroups, NULL, NULL)) return false;
        owned = true;
    }
    if (start > len) start = len;

    Match m;
    memset(&m, 0, sizeof m);
    m.s = (const unsigned char *)str;
    m.len = len;
    m.ncaps = (ngroups + 1 <= MAX_CAPS ? ngroups + 1 : MAX_CAPS) * 2;
    m.icase = re->ignore_case;
    m.dotall = re->dotall;
    m.multiline = re->multiline;
    // `v` is `u` for matching: code points, not bytes.
    m.unicode = re->unicode || re->unicode_sets;

    bool found = false;
    bool pinned = !re->multiline && prog_starts_at_zero(root);
    for (size_t at = start; at <= len; at++) {
        for (int i = 0; i < m.ncaps; i++) m.caps[i] = -1;
        m.depth = 0;
        size_t end;
        if (m_match(&m, root, at, NULL, &end)) {
            run->ok = true;
            run->start = at;
            run->end = end;
            memcpy(run->caps, m.caps, sizeof(int) * (size_t)m.ncaps);
            run->caps[0] = (int)at;
            run->caps[1] = (int)end;
            found = true;
            break;
        }
        // A pattern that begins with `^`, with no `m`, cannot match anywhere
        // but byte zero, so a failed attempt there is the answer.
        if (anchored || pinned) break;
    }
    if (owned) rnode_free(root);
    return found;
}

// ---- the object ----------------------------------------------------------

static bool flags_parse(Value flags, bool *d, bool *g, bool *i, bool *m, bool *s,
                        bool *y, bool *u, bool *v) {
    Str *f = str_view(flags);
    bool seen[128] = {false};
    for (uint32_t k = 0; k < f->len; k++) {
        int c = (unsigned char)f->data[k];
        if (c >= 128 || seen[c]) return false;
        seen[c] = true;
        switch (c) {
            case 'd': *d = true; break;
            case 'g': *g = true; break;
            case 'i': *i = true; break;
            case 'm': *m = true; break;
            case 's': *s = true; break;
            case 'y': *y = true; break;
            case 'u': *u = true; break;
            case 'v': *v = true; break;
            default: return false;
        }
    }
    return true;
}

// RegExp(pattern[, flags]): a regular expression built from runtime strings,
// where a literal is built from a compile-time one. A regex given as the
// pattern contributes its source and, when no flags are passed, its own flags,
// which is what `new RegExp(existing)` does in JavaScript. The object itself is
// the same as a literal's: same methods, same `source`/`flags`/`lastIndex`.
Value tandem_b_regexp(Value self, int argc, Value a0, Value a1, Value a2,
                      Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a2; (void)a3; (void)a4; (void)a5;
    Value empty = tandem_str_new("", 0);
    // No pattern is the empty group, which is what `String(new RegExp())`
    // reports as `/(?:)/`.
    if (a0 == V_UNDEF)
        return tandem_regex_new(tandem_str_new("(?:)", 4), empty, 0, 0);
    if (is_ptr(a0) && ((Obj *)to_ptr(a0))->tag == T_REGEX) {
        Regex *r = (Regex *)to_ptr(a0);
        return tandem_regex_new(r->source, a1 == V_UNDEF ? r->flags : a1, 0, 0);
    }
    Value pattern = tandem_str_from_value(a0);
    return tandem_regex_new(pattern, a1 == V_UNDEF ? empty : a1, 0, 0);
}

Value tandem_regex_new(Value pattern, Value flags, int line, int col) {
    if (!is_str(pattern) || !is_str(flags))
        tandem_panic("Type error: a regular expression needs a pattern and flags",
                     line, col);

    bool d = false, g = false, i = false, m = false, s = false, y = false;
    bool u = false, v = false;
    if (!flags_parse(flags, &d, &g, &i, &m, &s, &y, &u, &v))
        tandem_panic("Syntax error: invalid regular expression flags", line, col);
    // `v` is `u` with set notation: the two cannot be asked for together, and
    // JavaScript reports the code-point one under `v` only.
    if (u && v)
        tandem_panic("Syntax error: invalid regular expression flags", line, col);

    Regex *re = (Regex *)tandem_alloc(sizeof(Regex));
    memset(re, 0, sizeof *re);
    re->h.tag = T_REGEX;
    re->h.size = sizeof(Regex);
    re->source = pattern;
    // JavaScript reports flags in its own order, not the order they were written.
    char canonical[8];
    int nc = 0;
    if (d) canonical[nc++] = 'd';
    if (g) canonical[nc++] = 'g';
    if (i) canonical[nc++] = 'i';
    if (m) canonical[nc++] = 'm';
    if (s) canonical[nc++] = 's';
    if (u) canonical[nc++] = 'u';
    if (v) canonical[nc++] = 'v';
    if (y) canonical[nc++] = 'y';
    re->flags = tandem_str_new(canonical, (size_t)nc);
    re->has_indices = d;
    re->global = g;
    re->ignore_case = i;
    re->multiline = m;
    re->dotall = s;
    re->sticky = y;
    re->unicode = u;
    re->unicode_sets = v;

    RNode *root = NULL;
    int ngroups = 0;
    const char *why = NULL;
    if (!regex_parse(re, &root, &ngroups, &re->names, &why)) {
        char buf[512];
        // A parse that knows why says so; a refusal that does not names the
        // pattern, which is all the older diagnostics ever did.
        if (why)
            snprintf(buf, sizeof buf, "Syntax error: %s", why);
        else
            snprintf(buf, sizeof buf, "Syntax error: invalid regular expression /%s/",
                     str_view(pattern)->data);
        tandem_panic(buf, line, col);
    }
    re->ngroups = ngroups;
    if (re->names == V_UNDEF)
        prog_keep(re, root, ngroups); // kept for this pattern's next run
    else
        rnode_free(root); // a named pattern is not cached; its table is per object
    return ptr_value(re);
}

static Value run_match_string(const char *s, const Run *run) {
    return tandem_str_new(s + run->start, run->end - run->start);
}

static Value capture_at(const char *str, const Run *run, int g) {
    if (g >= MAX_CAPS || run->caps[2 * g] < 0) return V_UNDEF;
    return tandem_str_new(str + run->caps[2 * g],
                          (size_t)(run->caps[2 * g + 1] - run->caps[2 * g]));
}

// The named captures as an object, or undefined when the pattern names none,
// which is what JavaScript reports and what makes `m.groups.x` a real lookup.
static Value groups_object(const Regex *re, const char *str, const Run *run) {
    if (re->names == V_UNDEF) return V_UNDEF;
    ObjMap *names = (ObjMap *)to_ptr(re->names);
    Value out = tandem_objmap_new();
    for (uint32_t i = 0; i < names->len; i++) {
        int g = (int)to_double(names->vals[i]);
        tandem_objmap_set(out, names->keys[i], capture_at(str, run, g));
    }
    return out;
}

// A byte offset as a code-point index, which is what every JavaScript match
// offset is. `tandem_str_cp_index` walks from byte zero, so converting each
// match of a /g scan on its own would make the scan O(n^2) on a subject with a
// multi-byte character: the cursor on the object keeps the conversion one pass
// over the whole scan. A seek backwards (a reset lastIndex, a sticky pattern)
// starts the count again from zero, and an ASCII subject is its own index.
static double cp_index(Regex *re, Str *s, size_t at) {
    if (at > s->len) at = s->len;
    if (s->cap & STR_ASCII) return (double)at;
    if (at < re->cp_cursor_byte) {
        re->cp_cursor_byte = 0;
        re->cp_cursor_index = 0;
    }
    size_t i = re->cp_cursor_byte;
    double n = re->cp_cursor_index;
    for (; i < at; i++)
        if (((unsigned char)s->data[i] & 0xC0) != 0x80) n += 1;
    re->cp_cursor_byte = at;
    re->cp_cursor_index = n;
    return n;
}

// A capture's span as the two-element array `indices` holds, in code points
// like every other offset of a match. A group that did not take part is
// undefined rather than a pair of zeroes, which is what JavaScript reports.
static Value span_at(Regex *re, Str *s, const Run *run, int g) {
    if (g >= MAX_CAPS || run->caps[2 * g] < 0 || run->caps[2 * g + 1] < 0)
        return V_UNDEF;
    Value pair = tandem_array_new(2);
    tandem_array_push(pair, from_double(cp_index(re, s, (size_t)run->caps[2 * g])));
    tandem_array_push(pair, from_double(cp_index(re, s, (size_t)run->caps[2 * g + 1])));
    return pair;
}

// The named captures' spans, keyed by name, the way `groups` is keyed by name.
static Value indices_groups(Regex *re, Str *s, const Run *run) {
    ObjMap *names = (ObjMap *)to_ptr(re->names);
    Value out = tandem_objmap_new();
    for (uint32_t i = 0; i < names->len; i++) {
        int g = (int)to_double(names->vals[i]);
        tandem_objmap_set(out, names->keys[i], span_at(re, s, run, g));
    }
    return out;
}

// The `indices` of a match under `d`: the whole match's span at 0, a span per
// capture, and the named spans in a `groups` object. The spans are the data the
// matcher already records, seen as positions instead of as text.
static Value indices_object(Regex *re, Str *s, const Run *run) {
    Value out = tandem_objmap_new();
    char key[16];
    tandem_objmap_set(out, "0", span_at(re, s, run, 0));
    for (int gi = 1; gi <= re->ngroups; gi++) {
        snprintf(key, sizeof key, "%d", gi);
        tandem_objmap_set(out, key, span_at(re, s, run, gi));
    }
    tandem_objmap_set(out, "length", from_double((double)re->ngroups + 1));
    tandem_objmap_set(out, "groups",
                      re->names == V_UNDEF ? V_UNDEF : indices_groups(re, s, run));
    return out;
}

// The object a match produces. JavaScript keys the whole match and every
// capture by number -- m[0], m[1] -- reports their count as length, and puts
// the named captures in a `groups` object, undefined when nothing is named.
// `match` and `groupCount` are Tandem's own spelling of the first entry and of
// captures-1 and stay for code already written against them.
static Value exec_object(Regex *re, Str *s, const Run *run) {
    const char *str = s->data;
    size_t len = s->len;
    Value o = tandem_objmap_new();
    char key[16];
    tandem_objmap_set(o, "0", run_match_string(str, run));
    for (int gi = 1; gi <= re->ngroups; gi++) {
        snprintf(key, sizeof key, "%d", gi);
        tandem_objmap_set(o, key, capture_at(str, run, gi));
    }
    tandem_objmap_set(o, "length", from_double((double)re->ngroups + 1));
    tandem_objmap_set(o, "index",
                      from_double(cp_index(re, s, run->start)));
    tandem_objmap_set(o, "input", tandem_str_new(str, len));
    tandem_objmap_set(o, "groups", groups_object(re, str, run));
    tandem_objmap_set(o, "groupCount", from_double((double)re->ngroups));
    tandem_objmap_set(o, "match", run_match_string(str, run));
    if (re->has_indices) tandem_objmap_set(o, "indices", indices_object(re, s, run));
    return o;
}

static Value arg_string(Value v, const char *what) {
    if (!is_str(v)) {
        char buf[160];
        snprintf(buf, sizeof buf, "Type error: %s expects a string", what);
        tandem_panic(buf, 0, 0);
    }
    return v;
}

static bool run_at(Regex *re, const char *s, size_t len, size_t start, Run *run) {
    return regex_run(re, s, len, start, re->sticky, run);
}

static void update_last(Regex *re, const Run *run, bool matched) {
    if (!re->global && !re->sticky) return;
    re->lastIndex = matched ? (int)run->end : 0;
}

static Value regex_test(Regex *re, Value strv) {
    Value sv = arg_string(strv, "test");
    Str *s = str_view(sv);
    size_t start = (re->global || re->sticky) && re->lastIndex > 0
                       ? (size_t)re->lastIndex
                       : 0;
    Run run;
    bool hit = run_at(re, s->data, s->len, start, &run);
    update_last(re, &run, hit);
    return hit ? V_TRUE : V_FALSE;
}

// String#search: where the first match starts, in code points, or -1. It
// ignores lastIndex and does not move it, so a /g pattern is searched once from
// the beginning.
Value tandem_regex_search(Value rev, Value strv) {
    Regex *re = (Regex *)to_ptr(rev);
    Value sv = arg_string(strv, "search");
    Str *s = str_view(sv);
    Run run;
    if (!run_at(re, s->data, s->len, 0, &run)) return from_double(-1);
    return from_double(tandem_str_cp_index(s, run.start));
}

static Value regex_exec(Regex *re, Value strv) {
    Value sv = arg_string(strv, "exec");
    Str *s = str_view(sv);
    size_t start = (re->global || re->sticky) && re->lastIndex > 0
                       ? (size_t)re->lastIndex
                       : 0;
    Run run;
    if (!run_at(re, s->data, s->len, start, &run)) {
        update_last(re, &run, false);
        return V_NULL;
    }
    update_last(re, &run, true);
    return exec_object(re, s, &run);
}

static Value regex_match(Regex *re, Value strv) {
    Value sv = arg_string(strv, "match");
    Str *s = str_view(sv);
    if (!re->global) {
        Run run;
        if (!regex_run(re, s->data, s->len, 0, false, &run)) return V_NULL;
        return exec_object(re, s, &run);
    }
    Value out = tandem_array_new(4);
    size_t at = 0;
    bool any = false;
    while (at <= s->len) {
        Run run;
        if (!regex_run(re, s->data, s->len, at, false, &run)) break;
        tandem_array_push(out, run_match_string(s->data, &run));
        any = true;
        at = run.end > run.start ? run.end : run.end + 1;
    }
    re->lastIndex = 0;
    // A global search that finds nothing answers null, the way the pattern
    // without the flag does: an empty array reads as "found nothing" only to a
    // caller that checks its length.
    return any ? out : V_NULL;
}

static Value regex_match_all(Regex *re, Value strv) {
    Value sv = arg_string(strv, "matchAll");
    Str *s = str_view(sv);
    if (!re->global) {
        const char *msg = "Type error: matchAll requires a global regular expression";
        tandem_throw(tandem_str_new(msg, strlen(msg)));
        return V_UNDEF;
    }
    Value out = tandem_array_new(4);
    size_t at = re->lastIndex > 0 ? (size_t)re->lastIndex : 0;
    while (at <= s->len) {
        Run run;
        if (!regex_run(re, s->data, s->len, at, false, &run)) break;
        tandem_array_push(out, exec_object(re, s, &run));
        at = run.end > run.start ? run.end : run.end + 1;
    }
    // `matchAll` leaves the pattern's own lastIndex where it found it.
    return out;
}

// The capture number a `$<name>` refers to, or -1.
static int named_group(const Regex *re, const char *name, size_t len) {
    if (re->names == V_UNDEF || len == 0) return -1;
    ObjMap *names = (ObjMap *)to_ptr(re->names);
    for (uint32_t i = 0; i < names->len; i++) {
        const char *key = names->keys[i];
        if (strlen(key) == len && memcmp(key, name, len) == 0)
            return (int)to_double(names->vals[i]);
    }
    return -1;
}

// Expands $$, $&, $`, $', $1..$99 and $<name> in a replacement string. A
// reference to a capture the pattern does not have stays literal, a reference
// to a group that did not take part is empty, and $0 is literal because the
// groups are numbered from one.
static void expand_replacement(const char *str, size_t slen, const Run *run,
                               const Regex *re, const char *repl, size_t rlen,
                               char **out, size_t *olen, size_t *ocap) {
    int ngroups = re->ngroups;
    for (size_t i = 0; i < rlen; i++) {
        if (repl[i] != '$' || i + 1 >= rlen) {
            tandem_buf_add(out, olen, ocap, repl + i, 1);
            continue;
        }
        char c = repl[i + 1];
        if (c == '$') {
            tandem_buf_add(out, olen, ocap, "$", 1);
            i++;
        } else if (c == '&') {
            tandem_buf_add(out, olen, ocap, str + run->start, run->end - run->start);
            i++;
        } else if (c == '`') {
            tandem_buf_add(out, olen, ocap, str, run->start);
            i++;
        } else if (c == '\'') {
            size_t rest = slen - run->end;
            tandem_buf_add(out, olen, ocap, str + run->end, rest);
            i++;
        } else if (c == '<' && re->names != V_UNDEF) {
            // $<name>. Without a closing bracket the `$` is literal, and a
            // name the pattern does not define substitutes nothing.
            size_t end = i + 2;
            while (end < rlen && repl[end] != '>') end++;
            if (end >= rlen) {
                tandem_buf_add(out, olen, ocap, repl + i, 1);
                continue;
            }
            int g = named_group(re, repl + i + 2, end - (i + 2));
            if (g > 0 && g < MAX_CAPS && run->caps[2 * g] >= 0)
                tandem_buf_add(out, olen, ocap, str + run->caps[2 * g],
                               (size_t)(run->caps[2 * g + 1] - run->caps[2 * g]));
            i = end;
        } else if (c >= '0' && c <= '9') {
            // Two digits win when they name a group the pattern has; `$0` never
            // does, so the text stays as written.
            int g = -1;
            size_t used = 0;
            if (i + 2 < rlen && repl[i + 2] >= '0' && repl[i + 2] <= '9') {
                int two = (c - '0') * 10 + (repl[i + 2] - '0');
                if (two >= 1 && two <= ngroups) {
                    g = two;
                    used = 3;
                }
            }
            if (g < 0 && c >= '1' && (c - '0') <= ngroups) {
                g = c - '0';
                used = 2;
            }
            if (g > 0 && used) {
                if (g < MAX_CAPS && run->caps[2 * g] >= 0)
                    tandem_buf_add(out, olen, ocap, str + run->caps[2 * g],
                                   (size_t)(run->caps[2 * g + 1] - run->caps[2 * g]));
                i += used - 1;
            } else {
                tandem_buf_add(out, olen, ocap, repl + i, 1);
            }
        } else {
            tandem_buf_add(out, olen, ocap, repl + i, 1);
        }
    }
}

// Where a zero-length match lets the next search start. A zero-length match
// still has to be reported (its replacement text is inserted, its callback
// runs), but the scan must move on or the same empty match is found forever.
// Unicode mode steps a whole code point, the way AdvanceStringIndex steps a
// surrogate pair; otherwise a byte is the unit the matcher works in.
static size_t advance_at(const char *s, size_t len, size_t at, bool unicode) {
    if (at >= len || !unicode) return at + 1;
    int nb = 0;
    utf8_decode_at((const unsigned char *)s, len, at, &nb);
    return at + (size_t)nb;
}

static Value regex_replace(Regex *re, Value strv, Value replv) {
    Value sv = arg_string(strv, "replace");
    bool fn_repl = false;
    if (is_ptr(replv)) {
        uint32_t tag = ((Obj *)to_ptr(replv))->tag;
        fn_repl = tag == T_FN || tag == T_BOUND || tag == T_MBOUND ||
                  tag == T_PARTIAL;
    }
    Value rv = V_UNDEF;
    Str *r = NULL;
    if (!fn_repl) {
        rv = arg_string(replv, "replace");
        r = str_view(rv);
    }
    Str *s = str_view(sv);

    char *out = NULL;
    size_t olen = 0, ocap = 0;
    // `written` is how much of the subject the output has consumed; `search` is
    // where the next match may start. They differ only after an empty match,
    // where the output stays put and the search steps over one character.
    size_t written = 0;
    size_t search = 0;
    for (;;) {
        if (search > s->len) break;
        Run run;
        if (!regex_run(re, s->data, s->len, search, false, &run)) break;
        tandem_buf_add(&out, &olen, &ocap, s->data + written,
                       run.start - written);
        if (fn_repl) {
            Value argv[64];
            int n = 0;
            argv[n++] = run_match_string(s->data, &run);
            for (int gi = 1; gi <= re->ngroups && n < 62; gi++) {
                if (gi >= MAX_CAPS || run.caps[2 * gi] < 0)
                    argv[n++] = V_UNDEF;
                else
                    argv[n++] = tandem_str_new(
                        s->data + run.caps[2 * gi],
                        (size_t)(run.caps[2 * gi + 1] - run.caps[2 * gi]));
            }
            argv[n++] = from_double(cp_index(re, s, run.start));
            argv[n++] = sv;
            // JavaScript appends the named captures as a last argument, only
            // when the pattern has some, so a callback that reads its last
            // parameter reads the groups rather than the offset.
            Value named = groups_object(re, s->data, &run);
            if (named != V_UNDEF && n < 63) argv[n++] = named;
            Value got = tandem_call(replv, n, argv, 0, 0);
            if (tandem_exception_flag) {
                free(out);
                return V_UNDEF;
            }
            Value text = tandem_str_from_value(got);
            tandem_buf_add(&out, &olen, &ocap, str_view(text)->data,
                           str_view(text)->len);
        } else {
            expand_replacement(s->data, s->len, &run, re, r->data, r->len,
                               &out, &olen, &ocap);
        }
        written = run.end;
        search = run.end > run.start
                     ? run.end
                     : advance_at(s->data, s->len, run.end, re->unicode);
        if (!re->global) break;
    }
    tandem_buf_add(&out, &olen, &ocap, s->data + written, s->len - written);
    Value result = tandem_str_new(out ? out : "", olen);
    free(out);
    return result;
}

static Value regex_split(Regex *re, Value strv, Value limv) {
    Value sv = arg_string(strv, "split");
    Str *s = str_view(sv);
    long limit = limv == V_UNDEF ? LONG_MAX
                                : (long)tandem_to_number(limv, "split limit", 0, 0);
    if (limit < 0) limit = LONG_MAX;
    Value out = tandem_array_new(4);
    if (limit == 0) return out;
    size_t size = s->len;
    if (size == 0) {
        // An empty subject splits into nothing when the separator matches it,
        // and into one empty string when it does not.
        Run run;
        if (regex_run(re, s->data, size, 0, true, &run)) return out;
        tandem_array_push(out, tandem_str_new("", 0));
        return out;
    }
    // The separator is looked for as if it were sticky: a match has to start
    // exactly at the scan position. `p` is where the part being built starts
    // and `q` is where the separator may start, so a zero-length match at the
    // start of the current part is skipped rather than producing an empty part.
    size_t p = 0, q = 0;
    while (q < size) {
        Run run;
        if (!regex_run(re, s->data, size, q, true, &run)) {
            q = advance_at(s->data, size, q, re->unicode);
            continue;
        }
        size_t e = run.end;
        if (e == p) {
            q = advance_at(s->data, size, q, re->unicode);
            continue;
        }
        tandem_array_push(out, tandem_str_new(s->data + p, q - p));
        if ((long)tandem_array_length(out) >= limit) return out;
        for (int gi = 1; gi <= re->ngroups; gi++) {
            if (gi >= MAX_CAPS || run.caps[2 * gi] < 0)
                tandem_array_push(out, V_UNDEF);
            else
                tandem_array_push(out,
                                  tandem_str_new(s->data + run.caps[2 * gi],
                                                 (size_t)(run.caps[2 * gi + 1] -
                                                          run.caps[2 * gi])));
            if ((long)tandem_array_length(out) >= limit) return out;
        }
        p = e;
        q = p;
    }
    tandem_array_push(out, tandem_str_new(s->data + p, size - p));
    return out;
}

static Value regex_to_string(Regex *re) {
    char *out = NULL;
    size_t len = 0, cap = 0;
    tandem_buf_str(&out, &len, &cap, "/");
    tandem_buf_str(&out, &len, &cap, str_view(re->source)->data);
    tandem_buf_str(&out, &len, &cap, "/");
    tandem_buf_str(&out, &len, &cap, str_view(re->flags)->data);
    Value v = tandem_str_new(out ? out : "", len);
    free(out);
    return v;
}

Value tandem_regex_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                          Value a2, Value a3, Value a4, Value a5) {
    (void)argc;
    (void)a2;
    (void)a3;
    (void)a4;
    (void)a5;
    Regex *re = (Regex *)to_ptr(self);
    switch (id) {
        case M_REGEX_TEST: return regex_test(re, a0);
        case M_REGEX_EXEC: return regex_exec(re, a0);
        case M_REGEX_MATCH: return regex_match(re, a0);
        case M_REGEX_MATCH_ALL: return regex_match_all(re, a0);
        case M_REGEX_REPLACE: return regex_replace(re, a0, a1);
        case M_REGEX_SPLIT: return regex_split(re, a0, a1);
        case M_REGEX_TOSTRING: return regex_to_string(re);
        default:
            tandem_panic("Type error: unknown regular expression method", 0, 0);
            return V_UNDEF;
    }
}
