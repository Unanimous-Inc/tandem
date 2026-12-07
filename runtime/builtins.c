// Tandem runtime builtins: output, conversions, string and array methods,
// and the host objects (Math, JSON, Date, Promise).

#define _GNU_SOURCE
#include "tandem.h"
#include "crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/ioctl.h>

// ---- helpers ------------------------------------------------------------

static void write_value(Value v, bool quoted) {
    char *buf = NULL;
    size_t len = 0, cap = 0;
    tandem_format(v, &buf, &len, &cap, quoted);
    if (buf) {
        fwrite(buf, 1, len, stdout);
        free(buf);
    }
}

static double arg_number(Value v, double dflt) {
    if (is_num(v)) return to_double(v);
    return dflt;
}

// JS slice-style clamping: negative counts from the end.
static long clamp_index(double d, long len) {
    if (d != d) return 0;
    long i = (long)d;
    if (i < 0) i += len;
    if (i < 0) i = 0;
    if (i > len) i = len;
    return i;
}

static Value substr(Str *s, long start, long end) {
    if (end < start) end = start;
    return tandem_str_new(s->data + start, (size_t)(end - start));
}

// ---- code-point helpers for the string methods ---------------------------
// Strings are UTF-8; positions in the string methods count code points.

static double cp_length(Str *s) {
    double n = 0;
    for (size_t i = 0; i < s->len; n++) tandem_utf8_next(s->data, s->len, &i);
    return n;
}

static size_t byte_of_cp(Str *s, double index) {
    if (index <= 0) return 0;
    size_t want = (size_t)index, n = 0, i = 0;
    while (i < s->len && n < want) {
        tandem_utf8_next(s->data, s->len, &i);
        n++;
    }
    return i;
}

static double cp_of_byte(Str *s, size_t at) {
    double n = 0;
    for (size_t i = 0; i < at && i < s->len; n++)
        tandem_utf8_next(s->data, s->len, &i);
    return n;
}

static bool is_regional_indicator(uint32_t cp) { return cp >= 0x1F1E6 && cp <= 0x1F1FF; }

// Marks that attach to the preceding character: combining marks, variation
// selectors, emoji modifiers and the like. A simplified extender set, enough
// for the extended grapheme clusters graphemes() promises.
static bool is_grapheme_extend(uint32_t cp) {
    return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x0483 && cp <= 0x0489) ||
           (cp >= 0x0591 && cp <= 0x05BD) || cp == 0x05BF ||
           (cp >= 0x0610 && cp <= 0x061A) || (cp >= 0x064B && cp <= 0x065F) ||
           (cp >= 0x06D6 && cp <= 0x06DC) || (cp >= 0x06DF && cp <= 0x06E4) ||
           (cp >= 0x0900 && cp <= 0x0903) || (cp >= 0x093A && cp <= 0x094F) ||
           (cp >= 0x0E31 && cp <= 0x0E3A) || (cp >= 0x0E47 && cp <= 0x0E4E) ||
           (cp >= 0x1AB0 && cp <= 0x1AFF) || (cp >= 0x1DC0 && cp <= 0x1DFF) ||
           (cp >= 0x20D0 && cp <= 0x20FF) || (cp >= 0xFE00 && cp <= 0xFE0F) ||
           (cp >= 0xFE20 && cp <= 0xFE2F) || (cp >= 0x1F3FB && cp <= 0x1F3FF) ||
           (cp >= 0xE0100 && cp <= 0xE01EF);
}

// Calls a callback, skipping the general dispatch when it is an ordinary
// Tandem function. The higher-order array methods call back once per element,
// so this is the difference between three tag checks and a direct call.
static inline Value call3(Value fn, Value a, Value b, Value c) {
    if (is_ptr(fn)) {
        Fn *f = (Fn *)to_ptr(fn);
        if (f->h.tag == T_FN && f->flags == 0)
            return ((TandemFn)f->code)(fn, 3, a, b, c, V_UNDEF, V_UNDEF, V_UNDEF);
    }
    Value argv[3] = {a, b, c};
    return tandem_call(fn, 3, argv, 0, 0);
}

static Value call2(Value fn, Value a, Value b) {
    if (is_ptr(fn)) {
        Fn *f = (Fn *)to_ptr(fn);
        if (f->h.tag == T_FN && f->flags == 0)
            return ((TandemFn)f->code)(fn, 2, a, b, V_UNDEF, V_UNDEF, V_UNDEF,
                                      V_UNDEF);
    }
    Value argv[2] = {a, b};
    return tandem_call(fn, 2, argv, 0, 0);
}

// ---- core builtins ------------------------------------------------------

Value tandem_b_print(Value self, int argc, Value a0, Value a1, Value a2,
                     Value a3, Value a4, Value a5) {
    Value a[6] = {a0, a1, a2, a3, a4, a5};
    for (int i = 0; i < argc && i < 6; i++) {
        if (i) fputc(' ', stdout);
        write_value(a[i], false);
    }
    return V_UNDEF;
}

Value tandem_b_println(Value self, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5) {
    tandem_b_print(self, argc, a0, a1, a2, a3, a4, a5);
    fputc('\n', stdout);
    return V_UNDEF;
}

Value tandem_b_delay(Value self, int argc, Value a0, Value a1, Value a2,
                     Value a3, Value a4, Value a5) {
    double ms = is_num(a0) ? to_double(a0) : 0;
    return tandem_promise_delay(ms);
}

Value tandem_b_assert(Value self, int argc, Value a0, Value a1, Value a2,
                      Value a3, Value a4, Value a5) {
    if (!tandem_truthy(a0)) {
        if (argc >= 2 && a1 != V_UNDEF) {
            Value msg = tandem_str_from_value(a1);
            char buf[512];
            snprintf(buf, sizeof buf, "Assertion failed: %s", as_str(msg)->data);
            tandem_panic(buf, 0, 0);
        }
        tandem_panic("Assertion failed", 0, 0);
    }
    return V_TRUE;
}

Value tandem_b_number(Value self, int argc, Value a0, Value a1, Value a2,
                      Value a3, Value a4, Value a5) {
    if (is_num(a0)) return a0;
    if (a0 == V_TRUE) return from_double(1);
    if (a0 == V_FALSE || a0 == V_NULL) return from_double(0);
    if (a0 == V_UNDEF) return from_double(NAN);
    if (is_ptr(a0)) {
        Obj *o = (Obj *)to_ptr(a0);
        if (o->tag == T_STR) {
            Str *s = (Str *)o;
            char *buf = (char *)malloc((size_t)s->len + 1);
            memcpy(buf, s->data, s->len);
            buf[s->len] = 0;
            char *end = NULL;
            double d = strtod(buf, &end);
            while (end && isspace((unsigned char)*end)) end++;
            bool ok = end && end != buf && *end == 0;
            free(buf);
            return from_double(ok ? d : NAN);
        }
        if (o->tag == T_ARR) {
            Arr *arr = (Arr *)o;
            if (arr->len == 0) return from_double(0);
            if (arr->len == 1) return tandem_b_number(self, 1, arr->data[0],
                                                      V_UNDEF, V_UNDEF, V_UNDEF,
                                                      V_UNDEF, V_UNDEF);
        }
    }
    return from_double(NAN);
}

Value tandem_b_string(Value self, int argc, Value a0, Value a1, Value a2,
                      Value a3, Value a4, Value a5) {
    return tandem_str_from_value(a0);
}

Value tandem_b_boolean(Value self, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5) {
    return tandem_truthy(a0) ? V_TRUE : V_FALSE;
}

Value tandem_terminal_size(void) {
    struct winsize ws;
    int cols = 80, rows = 24;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 &&
        ws.ws_row > 0) {
        cols = ws.ws_col;
        rows = ws.ws_row;
    }
    Value out = tandem_array_new(2);
    tandem_array_push(out, from_double((double)cols));
    tandem_array_push(out, from_double((double)rows));
    return out;
}

Value tandem_terminal_prop(const char *name, int line, int col) {
    if (strcmp(name, "size") == 0) return tandem_terminal_size();
    struct winsize ws;
    int cols = 80, rows = 24;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 &&
        ws.ws_row > 0) {
        cols = ws.ws_col;
        rows = ws.ws_row;
    }
    if (strcmp(name, "columns") == 0) return from_double((double)cols);
    if (strcmp(name, "rows") == 0) return from_double((double)rows);
    if (strcmp(name, "isTTY") == 0) return isatty(STDOUT_FILENO) ? V_TRUE : V_FALSE;
    char buf[128];
    snprintf(buf, sizeof buf, "Type error: terminal has no property '%s'", name);
    tandem_panic(buf, line, col);
    return V_UNDEF;
}

// ---- string methods -----------------------------------------------------

// Simple one-code-point case mapping for the scripts a small runtime can
// cover honestly: ASCII, Latin-1, Latin Extended-A, Greek and Cyrillic.
// Characters whose case mapping is not one-to-one (like ß) are left alone.
static uint32_t cp_to_upper(uint32_t cp) {
    if (cp >= 'a' && cp <= 'z') return cp - 32;
    if (cp >= 0xE0 && cp <= 0xFE && cp != 0xF7) return cp - 32;
    if (cp == 0xFF) return 0x178;
    if (cp >= 0x100 && cp <= 0x17F) {
        if (cp == 0x131) return 'I';
        if (cp == 0x17F) return 'S';
        if (cp == 0x149) return 0x2BC;
        if (cp == 0x153) return 0x152;
        if (cp == 0x163) return 0x162;
        if ((cp & 1) && cp != 0x138) return cp - 1;
    }
    if (cp >= 0x3B1 && cp <= 0x3C9) {
        if (cp == 0x3C2) return 0x3A3; // final sigma
        return cp - 32;
    }
    if (cp >= 0x430 && cp <= 0x44F) return cp - 32;
    if (cp >= 0x450 && cp <= 0x45F) return cp - 80;
    return cp;
}

static uint32_t cp_to_lower(uint32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) return cp + 32;
    if (cp == 0x178) return 0xFF;
    if (cp >= 0x100 && cp <= 0x17F) {
        if (cp == 0x130) return 'i';
        if (cp == 0x152) return 0x153;
        if (cp == 0x162) return 0x163;
        if (!(cp & 1)) return cp + 1;
    }
    if (cp >= 0x391 && cp <= 0x3A9 && cp != 0x3A2) return cp + 32;
    if (cp >= 0x410 && cp <= 0x42F) return cp + 32;
    if (cp >= 0x400 && cp <= 0x40F) return cp + 80;
    return cp;
}

Value tandem_str_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                        Value a2, Value a3, Value a4, Value a5) {
    Str *s = as_str(self);
    long len = (long)s->len;
    Value a[6] = {a0, a1, a2, a3, a4, a5};

    switch (id) {
        case M_STR_UPPER:
        case M_STR_LOWER: {
            // Each code point maps to at most 4 bytes; the input is already
            // that wide, so the output never exceeds twice the input.
            char *buf = (char *)tandem_alloc((size_t)len * 2 + 1);
            size_t at = 0, i = 0;
            while (i < s->len) {
                uint32_t cp = tandem_utf8_next(s->data, s->len, &i);
                cp = id == M_STR_UPPER ? cp_to_upper(cp) : cp_to_lower(cp);
                at += tandem_utf8_encode(cp, buf + at);
            }
            return tandem_str_new(buf, at);
        }
        case M_STR_TRIM: {
            long start = 0, end = len;
            while (start < end && isspace((unsigned char)s->data[start])) start++;
            while (end > start && isspace((unsigned char)s->data[end - 1])) end--;
            return substr(s, start, end);
        }
        case M_STR_SLICE: {
            long cplen = (long)cp_length(s);
            long start = clamp_index(arg_number(a0, 0), cplen);
            long end =
                argc >= 2 ? clamp_index(arg_number(a1, (double)cplen), cplen) : cplen;
            return substr(s, (long)byte_of_cp(s, (double)start),
                          (long)byte_of_cp(s, (double)end));
        }
        case M_STR_SUBSTR: {
            long cplen = (long)cp_length(s);
            long start = clamp_index(arg_number(a0, 0), cplen);
            long count = argc >= 2 ? (long)arg_number(a1, (double)(cplen - start))
                                   : cplen - start;
            if (count < 0) count = 0;
            long end = start + count;
            if (end > cplen) end = cplen;
            return substr(s, (long)byte_of_cp(s, (double)start),
                          (long)byte_of_cp(s, (double)end));
        }
        case M_STR_INCLUDES:
        case M_STR_STARTS:
        case M_STR_ENDS: {
            Value needle = tandem_str_from_value(a0);
            Str *n = as_str(needle);
            if (n->len == 0) return V_TRUE;
            if (n->len > s->len) return V_FALSE;
            long limit = (long)s->len - (long)n->len;
            if (id == M_STR_STARTS)
                return memcmp(s->data, n->data, n->len) == 0 ? V_TRUE : V_FALSE;
            if (id == M_STR_ENDS)
                return memcmp(s->data + limit, n->data, n->len) == 0 ? V_TRUE
                                                                     : V_FALSE;
            for (long i = 0; i <= limit; i++) {
                if (memcmp(s->data + i, n->data, n->len) == 0) return V_TRUE;
            }
            return V_FALSE;
        }
        case M_STR_INDEXOF: {
            Value needle = tandem_str_from_value(a0);
            Str *n = as_str(needle);
            if (n->len > s->len) return from_double(-1);
            long limit = (long)s->len - (long)n->len;
            for (long i = 0; i <= limit; i++) {
                if (memcmp(s->data + i, n->data, n->len) == 0)
                    return from_double(cp_of_byte(s, (size_t)i));
            }
            return from_double(-1);
        }
        case M_STR_SPLIT: {
            Value out = tandem_array_new(8);
            if (argc < 1 || a0 == V_UNDEF) {
                tandem_array_push(out, self);
                return out;
            }
            Value sep = tandem_str_from_value(a0);
            Str *n = as_str(sep);
            if (n->len == 0) {
                size_t i = 0;
                while (i < s->len) {
                    size_t start = i;
                    tandem_utf8_next(s->data, s->len, &i);
                    tandem_array_push(out, tandem_str_new(s->data + start, i - start));
                }
                return out;
            }
            long start = 0;
            for (long i = 0; i + (long)n->len <= len;) {
                if (memcmp(s->data + i, n->data, n->len) == 0) {
                    tandem_array_push(out, substr(s, start, i));
                    i += (long)n->len;
                    start = i;
                } else {
                    i++;
                }
            }
            tandem_array_push(out, substr(s, start, len));
            return out;
        }
        case M_STR_CHARAT: {
            double i = arg_number(a0, 0);
            if (i < 0 || i >= cp_length(s)) return tandem_str_new("", 0);
            return tandem_str_char(self, i);
        }
        case M_STR_CHARCODE: {
            double i = arg_number(a0, 0);
            return from_double(tandem_str_cp_at(self, i));
        }
        case M_STR_REPLACE: {
            Value from = tandem_str_from_value(a0);
            Value to = tandem_str_from_value(a1);
            Str *f = as_str(from);
            Str *t = as_str(to);
            if (f->len == 0 || f->len > s->len) return self;
            long limit = (long)s->len - (long)f->len;
            for (long i = 0; i <= limit; i++) {
                if (memcmp(s->data + i, f->data, f->len) == 0) {
                    size_t total = (size_t)i + t->len + (size_t)(len - i - (long)f->len);
                    char *buf = (char *)tandem_alloc(total + 1);
                    memcpy(buf, s->data, (size_t)i);
                    memcpy(buf + i, t->data, t->len);
                    memcpy(buf + i + t->len, s->data + i + f->len,
                           (size_t)(len - i - (long)f->len));
                    return tandem_str_new(buf, total);
                }
            }
            return self;
        }
        case M_STR_REPEAT: {
            double n = arg_number(a0, 0);
            if (n <= 0 || len == 0) return tandem_str_new("", 0);
            if (n * (double)len > 1e9) {
                tandem_panic("Range error: string repeat is too large", 0, 0);
            }
            size_t count = (size_t)n;
            size_t total = count * (size_t)len;
            char *buf = (char *)tandem_alloc(total + 1);
            for (size_t i = 0; i < count; i++)
                memcpy(buf + i * (size_t)len, s->data, (size_t)len);
            return tandem_str_new(buf, total);
        }
        case M_STR_CONCAT: {
            Value out = self;
            for (int i = 0; i < argc && i < 6; i++)
                out = tandem_str_concat(out, a[i]);
            return out;
        }
        case M_STR_AT: {
            double i = arg_number(a0, 0);
            double cplen = cp_length(s);
            if (i < 0) i += cplen;
            if (i < 0 || i >= cplen) return V_UNDEF;
            return tandem_str_char(self, i);
        }
        case M_STR_BYTELENGTH:
            return from_double((double)s->len);
        case M_STR_CODEPOINTS: {
            Value out = tandem_array_new(8);
            size_t i = 0;
            while (i < s->len)
                tandem_array_push(out,
                                  from_double((double)tandem_utf8_next(s->data, s->len, &i)));
            return out;
        }
        case M_STR_CODEPOINTAT:
            return from_double(tandem_str_cp_at(self, arg_number(a0, 0)));
        case M_STR_GRAPHEMES: {
            // Simplified extended grapheme clusters: combining marks,
            // variation selectors, emoji modifiers and ZWJ sequences attach to
            // the base, regional indicators pair up, CR LF is one cluster.
            Value out = tandem_array_new(8);
            size_t i = 0;
            while (i < s->len) {
                size_t start = i;
                size_t j = i;
                uint32_t prev = 0;
                bool first = true;
                int ri_run = 0;
                while (j < s->len) {
                    size_t at = j;
                    uint32_t cp = tandem_utf8_next(s->data, s->len, &j);
                    if (first) {
                        first = false;
                        prev = cp;
                        ri_run = is_regional_indicator(cp) ? 1 : 0;
                        continue;
                    }
                    bool join = false;
                    if (prev == 0x0D && cp == 0x0A) join = true;
                    else if (is_grapheme_extend(cp) || prev == 0x200D) join = true;
                    else if (is_regional_indicator(cp) && is_regional_indicator(prev) &&
                             (ri_run % 2) == 1) {
                        join = true;
                        ri_run++;
                    }
                    if (!join) {
                        j = at;
                        break;
                    }
                    prev = cp;
                }
                tandem_array_push(out, tandem_str_new(s->data + start, j - start));
                i = j;
            }
            return out;
        }
        case M_STR_PADSTART:
        case M_STR_PADEND: {
            long cplen = (long)cp_length(s);
            long target = (long)arg_number(a0, 0);
            if (target <= cplen) return self;
            Value fill_value = (argc >= 2 && a1 != V_UNDEF) ? tandem_str_from_value(a1)
                                                            : tandem_str_new(" ", 1);
            Str *fill = as_str(fill_value);
            if (fill->len == 0) return self;
            long pad = target - cplen;
            char *padbuf = (char *)tandem_alloc((size_t)pad * 4 + 1);
            size_t padlen = 0;
            long made = 0;
            while (made < pad) {
                size_t fi = 0;
                while (fi < fill->len && made < pad) {
                    size_t start = fi;
                    tandem_utf8_next(fill->data, fill->len, &fi);
                    memcpy(padbuf + padlen, fill->data + start, fi - start);
                    padlen += fi - start;
                    made++;
                }
            }
            size_t total = padlen + (size_t)len;
            char *buf = (char *)tandem_alloc(total + 1);
            if (id == M_STR_PADSTART) {
                memcpy(buf, padbuf, padlen);
                memcpy(buf + padlen, s->data, (size_t)len);
            } else {
                memcpy(buf, s->data, (size_t)len);
                memcpy(buf + len, padbuf, padlen);
            }
            return tandem_str_new(buf, total);
        }
        case M_STR_TRIMSTART: {
            long start = 0;
            while (start < len && isspace((unsigned char)s->data[start])) start++;
            return substr(s, start, len);
        }
        case M_STR_TRIMEND: {
            long end = len;
            while (end > 0 && isspace((unsigned char)s->data[end - 1])) end--;
            return substr(s, 0, end);
        }
        case M_STR_LASTINDEXOF: {
            Value needle = tandem_str_from_value(a0);
            Str *n = as_str(needle);
            if (n->len > s->len) return from_double(-1);
            long limit = (long)s->len - (long)n->len;
            for (long i = limit; i >= 0; i--) {
                if (memcmp(s->data + i, n->data, n->len) == 0)
                    return from_double(cp_of_byte(s, (size_t)i));
            }
            return from_double(-1);
        }
        case M_STR_TOSTRING:
            return self;
        case M_STR_REPLACEALL: {
            Value from = tandem_str_from_value(a0);
            Value to = tandem_str_from_value(a1);
            Str *f = as_str(from);
            Str *t = as_str(to);
            if (f->len == 0 || f->len > s->len) return self;
            size_t count = 0;
            for (long i = 0; i + (long)f->len <= len;) {
                if (memcmp(s->data + i, f->data, f->len) == 0) {
                    count++;
                    i += (long)f->len;
                } else {
                    i++;
                }
            }
            if (count == 0) return self;
            size_t total = (size_t)len - count * f->len + count * t->len;
            char *buf = (char *)tandem_alloc(total + 1);
            size_t at = 0;
            for (long i = 0; i < len;) {
                if (i + (long)f->len <= len &&
                    memcmp(s->data + i, f->data, f->len) == 0) {
                    memcpy(buf + at, t->data, t->len);
                    at += t->len;
                    i += (long)f->len;
                } else {
                    buf[at++] = s->data[i++];
                }
            }
            return tandem_str_new(buf, at);
        }
        default:
            tandem_panic("Type error: unknown string method", 0, 0);
            return V_UNDEF;
    }
}

// ---- number and boolean methods -----------------------------------------

Value tandem_num_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                        Value a2, Value a3, Value a4, Value a5) {
    double d = is_num(self) ? to_double(self)
                            : tandem_to_number(self, "a number method", 0, 0);
    char buf[512];
    switch (id) {
        case M_NUM_TOFIXED: {
            double digits = argc >= 1 ? arg_number(a0, 0) : 0;
            if (digits < 0) digits = 0;
            if (digits > 100) digits = 100;
            snprintf(buf, sizeof buf, "%.*f", (int)digits, d);
            return tandem_str_new(buf, strlen(buf));
        }
        case M_NUM_TOSTRING: {
            double radix = argc >= 1 ? arg_number(a0, 10) : 10;
            int base = (int)radix;
            if (base == 10 || base < 2 || base > 36 || d != floor(d) ||
                fabs(d) > 9.2e18) {
                tandem_format_double(d, buf, sizeof buf);
                return tandem_str_new(buf, strlen(buf));
            }
            bool negative = d < 0;
            uint64_t u = (uint64_t)fabs(d);
            char digits[80];
            int n = 0;
            if (u == 0) digits[n++] = '0';
            while (u) {
                int digit = (int)(u % (uint64_t)base);
                digits[n++] = (char)(digit < 10 ? '0' + digit : 'a' + digit - 10);
                u /= (uint64_t)base;
            }
            int at = 0;
            if (negative) buf[at++] = '-';
            while (n) buf[at++] = digits[--n];
            buf[at] = 0;
            return tandem_str_new(buf, (size_t)at);
        }
        case M_NUM_TOPRECISION: {
            double p = argc >= 1 ? arg_number(a0, 6) : 6;
            if (p < 1) p = 1;
            if (p > 100) p = 100;
            snprintf(buf, sizeof buf, "%.*g", (int)p, d);
            return tandem_str_new(buf, strlen(buf));
        }
        case M_NUM_TOEXPONENTIAL: {
            double digits = argc >= 1 ? arg_number(a0, 6) : 6;
            if (digits < 0) digits = 0;
            if (digits > 100) digits = 100;
            snprintf(buf, sizeof buf, "%.*e", (int)digits, d);
            return tandem_str_new(buf, strlen(buf));
        }
        default:
            tandem_panic("Type error: unknown number method", 0, 0);
            return V_UNDEF;
    }
}

Value tandem_bool_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                         Value a2, Value a3, Value a4, Value a5) {
    if (id == M_BOOL_TOSTRING)
        return self == V_TRUE ? tandem_str_new("true", 4) : tandem_str_new("false", 5);
    tandem_panic("Type error: unknown boolean method", 0, 0);
    return V_UNDEF;
}

// ---- array methods ------------------------------------------------------

static void merge_sort(Value *data, Value *tmp, size_t n, Value cmp,
                       bool use_cmp) {
    if (n < 2) return;
    size_t mid = n / 2;
    merge_sort(data, tmp, mid, cmp, use_cmp);
    merge_sort(data + mid, tmp + mid, n - mid, cmp, use_cmp);
    size_t i = 0, j = mid, k = 0;
    while (i < mid && j < n) {
        bool take_left;
        if (use_cmp) {
            Value r = call2(cmp, data[j], data[i]);
            take_left = is_num(r) ? to_double(r) > 0 : false;
        } else {
            take_left = tandem_str_cmp(tandem_str_from_value(data[j]),
                                       tandem_str_from_value(data[i])) > 0;
        }
        tmp[k++] = take_left ? data[i++] : data[j++];
    }
    while (i < mid) tmp[k++] = data[i++];
    while (j < n) tmp[k++] = data[j++];
    memcpy(data, tmp, n * sizeof(Value));
}

Value tandem_arr_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                        Value a2, Value a3, Value a4, Value a5) {
    Arr *arr = as_arr(self);
    long len = (long)arr->len;
    Value a[6] = {a0, a1, a2, a3, a4, a5};

    switch (id) {
        case M_ARR_PUSH: {
            for (int i = 0; i < argc && i < 6; i++) tandem_array_push(self, a[i]);
            return from_double((double)arr->len);
        }
        case M_ARR_UNSHIFT: {
            int n = argc < 6 ? argc : 6;
            if (n > 0) {
                for (long i = len - 1; i >= 0; i--)
                    tandem_array_set(self, (double)(i + n), arr->data[i]);
                for (int i = 0; i < n; i++)
                    tandem_array_set(self, (double)i, a[i]);
            }
            return from_double((double)arr->len);
        }
        case M_ARR_POP: {
            if (len == 0) return V_UNDEF;
            return arr->data[--arr->len];
        }
        case M_ARR_SHIFT: {
            if (len == 0) return V_UNDEF;
            Value first = arr->data[0];
            memmove(arr->data, arr->data + 1, (size_t)(len - 1) * sizeof(Value));
            arr->len--;
            return first;
        }
        case M_ARR_MAP: {
            // The result has exactly `len` elements, so write them straight
            // into the pre-sized buffer instead of pushing one at a time.
            Value out = tandem_array_new((size_t)len);
            Arr *o = as_arr(out);
            for (long i = 0; i < len; i++) {
                o->data[i] = call3(a0, arr->data[i], from_double((double)i), self);
            }
            o->len = (uint32_t)len;
            return out;
        }
        case M_ARR_FILTER: {
            Value out = tandem_array_new((size_t)len);
            Arr *o = as_arr(out);
            uint32_t kept = 0;
            for (long i = 0; i < len; i++) {
                Value item = arr->data[i];
                Value keep = call3(a0, item, from_double((double)i), self);
                if (tandem_truthy(keep)) o->data[kept++] = item;
            }
            o->len = kept;
            return out;
        }
        case M_ARR_FOREACH: {
            for (long i = 0; i < len; i++)
                call3(a0, arr->data[i], from_double((double)i), self);
            return V_UNDEF;
        }
        case M_ARR_REDUCE: {
            Value acc;
            long i = 0;
            if (argc >= 2) {
                acc = a1;
            } else {
                if (len == 0)
                    tandem_panic("Reduce of empty array with no initial value", 0,
                                 0);
                acc = arr->data[0];
                i = 1;
            }
            for (; i < len; i++)
                acc = call3(a0, acc, arr->data[i], self);
            return acc;
        }
        case M_ARR_FIND: {
            for (long i = 0; i < len; i++) {
                Value item = arr->data[i];
                if (tandem_truthy(call3(a0, item, from_double((double)i), self)))
                    return item;
            }
            return V_UNDEF;
        }
        case M_ARR_SOME:
        case M_ARR_EVERY: {
            bool every = id == M_ARR_EVERY;
            for (long i = 0; i < len; i++) {
                Value r = call3(a0, arr->data[i], from_double((double)i), self);
                bool t = tandem_truthy(r);
                if (every && !t) return V_FALSE;
                if (!every && t) return V_TRUE;
            }
            return every ? V_TRUE : V_FALSE;
        }
        case M_ARR_JOIN: {
            const char *sep = ",";
            size_t sep_len = 1;
            Value sep_value = V_UNDEF;
            if (argc >= 1 && a0 != V_UNDEF) {
                sep_value = tandem_str_from_value(a0);
                sep = as_str(sep_value)->data;
                sep_len = as_str(sep_value)->len;
            }
            size_t total = 0;
            for (long i = 0; i < len; i++) {
                Value sv = tandem_str_from_value(arr->data[i]);
                total += as_str(sv)->len + sep_len;
            }
            char *buf = (char *)tandem_alloc(total + 1);
            size_t at = 0;
            for (long i = 0; i < len; i++) {
                if (i) {
                    memcpy(buf + at, sep, sep_len);
                    at += sep_len;
                }
                Value sv = tandem_str_from_value(arr->data[i]);
                Str *str = as_str(sv);
                memcpy(buf + at, str->data, str->len);
                at += str->len;
            }
            buf[at] = 0;
            return tandem_str_new(buf, at);
        }
        case M_ARR_INCLUDES: {
            for (long i = 0; i < len; i++)
                if (tandem_strict_eq(arr->data[i], a0)) return V_TRUE;
            return V_FALSE;
        }
        case M_ARR_INDEXOF: {
            for (long i = 0; i < len; i++)
                if (tandem_strict_eq(arr->data[i], a0)) return from_double((double)i);
            return from_double(-1);
        }
        case M_ARR_SLICE: {
            long start = clamp_index(arg_number(a0, 0), len);
            long end = argc >= 2 ? clamp_index(arg_number(a1, (double)len), len)
                                 : len;
            if (end < start) end = start;
            Value out = tandem_array_new((size_t)(end - start));
            for (long i = start; i < end; i++) tandem_array_push(out, arr->data[i]);
            return out;
        }
        case M_ARR_CONCAT: {
            Value out = tandem_array_new((size_t)len + 8);
            for (long i = 0; i < len; i++) tandem_array_push(out, arr->data[i]);
            for (int i = 0; i < argc && i < 6; i++) {
                if (is_ptr(a[i]) && ((Obj *)to_ptr(a[i]))->tag == T_ARR) {
                    Arr *other = as_arr(a[i]);
                    for (uint32_t k = 0; k < other->len; k++)
                        tandem_array_push(out, other->data[k]);
                } else {
                    tandem_array_push(out, a[i]);
                }
            }
            return out;
        }
        case M_ARR_SORT: {
            if (len < 2) return self;
            Value *tmp = (Value *)tandem_alloc((size_t)len * sizeof(Value));
            bool use_cmp = argc >= 1 && a0 != V_UNDEF;
            merge_sort(arr->data, tmp, (size_t)len, a0, use_cmp);
            return self;
        }
        case M_ARR_REVERSE: {
            for (long i = 0, j = len - 1; i < j; i++, j--) {
                Value t = arr->data[i];
                arr->data[i] = arr->data[j];
                arr->data[j] = t;
            }
            return self;
        }
        case M_ARR_AT: {
            double i = arg_number(a0, 0);
            if (i < 0) i += (double)len;
            if (i < 0 || i >= (double)len) return V_UNDEF;
            return arr->data[(size_t)i];
        }
        case M_ARR_FLAT: {
            Value out = tandem_array_new((size_t)len);
            for (long i = 0; i < len; i++) {
                Value item = arr->data[i];
                if (is_ptr(item) && ((Obj *)to_ptr(item))->tag == T_ARR) {
                    Arr *inner = as_arr(item);
                    for (uint32_t k = 0; k < inner->len; k++)
                        tandem_array_push(out, inner->data[k]);
                } else {
                    tandem_array_push(out, item);
                }
            }
            return out;
        }
        case M_ARR_FILL: {
            for (long i = 0; i < len; i++) arr->data[i] = a0;
            return self;
        }
        default:
            tandem_panic("Type error: unknown array method", 0, 0);
            return V_UNDEF;
    }
}

// ---- host objects -------------------------------------------------------

static Str *str_arg(Value v) { return as_str(tandem_str_from_value(v)); }

static Value hex_string(const uint8_t *digest, size_t len) {
    char *hex = (char *)malloc(len * 2 + 1);
    tandem_hex_encode(digest, len, hex);
    Value out = tandem_str_new(hex, len * 2);
    free(hex);
    return out;
}

static void hash_algo(Value v, TandemHash *out, const char *what) {
    Str *s = str_arg(v);
    if (!tandem_hash_from_name(s->data, out)) {
        char buf[200];
        snprintf(buf, sizeof buf,
                 "Type error: %s expects md5, sha1, sha256 or sha512 but got '%s'",
                 what, s->data);
        tandem_panic(buf, 0, 0);
    }
}

static void json_write(Value v, char **out, size_t *len, size_t *cap,
                       bool *ok);

static void json_buf(char **out, size_t *len, size_t *cap, const char *s,
                     size_t n) {
    if (*len + n + 1 > *cap) {
        size_t want = *cap ? *cap * 2 : 64;
        while (want < *len + n + 1) want *= 2;
        *out = (char *)realloc(*out, want);
        *cap = want;
    }
    memcpy(*out + *len, s, n);
    *len += n;
    (*out)[*len] = 0;
}

static void json_write(Value v, char **out, size_t *len, size_t *cap,
                       bool *ok) {
    if (is_num(v)) {
        double d = to_double(v);
        if (d != d || d == (double)INFINITY || d == -(double)INFINITY) {
            json_buf(out, len, cap, "null", 4);
            return;
        }
        char buf[64];
        tandem_format_double(d, buf, sizeof buf);
        json_buf(out, len, cap, buf, strlen(buf));
        return;
    }
    if (is_imm(v)) {
        switch (imm_code(v)) {
            case 0: json_buf(out, len, cap, "false", 5); return;
            case 1: json_buf(out, len, cap, "true", 4); return;
            case 2: json_buf(out, len, cap, "null", 4); return;
            default: *ok = false; return;
        }
    }
    Obj *o = (Obj *)to_ptr(v);
    if (o->tag == T_STR) {
        Str *s = (Str *)o;
        json_buf(out, len, cap, "\"", 1);
        for (uint32_t i = 0; i < s->len; i++) {
            char c = s->data[i];
            if (c == '"' || c == '\\') {
                json_buf(out, len, cap, "\\", 1);
                json_buf(out, len, cap, &c, 1);
            } else if (c == '\n') {
                json_buf(out, len, cap, "\\n", 2);
            } else if (c == '\t') {
                json_buf(out, len, cap, "\\t", 2);
            } else {
                json_buf(out, len, cap, &c, 1);
            }
        }
        json_buf(out, len, cap, "\"", 1);
        return;
    }
    if (o->tag == T_ARR) {
        Arr *arr = (Arr *)o;
        json_buf(out, len, cap, "[", 1);
        for (uint32_t i = 0; i < arr->len; i++) {
            if (i) json_buf(out, len, cap, ",", 1);
            json_write(arr->data[i], out, len, cap, ok);
            if (!*ok) return;
        }
        json_buf(out, len, cap, "]", 1);
        return;
    }
    if (o->tag == T_OBJMAP) {
        ObjMap *m = (ObjMap *)o;
        json_buf(out, len, cap, "{", 1);
        for (uint32_t i = 0; i < m->len; i++) {
            if (i) json_buf(out, len, cap, ",", 1);
            json_buf(out, len, cap, "\"", 1);
            for (const char *k = m->keys[i]; *k; k++) {
                if (*k == '"' || *k == '\\') json_buf(out, len, cap, "\\", 1);
                json_buf(out, len, cap, k, 1);
            }
            json_buf(out, len, cap, "\":", 2);
            json_write(m->vals[i], out, len, cap, ok);
            if (!*ok) return;
        }
        json_buf(out, len, cap, "}", 1);
        return;
    }
    if (o->tag == T_INST) {
        Inst *inst = (Inst *)o;
        Class *c = as_class(inst->klass);
        json_buf(out, len, cap, "{", 1);
        for (uint32_t i = 0; i < c->nfields; i++) {
            if (i) json_buf(out, len, cap, ",", 1);
            json_buf(out, len, cap, "\"", 1);
            json_buf(out, len, cap, c->fields[i], strlen(c->fields[i]));
            json_buf(out, len, cap, "\":", 2);
            json_write(inst->fields[i], out, len, cap, ok);
            if (!*ok) return;
        }
        json_buf(out, len, cap, "}", 1);
        return;
    }
    *ok = false;
}

typedef struct {
    const char *p;
} JsonParser;

static void json_skip(JsonParser *jp) {
    while (*jp->p == ' ' || *jp->p == '\t' || *jp->p == '\n' || *jp->p == '\r')
        jp->p++;
}

static Value json_value(JsonParser *jp);

static Value json_string(JsonParser *jp) {
    jp->p++; // opening quote
    size_t cap = 32, len = 0;
    char *buf = (char *)malloc(cap);
    while (*jp->p && *jp->p != '"') {
        char c = *jp->p++;
        if (c == '\\') {
            char e = *jp->p++;
            switch (e) {
                case 'n': c = '\n'; break;
                case 't': c = '\t'; break;
                case 'r': c = '\r'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case 'u': {
                    // keep it simple: skip the escape, emit '?'
                    jp->p += 4;
                    c = '?';
                    break;
                }
                default: c = e; break;
            }
        }
        if (len + 2 > cap) {
            cap *= 2;
            buf = (char *)realloc(buf, cap);
        }
        buf[len++] = c;
    }
    if (*jp->p == '"') jp->p++;
    Value out = tandem_str_new(buf, len);
    free(buf);
    return out;
}

static Value json_value(JsonParser *jp) {
    json_skip(jp);
    char c = *jp->p;
    if (c == '"') return json_string(jp);
    if (c == '[') {
        jp->p++;
        Value arr = tandem_array_new(8);
        json_skip(jp);
        if (*jp->p == ']') {
            jp->p++;
            return arr;
        }
        for (;;) {
            tandem_array_push(arr, json_value(jp));
            json_skip(jp);
            if (*jp->p == ',') {
                jp->p++;
                continue;
            }
            if (*jp->p == ']') {
                jp->p++;
                return arr;
            }
            tandem_panic("Syntax error: malformed JSON array", 0, 0);
        }
    }
    if (strncmp(jp->p, "true", 4) == 0) {
        jp->p += 4;
        return V_TRUE;
    }
    if (strncmp(jp->p, "false", 5) == 0) {
        jp->p += 5;
        return V_FALSE;
    }
    if (strncmp(jp->p, "null", 4) == 0) {
        jp->p += 4;
        return V_NULL;
    }
    if (c == '{') {
        jp->p++;
        Value obj = tandem_objmap_new();
        json_skip(jp);
        if (*jp->p == '}') {
            jp->p++;
            return obj;
        }
        for (;;) {
            json_skip(jp);
            if (*jp->p != '"')
                tandem_panic("Syntax error: malformed JSON object", 0, 0);
            Value key = json_string(jp);
            json_skip(jp);
            if (*jp->p != ':')
                tandem_panic("Syntax error: malformed JSON object", 0, 0);
            jp->p++;
            Value v = json_value(jp);
            tandem_objmap_set(obj, as_str(key)->data, v);
            json_skip(jp);
            if (*jp->p == ',') {
                jp->p++;
                continue;
            }
            if (*jp->p == '}') {
                jp->p++;
                return obj;
            }
            tandem_panic("Syntax error: malformed JSON object", 0, 0);
        }
    }
    char *end = NULL;
    double d = strtod(jp->p, &end);
    if (end == jp->p) {
        tandem_panic("Syntax error: malformed JSON", 0, 0);
    }
    jp->p = end;
    return from_double(d);
}

Value tandem_host_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                         Value a2, Value a3, Value a4, Value a5) {
    Value a[6] = {a0, a1, a2, a3, a4, a5};

    switch (id) {
        // Math
        case M_MATH_FLOOR: return from_double(floor(tandem_to_number(a0, "Math.floor", 0, 0)));
        case M_MATH_CEIL: return from_double(ceil(tandem_to_number(a0, "Math.ceil", 0, 0)));
        case M_MATH_ROUND: {
            double d = tandem_to_number(a0, "Math.round", 0, 0);
            return from_double(floor(d + 0.5));
        }
        case M_MATH_TRUNC: return from_double(trunc(tandem_to_number(a0, "Math.trunc", 0, 0)));
        case M_MATH_ABS: return from_double(fabs(tandem_to_number(a0, "Math.abs", 0, 0)));
        case M_MATH_SQRT: return from_double(sqrt(tandem_to_number(a0, "Math.sqrt", 0, 0)));
        case M_MATH_SIGN: {
            double d = tandem_to_number(a0, "Math.sign", 0, 0);
            return from_double(d > 0 ? 1.0 : (d < 0 ? -1.0 : d));
        }
        case M_MATH_LOG: return from_double(log(tandem_to_number(a0, "Math.log", 0, 0)));
        case M_MATH_EXP: return from_double(exp(tandem_to_number(a0, "Math.exp", 0, 0)));
        case M_MATH_SIN: return from_double(sin(tandem_to_number(a0, "Math.sin", 0, 0)));
        case M_MATH_COS: return from_double(cos(tandem_to_number(a0, "Math.cos", 0, 0)));
        case M_MATH_TAN: return from_double(tan(tandem_to_number(a0, "Math.tan", 0, 0)));
        case M_MATH_POW:
            return from_double(pow(tandem_to_number(a0, "Math.pow", 0, 0),
                                   tandem_to_number(a1, "Math.pow", 0, 0)));
        case M_MATH_MAX:
        case M_MATH_MIN: {
            bool is_max = id == M_MATH_MAX;
            double best = is_max ? -(double)INFINITY : (double)INFINITY;
            bool any = false;
            for (int i = 0; i < argc && i < 6; i++) {
                double d = tandem_to_number(a[i], is_max ? "Math.max" : "Math.min",
                                            0, 0);
                if (d != d) return from_double(NAN);
                if (!any || (is_max ? d > best : d < best)) best = d;
                any = true;
            }
            return from_double(any ? best : NAN);
        }
        case M_MATH_RANDOM:
            return from_double((double)rand() / ((double)RAND_MAX + 1.0));

        // JSON
        case M_JSON_STRINGIFY: {
            char *buf = NULL;
            size_t len = 0, cap = 0;
            bool ok = true;
            json_write(a0, &buf, &len, &cap, &ok);
            if (!ok) {
                free(buf);
                return V_UNDEF;
            }
            Value out = tandem_str_new(buf ? buf : "", len);
            free(buf);
            return out;
        }
        case M_JSON_PARSE: {
            Value src = tandem_str_from_value(a0);
            JsonParser jp = {as_str(src)->data};
            Value out = json_value(&jp);
            json_skip(&jp);
            return out;
        }

        // Date
        case M_DATE_NOW: {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            return from_double((double)ts.tv_sec * 1000.0 +
                               (double)ts.tv_nsec / 1e6);
        }

        // Promise
        case M_PROMISE_ALL:
            return tandem_promise_all(a0);
        case M_PROMISE_RESOLVE:
            return tandem_promise_resolved(a0);
        case M_PROMISE_REJECT:
            return tandem_promise_rejected(a0);

        // base64
        case M_BASE64_ENCODE:
        case M_BASE64_ENCODE_URL: {
            Str *s = str_arg(a0);
            char *out = (char *)malloc(4 * ((s->len + 2) / 3) + 1);
            long n = tandem_base64_encode((const uint8_t *)s->data, s->len, out,
                                          id == M_BASE64_ENCODE_URL);
            Value r = n < 0 ? V_UNDEF : tandem_str_new(out, (size_t)n);
            free(out);
            return r;
        }
        case M_BASE64_DECODE:
        case M_BASE64_DECODE_URL: {
            Str *s = str_arg(a0);
            uint8_t *out = (uint8_t *)malloc(3 * ((s->len + 3) / 4) + 1);
            long n = tandem_base64_decode(s->data, s->len, out,
                                          id == M_BASE64_DECODE_URL);
            if (n < 0) {
                free(out);
                tandem_panic("Type error: base64.decode got invalid input", 0, 0);
            }
            Value r = tandem_str_new((char *)out, (size_t)n);
            free(out);
            return r;
        }

        // crypto: hashes
        case M_CRYPTO_MD5: {
            Str *s = str_arg(a0);
            uint8_t digest[16];
            tandem_md5((const uint8_t *)s->data, s->len, digest);
            return hex_string(digest, 16);
        }
        case M_CRYPTO_SHA1: {
            Str *s = str_arg(a0);
            uint8_t digest[20];
            tandem_sha1((const uint8_t *)s->data, s->len, digest);
            return hex_string(digest, 20);
        }
        case M_CRYPTO_SHA256: {
            Str *s = str_arg(a0);
            uint8_t digest[32];
            tandem_sha256((const uint8_t *)s->data, s->len, digest);
            return hex_string(digest, 32);
        }
        case M_CRYPTO_SHA512: {
            Str *s = str_arg(a0);
            uint8_t digest[64];
            tandem_sha512((const uint8_t *)s->data, s->len, digest);
            return hex_string(digest, 64);
        }
        case M_CRYPTO_HASH: {
            TandemHash algo;
            hash_algo(a0, &algo, "crypto.hash");
            Str *s = str_arg(a1);
            uint8_t digest[64];
            size_t n = tandem_hash_size(algo);
            tandem_hash(algo, (const uint8_t *)s->data, s->len, digest);
            return hex_string(digest, n);
        }
        case M_CRYPTO_HMAC: {
            TandemHash algo;
            hash_algo(a0, &algo, "crypto.hmac");
            Str *key = str_arg(a1);
            Str *msg = str_arg(a2);
            uint8_t digest[64];
            size_t n = 0;
            tandem_hmac(algo, (const uint8_t *)key->data, key->len,
                        (const uint8_t *)msg->data, msg->len, digest, &n);
            return hex_string(digest, n);
        }
        case M_CRYPTO_PBKDF2: {
            TandemHash algo;
            hash_algo(a0, &algo, "crypto.pbkdf2");
            Str *pw = str_arg(a1);
            Str *salt = str_arg(a2);
            double iterations = tandem_to_number(a3, "crypto.pbkdf2 iterations", 0, 0);
            double key_len = tandem_to_number(a4, "crypto.pbkdf2 keyLength", 0, 0);
            if (iterations < 1) iterations = 1;
            if (iterations > 1e9) iterations = 1e9;
            if (key_len < 0) key_len = 0;
            if (key_len > 1024) key_len = 1024;
            size_t n = (size_t)key_len;
            uint8_t *out = (uint8_t *)malloc(n ? n : 1);
            tandem_pbkdf2(algo, (const uint8_t *)pw->data, pw->len,
                          (const uint8_t *)salt->data, salt->len,
                          (uint32_t)iterations, out, n);
            Value r = hex_string(out, n);
            free(out);
            return r;
        }

        // crypto: randomness
        case M_CRYPTO_RANDOM_BYTES:
        case M_CRYPTO_RANDOM_HEX: {
            double want = tandem_to_number(a0, "crypto.randomBytes", 0, 0);
            if (want < 0) want = 0;
            if (want > 1e6) want = 1e6;
            size_t n = (size_t)want;
            uint8_t *buf = (uint8_t *)malloc(n ? n : 1);
            if (!tandem_random_bytes(buf, n)) {
                free(buf);
                tandem_panic("crypto: no secure random source is available", 0, 0);
            }
            Value r;
            if (id == M_CRYPTO_RANDOM_HEX) {
                r = hex_string(buf, n);
            } else {
                r = tandem_array_new(n);
                for (size_t i = 0; i < n; i++)
                    tandem_array_push(r, from_double((double)buf[i]));
            }
            free(buf);
            return r;
        }
        case M_CRYPTO_RANDOM_INT: {
            double lo = tandem_to_number(a0, "crypto.randomInt", 0, 0);
            double hi = tandem_to_number(a1, "crypto.randomInt", 0, 0);
            if (lo != floor(lo) || hi != floor(hi) || lo < 0 || hi > 9e15)
                tandem_panic("Type error: crypto.randomInt expects integers from 0 to 2^53",
                             0, 0);
            uint64_t r = tandem_random_below((uint64_t)lo, (uint64_t)hi);
            return from_double((double)r);
        }
        case M_CRYPTO_UUID: {
            char buf[37];
            if (!tandem_uuid_v4(buf))
                tandem_panic("crypto: no secure random source is available", 0, 0);
            return tandem_str_new(buf, 36);
        }

        // crypto: AES-256-GCM, ciphertext and tag as one base64 string
        case M_CRYPTO_AES_ENCRYPT: {
            Str *key = str_arg(a0);
            Str *iv = str_arg(a1);
            Str *pt = str_arg(a2);
            Str *aad = (argc >= 4 && a3 != V_UNDEF) ? str_arg(a3) : NULL;
            if (key->len != 32)
                tandem_panic("Type error: crypto.aesEncrypt expects a 32-byte key", 0, 0);
            if (iv->len == 0)
                tandem_panic("Type error: crypto.aesEncrypt expects a non-empty iv", 0, 0);
            size_t n = (size_t)pt->len + 16;
            uint8_t *joined = (uint8_t *)malloc(n ? n : 1);
            uint8_t tag[16];
            bool ok = tandem_aes256_gcm_encrypt(
                (const uint8_t *)key->data, (const uint8_t *)iv->data, iv->len,
                aad ? (const uint8_t *)aad->data : NULL, aad ? aad->len : 0,
                (const uint8_t *)pt->data, pt->len, joined, tag);
            if (!ok) {
                free(joined);
                tandem_panic("crypto.aesEncrypt failed", 0, 0);
            }
            memcpy(joined + pt->len, tag, 16);
            char *b64 = (char *)malloc(4 * ((n + 2) / 3) + 1);
            long len = tandem_base64_encode(joined, n, b64, false);
            Value r = len < 0 ? V_UNDEF : tandem_str_new(b64, (size_t)len);
            free(joined);
            free(b64);
            return r;
        }
        case M_CRYPTO_AES_DECRYPT: {
            Str *key = str_arg(a0);
            Str *iv = str_arg(a1);
            Str *data = str_arg(a2);
            Str *aad = (argc >= 4 && a3 != V_UNDEF) ? str_arg(a3) : NULL;
            if (key->len != 32)
                tandem_panic("Type error: crypto.aesDecrypt expects a 32-byte key", 0, 0);
            if (iv->len == 0)
                tandem_panic("Type error: crypto.aesDecrypt expects a non-empty iv", 0, 0);
            uint8_t *raw = (uint8_t *)malloc(3 * ((data->len + 3) / 4) + 1);
            long n = tandem_base64_decode(data->data, data->len, raw, false);
            if (n < 16) {
                free(raw);
                tandem_panic("Type error: crypto.aesDecrypt got malformed ciphertext", 0, 0);
            }
            size_t ct_len = (size_t)n - 16;
            uint8_t *pt = (uint8_t *)malloc(ct_len + 1);
            bool ok = tandem_aes256_gcm_decrypt(
                (const uint8_t *)key->data, (const uint8_t *)iv->data, iv->len,
                aad ? (const uint8_t *)aad->data : NULL, aad ? aad->len : 0, raw, ct_len,
                raw + ct_len, pt);
            if (!ok) {
                free(raw);
                free(pt);
                tandem_panic("crypto.aesDecrypt: authentication failed", 0, 0);
            }
            Value r = tandem_str_new((char *)pt, ct_len);
            free(raw);
            free(pt);
            return r;
        }
        case M_CRYPTO_EQUAL: {
            Str *x = str_arg(a0);
            Str *y = str_arg(a1);
            if (x->len != y->len) return V_FALSE;
            unsigned char diff = 0;
            for (uint32_t i = 0; i < x->len; i++)
                diff |= (unsigned char)(x->data[i] ^ y->data[i]);
            return diff == 0 ? V_TRUE : V_FALSE;
        }

        // manual memory
        case M_MEM_ALLOC:
            return tandem_manual_alloc(
                tandem_to_number(a0, "memory.alloc", 0, 0), 0, 0);
        case M_MEM_FREE:
            tandem_manual_free(a0, 0, 0);
            return V_UNDEF;
        case M_MEM_READ:
            return from_double(tandem_manual_read(
                a0, tandem_to_number(a1, "memory.read", 0, 0), 0, 0));
        case M_MEM_WRITE:
            tandem_manual_write(a0, tandem_to_number(a1, "memory.write", 0, 0),
                                tandem_to_number(a2, "memory.write", 0, 0), 0, 0);
            return V_UNDEF;
        case M_MEM_READ_STRING:
            return tandem_manual_read_string(
                a0, tandem_to_number(a1, "memory.readString", 0, 0),
                tandem_to_number(a2, "memory.readString", 0, 0), 0, 0);
        case M_MEM_WRITE_STRING:
            tandem_manual_write_string(
                a0, tandem_to_number(a1, "memory.writeString", 0, 0), a2, 0, 0);
            return V_UNDEF;
        case M_MEM_SIZE:
            return from_double(tandem_manual_size(a0, 0, 0));

        default:
            tandem_panic("Type error: unknown host method", 0, 0);
            return V_UNDEF;
    }
}
