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
#include <errno.h>
#if !defined(__wasm__)
#include <sys/ioctl.h>
#endif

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

// split's limit is ToUint32 of its argument: a negative count wraps to the
// full 32-bit range rather than to zero, and a fraction truncates.
static uint64_t split_limit_arg(Value v) {
    double d = tandem_to_number(v, "split limit", 0, 0);
    if (!isfinite(d) || d == 0) return 0;
    double m = fmod(trunc(d), 4294967296.0);
    if (m < 0) m += 4294967296.0;
    return (uint64_t)m;
}

// Where indexOf/includes start: ToIntegerOrInfinity, then a negative count
// comes from the end, then clamp to [0, len].
static long array_search_start(Value v, long len) {
    double d = arg_number(v, 0);
    if (d != d) return 0;
    if (d <= -(double)len) return 0;
    if (d >= (double)len) return len;
    long i = (long)d;
    return i < 0 ? i + len : i;
}

// SameValueZero: like ===, except that NaN matches NaN. includes uses it;
// indexOf keeps strict equality, so a NaN is never found there.
static bool same_value_zero(Value a, Value b) {
    if (is_num(a) && is_num(b)) {
        double x = to_double(a), y = to_double(b);
        if (x != x && y != y) return true;
    }
    return tandem_strict_eq(a, b);
}

// JS substring-style clamping: a negative or NaN index means zero.
static long clamp_end_index(double d, long len) {
    if (d != d) return 0;
    if (d < 0) return 0;
    if (d > (double)len) return len;
    return (long)d;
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

// ---- replacement-pattern expansion ---------------------------------------
// A string replacement expands four patterns of its own: $$ is a literal $,
// $& is the match, $` is the text before it and $' the text after it. There
// are no capture groups behind a string search, so $1 and friends stay
// literal, which is also what JavaScript does when the pattern has no groups.
// The expansion is sized and then written by the same walk, so the two cannot
// disagree about what counts as a pattern.
static size_t subs_len(const Str *t, size_t before, size_t after, size_t mlen) {
    size_t n = 0;
    for (size_t i = 0; i < t->len; i++) {
        if (t->data[i] == '$' && i + 1 < t->len) {
            switch (t->data[i + 1]) {
                case '$': n += 1; i++; continue;
                case '&': n += mlen; i++; continue;
                case '`': n += before; i++; continue;
                case '\'': n += after; i++; continue;
                default: break;
            }
        }
        n++;
    }
    return n;
}

static size_t subs_write(char *out, const Str *t, const char *prefix,
                         size_t before, const char *match, size_t mlen,
                         size_t after) {
    size_t w = 0;
    for (size_t i = 0; i < t->len; i++) {
        if (t->data[i] == '$' && i + 1 < t->len) {
            switch (t->data[i + 1]) {
                case '$':
                    out[w++] = '$';
                    i++;
                    continue;
                case '&':
                    memcpy(out + w, match, mlen);
                    w += mlen;
                    i++;
                    continue;
                case '`':
                    memcpy(out + w, prefix, before);
                    w += before;
                    i++;
                    continue;
                case '\'':
                    memcpy(out + w, match + mlen, after);
                    w += after;
                    i++;
                    continue;
                default:
                    break;
            }
        }
        out[w++] = t->data[i];
    }
    return w;
}

// ---- trimming ------------------------------------------------------------
// JavaScript trims its WhiteSpace and LineTerminator code points. C's isspace()
// covers the ASCII half only, which left U+00A0 and the Unicode space
// separators in place, so a string that looks empty still was not.
static bool trim_space(uint32_t cp) {
    switch (cp) {
        case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x20:
        case 0xA0: case 0x1680: case 0x2028: case 0x2029: case 0x202F:
        case 0x205F: case 0x3000: case 0xFEFF:
            return true;
        default:
            return cp >= 0x2000 && cp <= 0x200A;
    }
}

static long trim_start(Str *s) {
    size_t i = 0;
    while (i < s->len) {
        size_t next = i;
        uint32_t cp = tandem_utf8_next(s->data, s->len, &next);
        if (!trim_space(cp)) break;
        i = next;
    }
    return (long)i;
}

// The end of the text from `from`, with trailing spaces removed: the end of the
// last non-space code point, so a multi-byte space is cut at its own start.
static long trim_end(Str *s, long from) {
    size_t i = (size_t)from, end = (size_t)from;
    while (i < s->len) {
        size_t next = i;
        uint32_t cp = tandem_utf8_next(s->data, s->len, &next);
        if (!trim_space(cp)) end = next;
        i = next;
    }
    return (long)end;
}

// ---- code-point helpers for the string methods ---------------------------
// Strings are UTF-8; positions in the string methods count code points. These
// delegate to the runtime's two lookups so that a method and a subscript agree
// on the answer and share its ASCII shortcut and its forward-seek cache: the
// walk here used to start at byte zero on every call, which made a slice per
// character of a string quadratic.

static double cp_length(Str *s) { return tandem_str_cp_len(s); }

static size_t byte_of_cp(Str *s, double index) {
    return tandem_str_byte_index(s, index);
}

static double cp_of_byte(Str *s, size_t at) { return tandem_str_cp_index(s, at); }

// Whether a value is something a builtin may call as a callback: a function, or
// one of its bound and partially applied forms. The replacement argument of
// `replace` is either this or a string, and the two are told apart by tag, so
// the same four tags answer here as in the regexp replacer.
static bool is_callable(Value v) {
    if (!is_ptr(v)) return false;
    uint32_t tag = ((Obj *)to_ptr(v))->tag;
    return tag == T_FN || tag == T_BOUND || tag == T_MBOUND || tag == T_PARTIAL;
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

// print and println take any number of arguments. The compiler has a fast path
// that passes six slots for a call written with six or fewer, and routes a
// longer call through the argv convention -- so both forms land here, and both
// have to print every argument. The slot form used to stop at six while `argc`
// said seven, which dropped the rest without a word.
static Value print_args(int argc, const Value *argv, bool newline) {
    for (int i = 0; i < argc; i++) {
        if (i) fputc(' ', stdout);
        write_value(argv[i], false);
    }
    if (newline) fputc('\n', stdout);
    return V_UNDEF;
}

Value tandem_b_print(Value self, int argc, Value a0, Value a1, Value a2,
                     Value a3, Value a4, Value a5) {
    Value a[6] = {a0, a1, a2, a3, a4, a5};
    return print_args(argc < 6 ? argc : 6, a, false);
}

Value tandem_b_println(Value self, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5) {
    Value a[6] = {a0, a1, a2, a3, a4, a5};
    return print_args(argc < 6 ? argc : 6, a, true);
}

Value tandem_b_print_mem(Value self, int argc, Value *argv) {
    (void)self;
    return print_args(argc, argv, false);
}

Value tandem_b_println_mem(Value self, int argc, Value *argv) {
    (void)self;
    return print_args(argc, argv, true);
}

Value tandem_b_delay(Value self, int argc, Value a0, Value a1, Value a2,
                     Value a3, Value a4, Value a5) {
    double ms = is_num(a0) ? to_double(a0) : 0;
    return tandem_promise_delay(ms);
}

// The shared body of setTimeout and setInterval: every argument after the delay
// goes to the callback, however many there are.
static Value timer_schedule(int argc, const Value *argv, bool repeat) {
    Value args = V_UNDEF;
    if (argc > 2) {
        int n = argc - 2;
        args = tandem_array_new((size_t)n);
        for (int i = 0; i < n; i++) tandem_array_push(args, argv[2 + i]);
    }
    return tandem_timer_schedule(argv[0], argc > 1 ? arg_number(argv[1], 0) : 0,
                                 args, repeat);
}

static Value timer_builtin(int argc, Value fn, Value ms, Value a2, Value a3,
                           Value a4, Value a5, bool repeat) {
    Value rest[6] = {fn, ms, a2, a3, a4, a5};
    return timer_schedule(argc < 6 ? argc : 6, rest, repeat);
}

Value tandem_b_settimeout_mem(Value self, int argc, Value *argv) {
    (void)self;
    return timer_schedule(argc, argv, false);
}

Value tandem_b_setinterval_mem(Value self, int argc, Value *argv) {
    (void)self;
    return timer_schedule(argc, argv, true);
}

Value tandem_b_settimeout(Value self, int argc, Value a0, Value a1, Value a2,
                          Value a3, Value a4, Value a5) {
    return timer_builtin(argc, a0, a1, a2, a3, a4, a5, false);
}

Value tandem_b_setinterval(Value self, int argc, Value a0, Value a1, Value a2,
                           Value a3, Value a4, Value a5) {
    return timer_builtin(argc, a0, a1, a2, a3, a4, a5, true);
}

Value tandem_b_cleartimeout(Value self, int argc, Value a0, Value a1, Value a2,
                            Value a3, Value a4, Value a5) {
    if (is_num(a0)) tandem_timer_clear(to_double(a0));
    return V_UNDEF;
}

Value tandem_b_clearinterval(Value self, int argc, Value a0, Value a1, Value a2,
                             Value a3, Value a4, Value a5) {
    if (is_num(a0)) tandem_timer_clear(to_double(a0));
    return V_UNDEF;
}

Value tandem_b_assert(Value self, int argc, Value a0, Value a1, Value a2,
                      Value a3, Value a4, Value a5) {
    if (!tandem_truthy(a0)) {
        if (argc >= 2 && a1 != V_UNDEF) {
            Value msg = tandem_str_from_value(a1);
            char buf[512];
            snprintf(buf, sizeof buf, "Assertion failed: %s", str_view(msg)->data);
            tandem_panic(buf, 0, 0);
        }
        tandem_panic("Assertion failed", 0, 0);
    }
    return V_TRUE;
}

// The whitespace the reference skips is its own set, not C's: the no-break
// space, the byte-order mark and the two line separators are in it, and those are
// exactly what a number copied out of a document or a file saved with a BOM
// carries. `String#trim` already used the right set; the number readers used
// `isspace`, which is ASCII-only, so `Number("\uFEFF42")` was NaN.
static bool js_space_cp(uint32_t cp) {
    return cp == 0x09 || cp == 0x0A || cp == 0x0B || cp == 0x0C || cp == 0x0D ||
           cp == 0x20 || cp == 0xA0 || cp == 0x1680 ||
           (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 ||
           cp == 0x202F || cp == 0x205F || cp == 0x3000 || cp == 0xFEFF;
}

// The first byte that is not one of those code points: for a terminated copy,
// and for a string that carries its own length.
static const char *js_space_skip(const char *p) {
    size_t len = strlen(p), i = 0;
    while (i < len) {
        size_t at = i;
        uint32_t cp = tandem_utf8_next(p, len, &at);
        if (!js_space_cp(cp)) break;
        i = at;
    }
    return p + i;
}

static size_t js_space_skip_at(const char *data, size_t len, size_t i) {
    while (i < len) {
        size_t at = i;
        uint32_t cp = tandem_utf8_next(data, len, &at);
        if (!js_space_cp(cp)) break;
        i = at;
    }
    return i;
}

Value tandem_b_number(Value self, int argc, Value a0, Value a1, Value a2,
                      Value a3, Value a4, Value a5) {
    if (is_num(a0)) return a0;
    if (is_sstr(a0)) a0 = tandem_str_materialize(a0);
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
            // The empty string and a string of nothing but whitespace are
            // zero, not NaN: `Number("")` is 0 in ECMAScript, and an empty
            // form field is the case a program meets.
            const char *p = js_space_skip(buf);
            if (*p == 0) {
                free(buf);
                return from_double(0);
            }
            // `0b101` and `0o17` are literals, which strtod does not read for
            // us the way it reads `0x10`.
            if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B' || p[1] == 'o' ||
                                p[1] == 'O')) {
                int base = (p[1] == 'b' || p[1] == 'B') ? 2 : 8;
                char *end = NULL;
                double d = (double)strtoull(p + 2, &end, base);
                bool empty = end == p + 2;
                if (end) end = (char *)js_space_skip(end);
                bool ok = !empty && end && *end == 0;
                free(buf);
                return from_double(ok ? d : NAN);
            }
            // `Infinity` is the one word the grammar accepts, spelled exactly
            // and in that case. strtod also reads the C spellings `inf`,
            // `infinity` and `nan`, and a hexadecimal float with a `p`
            // exponent, none of which is a JavaScript numeric literal: they are
            // refused here rather than answering a number the reference calls
            // NaN.
            const char *body = p;
            bool negative = *body == '-';
            if (*body == '+' || *body == '-') body++;
            if (strncmp(body, "Infinity", 8) == 0) {
                const char *rest = js_space_skip(body + 8);
                bool ok = *rest == 0;
                free(buf);
                if (!ok) return from_double(NAN);
                return from_double(negative ? -INFINITY : INFINITY);
            }
            if (*body == 'i' || *body == 'I' || *body == 'n' || *body == 'N') {
                free(buf);
                return from_double(NAN);
            }
            // A literal prefix belongs to an unsigned literal. `Number("-0x10")`
            // is NaN in the reference, and strtod reads the sign and the hex
            // digits happily, so the prefix is refused whenever a sign came
            // first.
            if (body != p && body[0] == '0' &&
                (body[1] == 'x' || body[1] == 'X' || body[1] == 'b' ||
                 body[1] == 'B' || body[1] == 'o' || body[1] == 'O')) {
                free(buf);
                return from_double(NAN);
            }
            if (body[0] == '0' && (body[1] == 'x' || body[1] == 'X') &&
                (strchr(body, 'p') || strchr(body, 'P'))) {
                free(buf);
                return from_double(NAN);
            }
            // The digits start where the whitespace ended, so the library reads
            // from there: a byte-order mark or a no-break space in front of the
            // number is skipped by the reference and not by strtod.
            char *end = NULL;
            double d = strtod((char *)p, &end);
            if (end) end = (char *)js_space_skip(end);
            bool ok = end && end != p && *end == 0;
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

// parse a leading sign and digits, and stop at the first character the radix
// does not accept: "12px" is 12, "" and "px" are NaN, and a "0x" prefix is
// hexadecimal when the radix is 16 or left out.
static int digit_of(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return -1;
}

Value tandem_b_parseint(Value self, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5) {
    Value text = tandem_str_from_value(a0);
    Str *s = str_view(text);
    int radix = 0;
    if (argc >= 2 && a1 != V_UNDEF) {
        double r = tandem_to_number(a1, "parseInt", 0, 0);
        if (r != r) return from_double(NAN);
        radix = (int)r;
    }
    if (radix != 0 && (radix < 2 || radix > 36)) return from_double(NAN);
    size_t i = js_space_skip_at(s->data, s->len, 0);
    bool neg = false;
    if (i < s->len && (s->data[i] == '+' || s->data[i] == '-')) {
        neg = s->data[i] == '-';
        i++;
    }
    if ((radix == 0 || radix == 16) && i + 1 < s->len && s->data[i] == '0' &&
        (s->data[i + 1] == 'x' || s->data[i + 1] == 'X')) {
        i += 2;
        radix = 16;
    }
    if (radix == 0) radix = 10;
    double v = 0;
    bool any = false;
    for (; i < s->len; i++) {
        int d = digit_of((unsigned char)s->data[i]);
        if (d < 0 || d >= radix) break;
        v = v * (double)radix + (double)d;
        any = true;
    }
    if (!any) return from_double(NAN);
    return from_double(neg ? -v : v);
}

// parseFloat: the longest numeric prefix, stopping at the first character that
// cannot continue the number. Nothing usable is NaN. Unlike strtod it does not
// accept hexadecimal, and unlike Number() it never throws.
Value tandem_b_parsefloat(Value self, int argc, Value a0, Value a1, Value a2,
                          Value a3, Value a4, Value a5) {
    (void)self;
    (void)argc;
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Value text = tandem_str_from_value(a0);
    Str *s = str_view(text);
    size_t i = js_space_skip_at(s->data, s->len, 0);
    size_t start = i;
    if (i < s->len && (s->data[i] == '+' || s->data[i] == '-')) i++;
    // `Infinity` is the one word this reader takes, and it is case-sensitive:
    // `parseFloat("Infinity")` is the value and `parseFloat("infinity")` is NaN.
    // It used to be NaN for both, because the reader counted digits first.
    if (i + 8 <= s->len && memcmp(s->data + i, "Infinity", 8) == 0) {
        bool negative = s->data[start] == '-';
        return from_double(negative ? -INFINITY : INFINITY);
    }
    size_t digits = 0;
    while (i + digits < s->len && isdigit((unsigned char)s->data[i + digits]))
        digits++;
    size_t j = i + digits;
    if (j < s->len && s->data[j] == '.') {
        j++;
        while (j < s->len && isdigit((unsigned char)s->data[j])) {
            j++;
            digits++;
        }
    }
    if (digits == 0) return from_double(NAN);
    if (j < s->len && (s->data[j] == 'e' || s->data[j] == 'E')) {
        size_t k = j + 1;
        if (k < s->len && (s->data[k] == '+' || s->data[k] == '-')) k++;
        size_t exp_digits = 0;
        while (k + exp_digits < s->len &&
               isdigit((unsigned char)s->data[k + exp_digits]))
            exp_digits++;
        if (exp_digits > 0) j = k + exp_digits;
    }
    size_t n = j - start;
    char inline_buf[64];
    char *buf = n < sizeof inline_buf ? inline_buf : (char *)tandem_alloc(n + 1);
    memcpy(buf, s->data + start, n);
    buf[n] = '\0';
    double v = strtod(buf, NULL);
    return from_double(v);
}

// The error a code point that is not one raises: the value spelled the way the
// reference spells it, thrown so a caller can catch it.
static void code_point_error(double d) {
    char num[64];
    if (d != d) snprintf(num, sizeof num, "NaN");
    else if (d == (double)INFINITY) snprintf(num, sizeof num, "Infinity");
    else if (d == -(double)INFINITY) snprintf(num, sizeof num, "-Infinity");
    else tandem_format_double(d, num, sizeof num);
    char why[128];
    snprintf(why, sizeof why, "RangeError: Invalid code point %s", num);
    tandem_throw(tandem_error_new(why));
}

// The code units of String.fromCharCode, or the code points of
// String.fromCodePoint, encoded as one UTF-8 string.
static Value code_units_string(int argc, Value *args, bool points) {
    char *out = NULL;
    size_t len = 0, cap = 0;
    for (int i = 0; i < argc; i++) {
        double d = tandem_to_number(args[i], points ? "String.fromCodePoint"
                                                   : "String.fromCharCode",
                                    0, 0);
        long cp;
        if (!points) {
            // ToUint16: truncate toward zero, wrap into sixteen bits, and make
            // a value that is not finite zero -- `String.fromCharCode(NaN)` is
            // U+0000 in the reference, not nothing.
            cp = isfinite(d) ? ((long)d & 0xFFFF) : 0;
        } else if (d != d || d != floor(d)) {
            // A value that is not a whole number is not a code point, and the
            // reference refuses it rather than truncating: `fromCodePoint(1.5)`
            // is an error, not the character for 1.
            code_point_error(d);
            free(out);
            return V_UNDEF;
        } else if ((cp = (long)d) < 0 || cp > 0x10FFFF) {
            // A code point the string cannot hold is a thrown error, not a
            // fatal one: a program that validates a computed value has to be
            // able to catch it, which is what `JSON.parse` does with its own
            // SyntaxError. The message carries the name as a prefix, the way
            // every runtime-thrown error here does.
            code_point_error(d);
            free(out);
            return V_UNDEF;
        }
        char enc[4];
        size_t n;
        uint32_t u = (uint32_t)cp;
        if (u < 0x80) {
            enc[0] = (char)u;
            n = 1;
        } else if (u < 0x800) {
            enc[0] = (char)(0xC0 | (u >> 6));
            enc[1] = (char)(0x80 | (u & 0x3F));
            n = 2;
        } else if (u < 0x10000) {
            enc[0] = (char)(0xE0 | (u >> 12));
            enc[1] = (char)(0x80 | ((u >> 6) & 0x3F));
            enc[2] = (char)(0x80 | (u & 0x3F));
            n = 3;
        } else {
            enc[0] = (char)(0xF0 | (u >> 18));
            enc[1] = (char)(0x80 | ((u >> 12) & 0x3F));
            enc[2] = (char)(0x80 | ((u >> 6) & 0x3F));
            enc[3] = (char)(0x80 | (u & 0x3F));
            n = 4;
        }
        tandem_buf_add(&out, &len, &cap, enc, n);
    }
    Value v = tandem_str_new(out ? out : "", len);
    free(out);
    return v;
}

// The four URI functions. The encoder's argument converts the way every other
// string form converts it; the decoders throw URIError on malformed text and
// return at once, which is the one behaviour a caller validates input with.
Value tandem_b_encodeuri(Value self, int argc, Value a0, Value a1, Value a2,
                         Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Str *s = str_view(tandem_str_from_value(a0));
    char *out = tandem_uri_encode(s->data, false);
    Value r = tandem_str_new(out, strlen(out));
    free(out);
    return r;
}

Value tandem_b_encodeuricomponent(Value self, int argc, Value a0, Value a1,
                                  Value a2, Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Str *s = str_view(tandem_str_from_value(a0));
    char *out = tandem_uri_encode(s->data, true);
    Value r = tandem_str_new(out, strlen(out));
    free(out);
    return r;
}

static Value uri_decode_result(const char *text, bool component) {
    size_t len = 0;
    char *out = tandem_uri_decode(text, component, &len);
    if (!out) return V_UNDEF; // the decoders have thrown URIError
    Value r = tandem_str_new(out, len);
    free(out);
    return r;
}

Value tandem_b_decodeuri(Value self, int argc, Value a0, Value a1, Value a2,
                         Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Str *s = str_view(tandem_str_from_value(a0));
    return uri_decode_result(s->data, false);
}

Value tandem_b_decodeuricomponent(Value self, int argc, Value a0, Value a1,
                                  Value a2, Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Str *s = str_view(tandem_str_from_value(a0));
    return uri_decode_result(s->data, true);
}

Value tandem_b_fromcharcode(Value self, int argc, Value a0, Value a1, Value a2,
                            Value a3, Value a4, Value a5) {
    (void)self;
    Value args[6] = {a0, a1, a2, a3, a4, a5};
    return code_units_string(argc < 6 ? argc : 6, args, false);
}

Value tandem_b_fromcodepoint(Value self, int argc, Value a0, Value a1, Value a2,
                             Value a3, Value a4, Value a5) {
    (void)self;
    Value args[6] = {a0, a1, a2, a3, a4, a5};
    return code_units_string(argc < 6 ? argc : 6, args, true);
}

// Both statics take any number of arguments: a call written with more than six
// goes through the argv convention and lands here instead of the slot form.
Value tandem_b_fromcharcode_mem(Value self, int argc, Value *argv) {
    (void)self;
    return code_units_string(argc, argv, false);
}

Value tandem_b_fromcodepoint_mem(Value self, int argc, Value *argv) {
    (void)self;
    return code_units_string(argc, argv, true);
}

// String.raw: a template's raw text with the substitutions woven in. Tandem has
// no tagged templates, so only the call form can be written here: the template
// arrives as an object whose `raw` is the array of literal chunks. A missing or
// non-array `raw` is the reference's TypeError, thrown rather than panicking so a
// caller can catch it.
static Value string_raw(int argc, Value *argv) {
    if (argc < 1) {
        tandem_throw(tandem_error_new("Type error: String.raw needs a template object"));
        return V_UNDEF;
    }
    Value raw = tandem_obj_get_optional(argv[0], "raw", 0, 0);
    if (!is_arr(raw)) {
        tandem_throw(tandem_error_new(
            "Type error: String.raw needs a template object whose raw is an array"));
        return V_UNDEF;
    }
    Arr *chunks = as_arr(raw);
    Value out = tandem_str_new("", 0);
    for (size_t i = 0; i < chunks->len; i++) {
        Value piece = tandem_str_from_value(chunks->data[i]);
        out = tandem_str_append(&out, piece);
        // One substitution sits between each pair of chunks: a chunk with no
        // chunk after it has no gap, and a substitution past the last gap is
        // ignored, as in the reference.
        if (i + 1 < chunks->len && (int)i < argc - 1)
            out = tandem_str_append(&out, argv[1 + (int)i]);
    }
    return out;
}

Value tandem_b_stringraw(Value self, int argc, Value a0, Value a1, Value a2,
                         Value a3, Value a4, Value a5) {
    (void)self;
    Value args[6] = {a0, a1, a2, a3, a4, a5};
    return string_raw(argc < 6 ? argc : 6, args);
}

Value tandem_b_stringraw_mem(Value self, int argc, Value *argv) {
    (void)self;
    return string_raw(argc, argv);
}

// ---- RegExp.escape ------------------------------------------------------

// A character a pattern would read as syntax takes a backslash; everything else
// that is not plainly readable takes a hex escape. The classes are the
// reference's own, pinned character by character in case 1384 rather than read
// off the grammar, because two of them look like omissions: a control character
// is written as itself (only the five with a short spelling use it), and an
// ASCII letter or digit is escaped only as the first code point, where a reader
// could mistake what the pattern opens with.
static bool regexp_escape_syntax(uint32_t cp) {
    switch (cp) {
    case '^': case '$': case '\\': case '.': case '*': case '+': case '?':
    case '(': case ')': case '[': case ']': case '{': case '}': case '|':
    case '/':
        return true;
    default:
        return false;
    }
}

// The spaces and the two line separators above ASCII: the reference escapes
// these, and a pattern's meaning does not survive a line break inside it.
static bool regexp_escape_space(uint32_t cp) {
    if (cp == 0xA0 || cp == 0x1680 || cp == 0xFEFF || cp == 0x202F ||
        cp == 0x205F || cp == 0x3000)
        return true;
    if (cp >= 0x2000 && cp <= 0x200A) return true;
    return cp == 0x2028 || cp == 0x2029;
}

// `RegExp.escape(s)`: `s` written so a pattern matches the text it started from.
// The argument is a string and nothing else -- the reference does not coerce
// here, so a number is refused with a sentence a caller can catch rather than
// written out and escaped as if it had been one.
Value tandem_b_regexpescape(Value self, int argc, Value a0, Value a1, Value a2,
                            Value a3, Value a4, Value a5) {
    (void)self; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    if (argc < 1 || !is_str(a0)) {
        tandem_throw(tandem_error_new("Type error: RegExp.escape needs a string"));
        return V_UNDEF;
    }
    static const char HEX[] = "0123456789abcdef";
    Str *s = str_view(a0);
    // Four bytes out is the worst a byte in can cost -- "\xhh" for a byte of a
    // string that is not UTF-8, or a first code point spelled as one.
    char *out = (char *)malloc(s->len * 4 + 1);
    if (!out) abort();
    size_t at = 0;
    for (size_t i = 0; i < s->len;) {
        size_t from = i;
        uint32_t cp = tandem_utf8_next(s->data, s->len, &i);
        size_t width = i - from;
        if (regexp_escape_syntax(cp)) {
            out[at++] = '\\';
            memcpy(out + at, s->data + from, width);
            at += width;
            continue;
        }
        const char *short_form = NULL;
        switch (cp) {
        case '\t': short_form = "\\t"; break;
        case '\n': short_form = "\\n"; break;
        case '\v': short_form = "\\v"; break;
        case '\f': short_form = "\\f"; break;
        case '\r': short_form = "\\r"; break;
        default: break;
        }
        if (short_form) {
            out[at++] = short_form[0];
            out[at++] = short_form[1];
            continue;
        }
        // A byte that is not UTF-8 has no code point to name, so it is escaped
        // as the byte it is; the reference can only be handed well-formed text.
        if (width == 1 && (unsigned char)s->data[from] >= 0x80) {
            unsigned char b = (unsigned char)s->data[from];
            out[at++] = '\\';
            out[at++] = 'x';
            out[at++] = HEX[b >> 4];
            out[at++] = HEX[b & 15];
            continue;
        }
        if (cp < 0x80) {
            bool word = (cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'z') ||
                        (cp >= 'A' && cp <= 'Z');
            // A word character is itself unless it opens the pattern, and `_`
            // is itself either way: the reference reads it as a name character,
            // not as one of the marks it escapes.
            if (cp == '_' || (cp >= 0x20 && word && from != 0)) {
                out[at++] = (char)cp;
                continue;
            }
            if (cp < 0x20 || cp == 0x7F) {
                memcpy(out + at, s->data + from, width);
                at += width;
                continue;
            }
            out[at++] = '\\';
            out[at++] = 'x';
            out[at++] = HEX[cp >> 4];
            out[at++] = HEX[cp & 15];
            continue;
        }
        if (regexp_escape_space(cp)) {
            int n;
            if (cp <= 0xFF) n = snprintf(out + at, 5, "\\x%02x", (unsigned)cp);
            else n = snprintf(out + at, 7, "\\u%04x", (unsigned)cp);
            at += (size_t)n;
            continue;
        }
        memcpy(out + at, s->data + from, width);
        at += width;
    }
    Value r = tandem_str_new(out, at);
    free(out);
    return r;
}

// Number.isInteger and Number.isFinite: they answer for numbers only, and do
// not coerce a string the way Number() would.
Value tandem_b_isinteger(Value self, int argc, Value a0, Value a1, Value a2,
                         Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    if (!is_num(a0)) return V_FALSE;
    double d = to_double(a0);
    if (!isfinite(d)) return V_FALSE;
    return d == trunc(d) ? V_TRUE : V_FALSE;
}

Value tandem_b_isfinite(Value self, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    if (!is_num(a0)) return V_FALSE;
    return isfinite(to_double(a0)) ? V_TRUE : V_FALSE;
}

// Number.isNaN answers for numbers only: the string "abc" is not NaN, it is a
// string, and no argument is coerced on the way in.
Value tandem_b_isnan(Value self, int argc, Value a0, Value a1, Value a2,
                     Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    if (!is_num(a0)) return V_FALSE;
    double d = to_double(a0);
    return d != d ? V_TRUE : V_FALSE;
}

// Number.isSafeInteger: an integer the double format can hold exactly, which
// stops at 2^53-1.
Value tandem_b_issafeinteger(Value self, int argc, Value a0, Value a1,
                             Value a2, Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    if (!is_num(a0)) return V_FALSE;
    double d = to_double(a0);
    if (!isfinite(d) || d != trunc(d)) return V_FALSE;
    return fabs(d) <= 9007199254740991.0 ? V_TRUE : V_FALSE;
}

Value tandem_b_boolean(Value self, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5) {
    return tandem_truthy(a0) ? V_TRUE : V_FALSE;
}

Value tandem_terminal_size(void) {
    int cols = 80, rows = 24;
#if !defined(__wasm__)
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 &&
        ws.ws_row > 0) {
        cols = ws.ws_col;
        rows = ws.ws_row;
    }
#endif
    Value out = tandem_array_new(2);
    tandem_array_push(out, from_double((double)cols));
    tandem_array_push(out, from_double((double)rows));
    return out;
}

Value tandem_terminal_prop(const char *name, int line, int col) {
    if (strcmp(name, "size") == 0) return tandem_terminal_size();
    int cols = 80, rows = 24;
#if !defined(__wasm__)
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 &&
        ws.ws_row > 0) {
        cols = ws.ws_col;
        rows = ws.ws_row;
    }
#endif
    if (strcmp(name, "columns") == 0) return from_double((double)cols);
    if (strcmp(name, "rows") == 0) return from_double((double)rows);
    if (strcmp(name, "isTTY") == 0) return isatty(STDOUT_FILENO) ? V_TRUE : V_FALSE;
    char buf[128];
    snprintf(buf, sizeof buf, "Type error: terminal has no property '%s'", name);
    tandem_panic(buf, line, col);
    return V_UNDEF;
}

// ---- string methods -----------------------------------------------------

// ---- generated: case expansions (tools/gen_case_expansions.py) ----
// Characters whose uppercase is more than one character, in code-point
// order. The one-to-one map cannot express these, and the reference's
// toUpperCase uses the full mapping: a German ß is SS, and the Latin
// ligatures spell out.
typedef struct {
    uint32_t cp;
    const char *upper;
} CaseExpansion;

static const CaseExpansion CASE_EXPANSIONS[] = {
    {0x00DF, "SS"},
    {0x0149, "\xca\xbcN"},
    {0x01F0, "J\xcc\x8c"},
    {0x0390, "\xce\x99\xcc\x88\xcc\x81"},
    {0x03B0, "\xce\xa5\xcc\x88\xcc\x81"},
    {0x0587, "\xd4\xb5\xd5\x92"},
    {0x1E96, "H\xcc\xb1"},
    {0x1E97, "T\xcc\x88"},
    {0x1E98, "W\xcc\x8a"},
    {0x1E99, "Y\xcc\x8a"},
    {0x1E9A, "A\xca\xbe"},
    {0x1F50, "\xce\xa5\xcc\x93"},
    {0x1F52, "\xce\xa5\xcc\x93\xcc\x80"},
    {0x1F54, "\xce\xa5\xcc\x93\xcc\x81"},
    {0x1F56, "\xce\xa5\xcc\x93\xcd\x82"},
    {0x1F80, "\xe1\xbc\x88\xce\x99"},
    {0x1F81, "\xe1\xbc\x89\xce\x99"},
    {0x1F82, "\xe1\xbc\x8a\xce\x99"},
    {0x1F83, "\xe1\xbc\x8b\xce\x99"},
    {0x1F84, "\xe1\xbc\x8c\xce\x99"},
    {0x1F85, "\xe1\xbc\x8d\xce\x99"},
    {0x1F86, "\xe1\xbc\x8e\xce\x99"},
    {0x1F87, "\xe1\xbc\x8f\xce\x99"},
    {0x1F88, "\xe1\xbc\x88\xce\x99"},
    {0x1F89, "\xe1\xbc\x89\xce\x99"},
    {0x1F8A, "\xe1\xbc\x8a\xce\x99"},
    {0x1F8B, "\xe1\xbc\x8b\xce\x99"},
    {0x1F8C, "\xe1\xbc\x8c\xce\x99"},
    {0x1F8D, "\xe1\xbc\x8d\xce\x99"},
    {0x1F8E, "\xe1\xbc\x8e\xce\x99"},
    {0x1F8F, "\xe1\xbc\x8f\xce\x99"},
    {0x1F90, "\xe1\xbc\xa8\xce\x99"},
    {0x1F91, "\xe1\xbc\xa9\xce\x99"},
    {0x1F92, "\xe1\xbc\xaa\xce\x99"},
    {0x1F93, "\xe1\xbc\xab\xce\x99"},
    {0x1F94, "\xe1\xbc\xac\xce\x99"},
    {0x1F95, "\xe1\xbc\xad\xce\x99"},
    {0x1F96, "\xe1\xbc\xae\xce\x99"},
    {0x1F97, "\xe1\xbc\xaf\xce\x99"},
    {0x1F98, "\xe1\xbc\xa8\xce\x99"},
    {0x1F99, "\xe1\xbc\xa9\xce\x99"},
    {0x1F9A, "\xe1\xbc\xaa\xce\x99"},
    {0x1F9B, "\xe1\xbc\xab\xce\x99"},
    {0x1F9C, "\xe1\xbc\xac\xce\x99"},
    {0x1F9D, "\xe1\xbc\xad\xce\x99"},
    {0x1F9E, "\xe1\xbc\xae\xce\x99"},
    {0x1F9F, "\xe1\xbc\xaf\xce\x99"},
    {0x1FA0, "\xe1\xbd\xa8\xce\x99"},
    {0x1FA1, "\xe1\xbd\xa9\xce\x99"},
    {0x1FA2, "\xe1\xbd\xaa\xce\x99"},
    {0x1FA3, "\xe1\xbd\xab\xce\x99"},
    {0x1FA4, "\xe1\xbd\xac\xce\x99"},
    {0x1FA5, "\xe1\xbd\xad\xce\x99"},
    {0x1FA6, "\xe1\xbd\xae\xce\x99"},
    {0x1FA7, "\xe1\xbd\xaf\xce\x99"},
    {0x1FA8, "\xe1\xbd\xa8\xce\x99"},
    {0x1FA9, "\xe1\xbd\xa9\xce\x99"},
    {0x1FAA, "\xe1\xbd\xaa\xce\x99"},
    {0x1FAB, "\xe1\xbd\xab\xce\x99"},
    {0x1FAC, "\xe1\xbd\xac\xce\x99"},
    {0x1FAD, "\xe1\xbd\xad\xce\x99"},
    {0x1FAE, "\xe1\xbd\xae\xce\x99"},
    {0x1FAF, "\xe1\xbd\xaf\xce\x99"},
    {0x1FB2, "\xe1\xbe\xba\xce\x99"},
    {0x1FB3, "\xce\x91\xce\x99"},
    {0x1FB4, "\xce\x86\xce\x99"},
    {0x1FB6, "\xce\x91\xcd\x82"},
    {0x1FB7, "\xce\x91\xcd\x82\xce\x99"},
    {0x1FBC, "\xce\x91\xce\x99"},
    {0x1FC2, "\xe1\xbf\x8a\xce\x99"},
    {0x1FC3, "\xce\x97\xce\x99"},
    {0x1FC4, "\xce\x89\xce\x99"},
    {0x1FC6, "\xce\x97\xcd\x82"},
    {0x1FC7, "\xce\x97\xcd\x82\xce\x99"},
    {0x1FCC, "\xce\x97\xce\x99"},
    {0x1FD2, "\xce\x99\xcc\x88\xcc\x80"},
    {0x1FD3, "\xce\x99\xcc\x88\xcc\x81"},
    {0x1FD6, "\xce\x99\xcd\x82"},
    {0x1FD7, "\xce\x99\xcc\x88\xcd\x82"},
    {0x1FE2, "\xce\xa5\xcc\x88\xcc\x80"},
    {0x1FE3, "\xce\xa5\xcc\x88\xcc\x81"},
    {0x1FE4, "\xce\xa1\xcc\x93"},
    {0x1FE6, "\xce\xa5\xcd\x82"},
    {0x1FE7, "\xce\xa5\xcc\x88\xcd\x82"},
    {0x1FF2, "\xe1\xbf\xba\xce\x99"},
    {0x1FF3, "\xce\xa9\xce\x99"},
    {0x1FF4, "\xce\x8f\xce\x99"},
    {0x1FF6, "\xce\xa9\xcd\x82"},
    {0x1FF7, "\xce\xa9\xcd\x82\xce\x99"},
    {0x1FFC, "\xce\xa9\xce\x99"},
    {0xFB00, "FF"},
    {0xFB01, "FI"},
    {0xFB02, "FL"},
    {0xFB03, "FFI"},
    {0xFB04, "FFL"},
    {0xFB05, "ST"},
    {0xFB06, "ST"},
    {0xFB13, "\xd5\x84\xd5\x86"},
    {0xFB14, "\xd5\x84\xd4\xb5"},
    {0xFB15, "\xd5\x84\xd4\xbb"},
    {0xFB16, "\xd5\x8e\xd5\x86"},
    {0xFB17, "\xd5\x84\xd4\xbd"},
    {0, NULL},
};

// Characters whose lowercase is more than one character. Unicode has
// exactly one, and it is not contextual: this is the same mapping in
// every locale.
static const CaseExpansion CASE_LOWER_EXPANSIONS[] = {
    {0x0130, "i\xcc\x87"},
    {0, NULL},
};
// ---- end generated ----


// The uppercase of a code point, or NULL when it is one character and the
// one-to-one map below already knows it.
static const char *case_expansion(uint32_t cp) {
    for (int i = 0; CASE_EXPANSIONS[i].upper; i++)
        if (CASE_EXPANSIONS[i].cp == cp) return CASE_EXPANSIONS[i].upper;
    return NULL;
}

// The lowercase of a code point, or NULL when it is one character and the
// one-to-one map already knows it.
static const char *lower_expansion(uint32_t cp) {
    for (int i = 0; CASE_LOWER_EXPANSIONS[i].upper; i++)
        if (CASE_LOWER_EXPANSIONS[i].cp == cp) return CASE_LOWER_EXPANSIONS[i].upper;
    return NULL;
}

// Simple one-code-point case mapping for the scripts a small runtime can
// cover honestly: ASCII, Latin-1, Latin Extended-A, Greek and Cyrillic.
// Characters whose case mapping is not one-to-one (like ß) are left alone.
static uint32_t cp_to_upper(uint32_t cp);
static uint32_t cp_to_lower(uint32_t cp);

// A letter that has a case: either mapping changes it.
static bool cp_is_cased(uint32_t cp) {
    return cp_to_lower(cp) != cp || cp_to_upper(cp) != cp;
}

// The characters Unicode lets a final-sigma decision look past: combining marks,
// format characters, and the small set of punctuation a word can carry inside it
// (an apostrophe, a full stop, a middle dot). The mark ranges are the common
// blocks rather than the whole Extend table, which lives in unicode_tables.h and
// is not in this file; a mark outside them ends a word here where the reference
// looks past it.
static bool cp_is_case_ignorable(uint32_t cp) {
    static const uint32_t punct[] = {0x0027, 0x002E, 0x003A, 0x00B7, 0x0387,
                                     0x2018, 0x2019, 0x2024, 0xFF07, 0xFF0E, 0xFF1A};
    for (size_t i = 0; i < sizeof punct / sizeof punct[0]; i++)
        if (cp == punct[i]) return true;
    return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x0483 && cp <= 0x0489) ||
           (cp >= 0x0591 && cp <= 0x05BD) || (cp >= 0x0610 && cp <= 0x061A) ||
           (cp >= 0x064B && cp <= 0x065F) || (cp >= 0x0E31 && cp <= 0x0E3A) ||
           (cp >= 0x20D0 && cp <= 0x20F0) || (cp >= 0xFE20 && cp <= 0xFE2F);
}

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

// A lone surrogate -- a code point in D800..DFFF -- is what makes a string
// ill formed in the reference. Tandem's strings are UTF-8 and can still hold
// one (String.fromCharCode(0xD800) keeps it), so this is a real scan.
static bool str_has_lone_surrogate(Str *s) {
    size_t i = 0;
    while (i < s->len) {
        uint32_t cp = tandem_utf8_next(s->data, s->len, &i);
        if (cp >= 0xD800 && cp <= 0xDFFF) return true;
    }
    return false;
}

// The count repeat refuses, built out of line. It is three snprintf calls and a
// throw, and leaving them in the switch that dispatches every string method
// cost the character read beside it 53 instructions per call (90 to 143,
// `bc22086`): the switch grew and clang stopped flattening the read's fast path
// into its case. Cold text belongs beside a hot switch, not in it.
static __attribute__((noinline)) Value repeat_range_error(double wanted) {
    char num[64];
    if (wanted == (double)INFINITY) snprintf(num, sizeof num, "Infinity");
    else if (wanted == -(double)INFINITY) snprintf(num, sizeof num, "-Infinity");
    else tandem_format_double(wanted, num, sizeof num);
    char why[96];
    snprintf(why, sizeof why, "RangeError: Invalid count value: %s", num);
    tandem_throw(tandem_error_new(why));
    return V_UNDEF;
}

// The switch below is the whole string surface, and its size is what makes it
// expensive to enter: a 472-byte frame, a stack canary, one spill per argument
// into the `a[6]` array and a two-table jump. A per-character loop pays all of
// that per character, on the one method whose work is two loads.
//
// So the character read is answered before the frame exists, in a shell that
// keeps nothing, and everything else goes out of line to the same switch it
// always had. The cold path pays one extra call; the read stops paying for a
// switch it does not use.
static __attribute__((noinline)) Value str_method_other(uint32_t id, Value self,
                                                      int argc, Value a0, Value a1,
                                                      Value a2, Value a3, Value a4,
                                                      Value a5);

// The legacy String HTML wrappers: a tag around the receiver, with the four
// attribute forms writing String() of their argument -- so a call with no
// argument writes "undefined", which is what the reference writes for one. The
// text is not escaped on the way in: this is the one place the reference's own
// answer is markup, and a wrapper that escaped it would not be this function.
static Value html_wrap(uint32_t id, Value self, int argc, Value a0) {
    StrScratch sst;
    Str *s = str_scratch(self, &sst);
    const char *open = NULL;
    const char *close = NULL;
    bool attribute = false;
    switch (id) {
    case M_STR_ANCHOR: open = "<a name=\""; close = "</a>"; attribute = true; break;
    case M_STR_LINK: open = "<a href=\""; close = "</a>"; attribute = true; break;
    case M_STR_FONTCOLOR: open = "<font color=\""; close = "</font>"; attribute = true; break;
    case M_STR_FONTSIZE: open = "<font size=\""; close = "</font>"; attribute = true; break;
    case M_STR_BIG: open = "<big>"; close = "</big>"; break;
    case M_STR_BLINK: open = "<blink>"; close = "</blink>"; break;
    case M_STR_BOLD: open = "<b>"; close = "</b>"; break;
    case M_STR_FIXED: open = "<tt>"; close = "</tt>"; break;
    case M_STR_ITALICS: open = "<i>"; close = "</i>"; break;
    case M_STR_SMALL: open = "<small>"; close = "</small>"; break;
    case M_STR_STRIKE: open = "<strike>"; close = "</strike>"; break;
    case M_STR_SUB: open = "<sub>"; close = "</sub>"; break;
    case M_STR_SUP: open = "<sup>"; close = "</sup>"; break;
    default: return self;
    }
    StrScratch ast;
    Str *attr = NULL;
    if (attribute) attr = str_scratch(tandem_str_from_value(argc >= 1 ? a0 : V_UNDEF), &ast);
    size_t open_len = strlen(open);
    size_t attr_len = attr ? attr->len : 0;
    size_t close_len = strlen(close);
    size_t total = open_len + attr_len + (attribute ? 2 : 0) + s->len + close_len;
    char *buf = (char *)malloc(total + 1);
    if (!buf) abort();
    size_t at = 0;
    memcpy(buf + at, open, open_len);
    at += open_len;
    if (attribute) {
        memcpy(buf + at, attr->data, attr_len);
        at += attr_len;
        buf[at++] = '"';
        buf[at++] = '>';
    }
    memcpy(buf + at, s->data, s->len);
    at += s->len;
    memcpy(buf + at, close, close_len);
    at += close_len;
    Value out = tandem_str_new(buf, at);
    free(buf);
    return out;
}

// The own backend's bounds-check elision pass rewrites a `charCodeAt` call
// whose index a loop, constant or dominating length check already proved in
// range to this entry. The receiver and index are known good, so it skips the
// method dispatch and the range tests and reads the character directly.
Value tandem_str_charcode_inbounds(Value self, Value idx) {
    StrScratch sst;
    Str *s = str_scratch(self, &sst);
    double d = arg_number(idx, 0);
    double i = (d != d) ? 0 : trunc(d);
    if ((s->cap & STR_ASCII) || s->cplen == s->len)
        return from_double((double)(unsigned char)s->data[(size_t)i]);
    return from_double(tandem_str_cp_at(self, i));
}

Value tandem_str_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                        Value a2, Value a3, Value a4, Value a5) {
    // A string method called on something that is not a string: `s[5]` past the
    // end of "abc" is `undefined`, its static type is still `string`, and
    // `s[5].charCodeAt(0)` read a Str out of that and faulted. Reference
    // semantics raise, so this raises -- with the method's name and the span of
    // the call, which is what the compiler last wrote into the here globals.
    if (!is_str(self)) {
        char why[128];
        snprintf(why, sizeof why, "Cannot read '%s' of ", tandem_str_method_name((int)id));
        tandem_panic_value(why, self, "", tandem_here_line, tandem_here_col);
    }
    if (id == M_STR_CHARCODE) {
        StrScratch sst;
        Str *s = str_scratch(self, &sst);
        // ToIntegerOrInfinity, the same rule the compiler's inline path and
        // `str_method_other`'s arm follow: a fraction truncates toward zero and
        // NaN is zero. Without it a string that is not ASCII answers NaN for
        // `charCodeAt(-0.5)` while an ASCII one answers the first character.
        double d = arg_number(a0, 0);
        double i = (d != d) ? 0 : trunc(d);
        // A string whose bytes are all ASCII has one byte per code point, so
        // the index is the offset and the byte is the code unit. That is the
        // read a per-character loop makes on every iteration; the general path
        // below tests the flag, counts, and decodes a UTF-8 sequence.
        //
        // The flag answers for every allocated string. A literal is emitted
        // with no capacity word to hold it and answers with its code-point
        // count instead -- which is enough here, because this arm answers the
        // byte itself: a string with as many code points as bytes has one byte
        // per code point even when a byte is not ASCII, and the code point of
        // such a byte is that byte. (It is not proof of ASCII, so anything that
        // mints the flag from the count would be wrong; nothing does.)
        if (i >= 0 && i < (double)s->len &&
            ((s->cap & STR_ASCII) || s->cplen == s->len))
            return from_double((double)(unsigned char)s->data[(size_t)i]);
        return from_double(tandem_str_cp_at(self, i));
    }
    return str_method_other(id, self, argc, a0, a1, a2, a3, a4, a5);
}

static __attribute__((noinline)) Value str_method_other(uint32_t id, Value self,
                                                       int argc, Value a0, Value a1,
                                                       Value a2, Value a3, Value a4,
                                                       Value a5) {
    StrScratch sst;
    Str *s = str_scratch(self, &sst);
    long len = (long)s->len;
    Value a[6] = {a0, a1, a2, a3, a4, a5};

    switch (id) {
        case M_STR_UPPER:
        case M_STR_LOWER: {
            // Four bytes per code point would hold a one-to-one mapping, but a
            // hundred characters map to two or three (ß is SS), so the buffer
            // carries the widest expansion of any input byte.
            char *buf = (char *)tandem_alloc((size_t)len * 8 + 1);
            size_t at = 0, i = 0;
            // Whether a cased letter stands before this point, with only
            // case-ignorable characters between: half of the final-sigma rule.
            bool cased_before = false;
            while (i < s->len) {
                uint32_t cp = tandem_utf8_next(s->data, s->len, &i);
                uint32_t source = cp;
                if (id == M_STR_LOWER && cp == 0x3A3) {
                    // A capital sigma is `ς` at the end of a word and `σ`
                    // elsewhere, which is the one place the reference's lowercase
                    // mapping looks at its neighbours: there is a cased letter
                    // before it, and none after it.
                    bool cased_after = false;
                    size_t ahead = i;
                    while (ahead < s->len) {
                        uint32_t next = tandem_utf8_next(s->data, s->len, &ahead);
                        if (cp_is_case_ignorable(next)) continue;
                        cased_after = cp_is_cased(next);
                        break;
                    }
                    cp = cased_before && !cased_after ? 0x3C2 : 0x3C3;
                }
                const char *wide =
                    id == M_STR_UPPER ? case_expansion(cp) : lower_expansion(cp);
                if (wide != NULL) {
                    size_t n = strlen(wide);
                    memcpy(buf + at, wide, n);
                    at += n;
                    continue;
                }
                if (cp != 0x3C2 || id == M_STR_UPPER)
                    cp = id == M_STR_UPPER ? cp_to_upper(cp) : cp_to_lower(cp);
                at += tandem_utf8_encode(cp, buf + at);
                if (cp_is_cased(source)) cased_before = true;
                else if (!cp_is_case_ignorable(source)) cased_before = false;
            }
            return tandem_str_new(buf, at);
        }
        case M_STR_TRIM: {
            // JavaScript trims WhiteSpace and LineTerminator, which is not the
            // C set: it includes U+00A0 and the Unicode space separators, so a
            // form value that looks empty to a reader is empty here too.
            long start = trim_start(s);
            return substr(s, start, trim_end(s, start));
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
        case M_STR_SUBSTRING: {
            // substring takes a half-open range, not a count, and swaps its
            // arguments when the start is past the end the way JavaScript does.
            long cplen = (long)cp_length(s);
            long start = clamp_end_index(arg_number(a0, 0), cplen);
            long end = argc >= 2 ? clamp_end_index(arg_number(a1, (double)cplen), cplen)
                                 : cplen;
            if (start > end) {
                long t = start;
                start = end;
                end = t;
            }
            return substr(s, (long)byte_of_cp(s, (double)start),
                          (long)byte_of_cp(s, (double)end));
        }
        case M_STR_INCLUDES:
        case M_STR_STARTS:
        case M_STR_ENDS: {
            Value needle = tandem_str_from_value(a0);
            StrScratch ntmp;
            Str *n = str_scratch(needle, &ntmp);
            if (n->len == 0) return V_TRUE;
            double cplen = cp_length(s);
            if (id == M_STR_ENDS) {
                // endsWith takes an end position, not a start: the needle has
                // to finish there, so the search window is [0, end).
                double p = (argc >= 2 && a1 != V_UNDEF) ? arg_number(a1, cplen)
                                                        : cplen;
                size_t end =
                    byte_of_cp(s, (double)clamp_end_index(p, (long)cplen));
                if (n->len > end) return V_FALSE;
                return memcmp(s->data + end - n->len, n->data, n->len) == 0
                           ? V_TRUE
                           : V_FALSE;
            }
            // startsWith and includes take a start position.
            double p = (argc >= 2 && a1 != V_UNDEF) ? arg_number(a1, 0) : 0;
            size_t from = byte_of_cp(s, (double)clamp_end_index(p, (long)cplen));
            size_t left = s->len - from;
            if (id == M_STR_STARTS)
                return (n->len <= left &&
                        memcmp(s->data + from, n->data, n->len) == 0)
                           ? V_TRUE
                           : V_FALSE;
            return tandem_find_bytes(s->data + from, left, n->data, n->len)
                       ? V_TRUE
                       : V_FALSE;
        }
        case M_STR_INDEXOF: {
            Value needle = tandem_str_from_value(a0);
            StrScratch ntmp;
            Str *n = str_scratch(needle, &ntmp);
            double p = (argc >= 2 && a1 != V_UNDEF) ? arg_number(a1, 0) : 0;
            long from = clamp_end_index(p, (long)cp_length(s));
            if (n->len == 0) return from_double((double)from);
            size_t sb = byte_of_cp(s, (double)from);
            const char *hit =
                tandem_find_bytes(s->data + sb, s->len - sb, n->data, n->len);
            if (!hit) return from_double(-1);
            return from_double(cp_of_byte(s, (size_t)(hit - s->data)));
        }
        case M_STR_SPLIT: {
            if (is_ptr(a0) && ((Obj *)to_ptr(a0))->tag == T_REGEX)
                return tandem_regex_method(M_REGEX_SPLIT, a0, argc, self, a1,
                                           V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF);
            // The limit is ToUint32, like every other JavaScript limit: a
            // negative value wraps to the full 32-bit range rather than to
            // zero, and a fraction truncates.
            uint64_t limit = 0xFFFFFFFFULL;
            if (argc >= 2 && a1 != V_UNDEF) limit = split_limit_arg(a1);
            Value out = tandem_array_new(8);
            Arr *o = as_arr(out);
            if (limit == 0) return out;
            if (argc < 1 || a0 == V_UNDEF) {
                tandem_array_push(out, self);
                return out;
            }
            Value sep = tandem_str_from_value(a0);
            StrScratch ntmp;
            Str *n = str_scratch(sep, &ntmp);
            if (n->len == 0) {
                size_t i = 0;
                while (i < s->len && o->len < limit) {
                    size_t start = i;
                    tandem_utf8_next(s->data, s->len, &i);
                    tandem_array_push(out, tandem_str_new(s->data + start, i - start));
                }
                return out;
            }
            long start = 0;
            while (o->len < limit) {
                const char *hit = tandem_find_bytes(s->data + start,
                                                    (size_t)(len - start), n->data,
                                                    n->len);
                if (!hit) break;
                long at = (long)(hit - s->data);
                tandem_array_push(out, substr(s, start, at));
                start = at + (long)n->len;
            }
            if (o->len < limit) tandem_array_push(out, substr(s, start, len));
            return out;
        }
        case M_STR_CHARAT: {
            // ToIntegerOrInfinity first, the way `charCodeAt` reads its index:
            // NaN is zero and a fraction truncates toward zero, so
            // `charAt(1.9)` is the second character. The index used to reach the
            // code-point read unrounded, which answered undefined for a
            // fractional index instead of a character.
            double d = arg_number(a0, 0);
            double i = (d != d) ? 0 : trunc(d);
            if (i < 0 || i >= cp_length(s)) return tandem_str_new("", 0);
            return tandem_str_char(self, i);
        }
        case M_STR_CHARCODE: {
            // ToIntegerOrInfinity first, because the fast path the compiler
            // emits for an ASCII string truncates the same way: NaN is zero and
            // a fraction truncates toward zero, so `charCodeAt(-0.5)` is the
            // first character rather than NaN. Both arms have to answer the
            // same or the inline path is a second semantics.
            double d = arg_number(a0, 0);
            double i = (d != d) ? 0 : trunc(d);
            return from_double(tandem_str_cp_at(self, i));
        }
        case M_STR_REPLACE: {
            if (is_ptr(a0) && ((Obj *)to_ptr(a0))->tag == T_REGEX)
                return tandem_regex_method(M_REGEX_REPLACE, a0, argc, self, a1,
                                           V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF);
            Value from = tandem_str_from_value(a0);
            StrScratch ftmp;
            Str *f = str_scratch(from, &ftmp);
            if (f->len > s->len) return self;
            const char *first = tandem_find_bytes(s->data, s->len, f->data, f->len);
            if (!first) return self;
            // An empty search matches at the start, so the replacement is
            // inserted before the whole subject.
            size_t at = (size_t)(first - s->data);
            // A replacement that is a function is called with the matched text,
            // its offset in the subject and the subject itself, and its answer
            // replaces the match -- the reference stringifies only a replacement
            // that cannot be called. Reading a function as a string here wrote
            // its source into the result instead ("a" + the function + "c").
            Value to;
            if (is_callable(a1)) {
                Value matched = tandem_str_new(s->data + at, f->len);
                Value answered = call3(a1, matched, from_double(cp_of_byte(s, at)), self);
                to = tandem_str_from_value(answered);
            } else {
                to = tandem_str_from_value(a1);
            }
            Str *t = str_view(to);
            size_t after = (size_t)len - at - f->len;
            size_t repl = subs_len(t, at, after, f->len);
            size_t total = at + repl + after;
            char *buf = (char *)tandem_alloc(total + 1);
            memcpy(buf, s->data, at);
            subs_write(buf + at, t, s->data, at, s->data + at, f->len, after);
            memcpy(buf + at + repl, s->data + at + f->len, after);
            return tandem_str_new(buf, total);
        }
        case M_STR_ANCHOR:
        case M_STR_BIG:
        case M_STR_BLINK:
        case M_STR_BOLD:
        case M_STR_FIXED:
        case M_STR_FONTCOLOR:
        case M_STR_FONTSIZE:
        case M_STR_ITALICS:
        case M_STR_LINK:
        case M_STR_SMALL:
        case M_STR_STRIKE:
        case M_STR_SUB:
        case M_STR_SUP:
            return html_wrap(id, self, argc, a0);
        case M_STR_REPEAT: {
            double n = arg_number(a0, 0);
            // ToIntegerOrInfinity first: NaN is zero and a fraction truncates, so
            // repeat(-0.5) is the empty string. A count that is negative after
            // that, or Infinity, is a RangeError rather than an empty string --
            // returning "" made a caller's bug look like a successful repeat.
            double wanted = (n != n) ? 0 : trunc(n);
            if (wanted < 0 || wanted == (double)INFINITY) return repeat_range_error(wanted);
            if (wanted == 0 || len == 0) return tandem_str_new("", 0);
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
            // An index is read as an integer here too: NaN is zero and a fraction
            // truncates toward zero, so `at(1.9)` is the second character and
            // `at(-0.5)` is the first. The unrounded number answered undefined.
            double d = arg_number(a0, 0);
            double i = (d != d) ? 0 : trunc(d);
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
        case M_STR_CODEPOINTAT: {
            // An index that is not in the string is not a code point of it, and
            // the reference answers `undefined` rather than NaN: a caller that
            // loops `while (s.codePointAt(i) !== undefined)` stops, where NaN
            // would have kept it going for as long as it asked.
            double index = arg_number(a0, 0);
            if (!(index >= 0)) return V_UNDEF;
            if (tandem_str_byte_index(s, index) >= s->len) return V_UNDEF;
            return from_double(tandem_str_cp_at(self, index));
        }
        case M_STR_GRAPHEMES: {
            // Extended grapheme clusters per UAX #29 (see core.c).
            Value out = tandem_array_new(8);
            size_t i = 0;
            while (i < s->len) {
                size_t n = tandem_grapheme_next(s->data, s->len, i);
                tandem_array_push(out, tandem_str_new(s->data + i, n));
                i += n;
            }
            return out;
        }
        case M_STR_PADSTART:
        case M_STR_PADEND: {
            long cplen = (long)cp_length(s);
            double wanted = arg_number(a0, 0);
            if (!(wanted > (double)cplen)) return self;
            if (wanted > 1e9) {
                tandem_panic("Range error: string pad is too large", 0, 0);
                return V_UNDEF;
            }
            long target = (long)wanted;
            Value fill_value = (argc >= 2 && a1 != V_UNDEF) ? tandem_str_from_value(a1)
                                                            : tandem_str_new(" ", 1);
            StrScratch ftmp;
            Str *fill = str_scratch(fill_value, &ftmp);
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
            return substr(s, trim_start(s), len);
        }
        case M_STR_TRIMEND: {
            return substr(s, 0, trim_end(s, 0));
        }
        case M_STR_LASTINDEXOF: {
            Value needle = tandem_str_from_value(a0);
            StrScratch ntmp;
            Str *n = str_scratch(needle, &ntmp);
            double cplen = cp_length(s);
            double p = (argc >= 2 && a1 != V_UNDEF) ? arg_number(a1, cplen) : cplen;
            long from = clamp_end_index(p, (long)cplen);
            if (n->len == 0) return from_double((double)from);
            // A match that starts at code point i ends at i + the needle's
            // length, so cutting the haystack at min(len, from + needle) keeps
            // exactly the matches whose start is at or before `from`.
            long end_cp = from + (long)cp_length(n);
            if (end_cp > (long)cplen) end_cp = (long)cplen;
            if (end_cp <= 0) return from_double(-1);
            size_t endb = byte_of_cp(s, (double)end_cp);
            size_t at = 0;
            long best = -1;
            while (at + n->len <= endb) {
                const char *hit =
                    tandem_find_bytes(s->data + at, endb - at, n->data, n->len);
                if (!hit) break;
                best = (long)(hit - s->data);
                at = (size_t)best + 1;
            }
            if (best < 0) return from_double(-1);
            return from_double(cp_of_byte(s, (size_t)best));
        }
        case M_STR_TOSTRING:
        case M_STR_TOLOCALESTRING:
            // With no locale argument the reference answers the string itself.
            return self;
        case M_STR_REPLACEALL: {
            if (is_ptr(a0) && ((Obj *)to_ptr(a0))->tag == T_REGEX) {
                Regex *re = (Regex *)to_ptr(a0);
                if (!re->global) {
                    const char *msg =
                        "Type error: replaceAll requires a global regular expression";
                    tandem_throw(tandem_str_new(msg, strlen(msg)));
                    return V_UNDEF;
                }
                return tandem_regex_method(M_REGEX_REPLACE, a0, argc, self, a1,
                                           V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF);
            }
            Value from = tandem_str_from_value(a0);
            StrScratch ftmp;
            Str *f = str_scratch(from, &ftmp);
            if (f->len > s->len) return self;
            size_t slen = (size_t)len;
            if (is_callable(a1)) {
                // A function replacement is called once per match, left to
                // right, with the same three arguments `replace` passes. The
                // string arm below measures the result with `subs_len` and then
                // writes it with `subs_write`, which would run a callback twice
                // per match and in the wrong order, so this arm appends as it
                // goes instead.
                char *out = NULL;
                size_t olen = 0, ocap = 0, i = 0;
                if (f->len == 0) {
                    for (;;) {
                        Value answered = call3(a1, tandem_str_new(s->data + i, 0),
                                               from_double(cp_of_byte(s, i)), self);
                        Str *ts = str_view(tandem_str_from_value(answered));
                        tandem_buf_add(&out, &olen, &ocap, ts->data, ts->len);
                        if (i == slen) break;
                        size_t next = i;
                        tandem_utf8_next(s->data, slen, &next);
                        tandem_buf_add(&out, &olen, &ocap, s->data + i, next - i);
                        i = next;
                    }
                } else {
                    while (i + f->len <= slen) {
                        const char *hit = tandem_find_bytes(s->data + i, slen - i,
                                                            f->data, f->len);
                        if (!hit) break;
                        size_t at = (size_t)(hit - s->data);
                        tandem_buf_add(&out, &olen, &ocap, s->data + i, at - i);
                        Value answered = call3(a1, tandem_str_new(s->data + at, f->len),
                                               from_double(cp_of_byte(s, at)), self);
                        Str *ts = str_view(tandem_str_from_value(answered));
                        tandem_buf_add(&out, &olen, &ocap, ts->data, ts->len);
                        i = at + f->len;
                    }
                    if (i < slen) tandem_buf_add(&out, &olen, &ocap, s->data + i, slen - i);
                }
                return out ? tandem_str_new(out, olen) : tandem_str_new("", 0);
            }
            Value to = tandem_str_from_value(a1);
            StrScratch ttmp;
            Str *t = str_scratch(to, &ttmp);
            size_t total = 0, i = 0;
            if (f->len == 0) {
                // An empty search matches at every code-point boundary,
                // including the one past the last character.
                for (;;) {
                    total += subs_len(t, i, slen - i, 0);
                    if (i == slen) break;
                    size_t next = i;
                    tandem_utf8_next(s->data, slen, &next);
                    total += next - i;
                    i = next;
                }
            } else {
                while (i + f->len <= slen) {
                    if (memcmp(s->data + i, f->data, f->len) == 0) {
                        total += subs_len(t, i, slen - i - f->len, f->len);
                        i += f->len;
                    } else {
                        total += 1;
                        i++;
                    }
                }
                total += slen - i;
            }
            char *buf = (char *)tandem_alloc(total + 1);
            size_t w = 0;
            i = 0;
            if (f->len == 0) {
                for (;;) {
                    w += subs_write(buf + w, t, s->data, i, s->data + i, 0, slen - i);
                    if (i == slen) break;
                    size_t next = i;
                    tandem_utf8_next(s->data, slen, &next);
                    memcpy(buf + w, s->data + i, next - i);
                    w += next - i;
                    i = next;
                }
            } else {
                while (i + f->len <= slen) {
                    if (memcmp(s->data + i, f->data, f->len) == 0) {
                        w += subs_write(buf + w, t, s->data, i, s->data + i, f->len,
                                        slen - i - f->len);
                        i += f->len;
                    } else {
                        buf[w++] = s->data[i++];
                    }
                }
                memcpy(buf + w, s->data + i, slen - i);
                w += slen - i;
            }
            return tandem_str_new(buf, w);
        }
        case M_STR_MATCH:
        case M_STR_MATCH_ALL: {
            if (!(is_ptr(a0) && ((Obj *)to_ptr(a0))->tag == T_REGEX))
                tandem_panic("Type error: match expects a regular expression", 0,
                             0);
            return tandem_regex_method(
                id == M_STR_MATCH ? M_REGEX_MATCH : M_REGEX_MATCH_ALL, a0, 1,
                self, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF);
        }
        case M_STR_NORMALIZE:
            return tandem_str_normalize(self, a0);
        case M_STR_ISWELLFORMED:
            return str_has_lone_surrogate(s) ? V_FALSE : V_TRUE;
        case M_STR_TOWELLFORMED: {
            if (!str_has_lone_surrogate(s)) return self;
            // Each lone surrogate becomes U+FFFD, as the reference writes it.
            char *out = (char *)malloc(s->len * 3 + 1);
            size_t at = 0, i = 0;
            while (i < s->len) {
                size_t before = i;
                uint32_t cp = tandem_utf8_next(s->data, s->len, &i);
                if (cp >= 0xD800 && cp <= 0xDFFF) {
                    at += tandem_utf8_encode(0xFFFD, out + at);
                } else {
                    size_t n = i - before;
                    memcpy(out + at, s->data + before, n);
                    at += n;
                }
            }
            Value res = tandem_str_new(out, at);
            free(out);
            return res;
        }
        case M_STR_TRIMLEFT:
            return tandem_str_method(M_STR_TRIMSTART, self, 0, V_UNDEF, V_UNDEF,
                                     V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF);
        case M_STR_TRIMRIGHT:
            return tandem_str_method(M_STR_TRIMEND, self, 0, V_UNDEF, V_UNDEF,
                                     V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF);
        case M_STR_VALUEOF:
            return self;
        case M_STR_SEARCH: {
            // A string pattern is a regular expression here, as it is in the
            // reference: "a.b".search(".") finds a dot because "." matches
            // anything, not because the dot is literal.
            Value re = a0;
            if (is_str(a0))
                re = tandem_regex_new(a0, tandem_str_new("", 0), 0, 0);
            else if (!(is_ptr(a0) && ((Obj *)to_ptr(a0))->tag == T_REGEX))
                tandem_panic(
                    "Type error: search expects a string or a regular expression",
                    0, 0);
            return tandem_regex_search(re, self);
        }
        default:
            tandem_panic("Type error: unknown string method", 0, 0);
            return V_UNDEF;
    }
}

// ---- number and boolean methods -----------------------------------------

// C rounds a tie to even, so "%.0f" of 2.5 is "2". ECMAScript rounds a tie away
// from zero, so (2.5).toFixed(0) is "3" and (-2.5).toFixed(0) is "-3". The two
// agree on everything that is not an exact tie -- (1.005).toFixed(2) is "1.00"
// on both sides, because the double really is 1.00499999999999989 -- which is
// why this looks for a tie instead of adding a half to the value.
//
// `whole` is floor(d * 10^digits), computed in long double so that an exact tie
// is exactly representable; a double whose scaled value has a fractional part
// of one half is never large enough for long double to lose the fraction.
static size_t format_fixed_rounded(long double whole, int digits, char *buf,
                                   size_t cap) {
    char ints[64];
    int n = snprintf(ints, sizeof ints, "%.0Lf", whole);
    if (n < 0 || (size_t)n >= sizeof ints) return 0;
    const char *sign = "";
    const char *ip = ints;
    if (ints[0] == '-') { sign = "-"; ip = ints + 1; n--; }
    size_t ilen = (size_t)n;
    size_t need = 1 + (ilen > (size_t)digits ? ilen + 1 : (size_t)digits + 2);
    if (need > cap) return 0;
    size_t at = 0;
    for (const char *c = sign; *c; c++) buf[at++] = *c;
    if (digits == 0) {
        memcpy(buf + at, ip, ilen);
        at += ilen;
    } else if (ilen > (size_t)digits) {
        size_t head = ilen - (size_t)digits;
        memcpy(buf + at, ip, head);
        at += head;
        buf[at++] = '.';
        memcpy(buf + at, ip + head, (size_t)digits);
        at += (size_t)digits;
    } else {
        buf[at++] = '0';
        buf[at++] = '.';
        for (size_t z = ilen; z < (size_t)digits; z++) buf[at++] = '0';
        memcpy(buf + at, ip, ilen);
        at += ilen;
    }
    buf[at] = 0;
    return at;
}

// printf writes an exponent as at least two digits ("e+04"), the reference
// writes it as it is ("e+4"), so the padding is dropped after the fact.
// glibc's printf rounds half to even, and its long-double path cannot see a
// half at the seventeenth digit, so the rounding these formatters need is done
// on the exact decimal expansion: `(2.5).toPrecision(1)` is "3" here as it is
// in the reference, and a value whose expansion ends ...6606 3 keeps ...6606.
//
// `digits` holds the value's digits with no point, `len` of them, and `keep` is
// where it is cut. A carry out of the top grows the integer part by one, which
// is what turns 9.99 into 10.0.
static void round_decimal_digits(char *digits, size_t *len, size_t *keep,
                                 size_t *int_len) {
    if (*keep >= *len || digits[*keep] < '5') return;
    size_t i = *keep;
    for (;;) {
        if (i == 0) {
            memmove(digits + 1, digits, *len);
            digits[0] = '1';
            (*len)++;
            (*int_len)++;
            return;
        }
        i--;
        if (digits[i] != '9') {
            digits[i]++;
            return;
        }
        digits[i] = '0';
    }
}

// `a` is not negative. `frac` digits after the point, rounded from the exact
// expansion. Returns the length written, or 0 when the buffer is too small.
static size_t fixed_digits_half_up(double a, int frac, char *out, size_t cap) {
    char tmp[768];
    int n = snprintf(tmp, sizeof tmp, "%.*f", frac + 30, a);
    if (n <= 0 || (size_t)n >= sizeof tmp) return 0;
    char digits[768];
    size_t len = 0;
    size_t int_len = 0;
    bool seen_point = false;
    for (int i = 0; i < n; i++) {
        if (tmp[i] == '.') {
            seen_point = true;
            int_len = len;
            continue;
        }
        digits[len++] = tmp[i];
    }
    if (!seen_point) int_len = len;
    size_t keep = int_len + (size_t)frac;
    round_decimal_digits(digits, &len, &keep, &int_len);
    size_t need = int_len + (frac > 0 ? (size_t)frac + 1 : 0) + 1;
    if (need > cap) return 0;
    size_t at = 0;
    memcpy(out + at, digits, int_len);
    at += int_len;
    if (frac > 0) {
        out[at++] = '.';
        memcpy(out + at, digits + int_len, (size_t)frac);
        at += frac;
    }
    out[at] = 0;
    return at;
}

// The same rounding for the exponential form: one digit before the point,
// `digits` after it, and the exponent written as it is ("1.23e+4").
static size_t exponential_digits_half_up(double a, int digits, char *out,
                                        size_t cap) {
    char tmp[768];
    int n = snprintf(tmp, sizeof tmp, "%.*e", digits + 30, a);
    if (n <= 0 || (size_t)n >= sizeof tmp) return 0;
    const char *e = strchr(tmp, 'e');
    if (!e) return 0;
    char sig[768];
    size_t sl = 0;
    for (const char *p = tmp; p < e; p++) {
        if (*p != '.') sig[sl++] = *p;
    }
    int exp10 = atoi(e + 1);
    size_t keep = (size_t)digits + 1;
    size_t int_len = 1;
    size_t len = sl;
    round_decimal_digits(sig, &len, &keep, &int_len);
    if (int_len > 1) {
        // 9.99 rounded to 10.0: one more in front of the point.
        exp10++;
        sl = len;
        memmove(sig + 1, sig + int_len - 1, sl - (int_len - 1));
        sl = sl - (int_len - 1) + 1;
    }
    if (sl < (size_t)digits + 1) {
        while (sl < (size_t)digits + 1) sig[sl++] = '0';
    }
    size_t at = 0;
    if ((size_t)digits + 7 > cap) return 0;
    out[at++] = sig[0];
    if (digits > 0) {
        out[at++] = '.';
        memcpy(out + at, sig + 1, (size_t)digits);
        at += (size_t)digits;
    }
    out[at++] = 'e';
    int w = snprintf(out + at, cap - at, "%+d", exp10);
    if (w <= 0) return 0;
    at += (size_t)w;
    out[at] = 0;
    return at;
}

// A digits argument outside the range the reference accepts. This used to be
// clamped instead of refused: `(1).toFixed(101)` printed 101 decimals and
// `(1).toFixed(-1)` printed "1", so a computed precision that went out of range
// silently produced a different spelling of the number rather than the error a
// caller can catch. The reference's own text per method, because the three do
// not say it the same way.
static __attribute__((noinline)) Value digits_range_error(const char *why) {
    tandem_throw(tandem_error_new(why));
    return V_UNDEF;
}

static size_t compact_exponent(char *buf) {
    char *e = strchr(buf, 'e');
    if (!e) return strlen(buf);
    char *digits = e + 1;
    if (*digits == '+' || *digits == '-') digits++;
    char *first = digits;
    while (*first == '0' && first[1] != 0) first++;
    if (first != digits) memmove(digits, first, strlen(first) + 1);
    return strlen(buf);
}

// The radix `toString` cannot answer in. The reference refuses one outside 2..36
// rather than printing the value in base ten, which is what a program that
// passed a computed radix was getting: `(5).toString(myRadix)` answered "5" for
// every wrong radix, so the mistake showed up as a wrong answer instead of an
// error. Cold text, kept out of the switch beside it.
static __attribute__((noinline)) Value num_radix_error(void) {
    tandem_throw(tandem_error_new(
        "RangeError: toString() radix argument must be between 2 and 36"));
    return V_UNDEF;
}

// `toExponential()` with no digit count answers the shortest spelling of the
// value in exponent form -- `(1.234567).toExponential()` is "1.234567e+0", not
// six digits, and `(0.0001).toExponential()` is "1e-4" -- while Tandem answered
// six digits whatever the value needed. The digits come from the same shortest
// formatter `toString` uses, re-spelled with the point after the first digit, so
// the two agree digit for digit and neither invents a representation.
static __attribute__((noinline)) Value shortest_exponential(double d, char *buf,
                                                            size_t cap) {
    char tmp[64];
    tandem_format_double(d, tmp, sizeof tmp);
    if (!(d == d) || d == (double)INFINITY || d == -(double)INFINITY) {
        snprintf(buf, cap, "%s", tmp);
        return tandem_str_new(buf, strlen(buf));
    }
    size_t i = 0;
    bool negative = false;
    if (tmp[0] == '-') {
        negative = true;
        i = 1;
    }
    int written_exp = 0;
    char digits[32];
    size_t ndig = 0;
    size_t point = 0;  // digits before the point, counted in `digits`
    bool after_point = false;
    for (; tmp[i]; i++) {
        char c = tmp[i];
        if (c == '.') {
            after_point = true;
            point = ndig;
            continue;
        }
        if (c == 'e' || c == 'E') {
            written_exp = atoi(tmp + i + 1);
            break;
        }
        if (c >= '0' && c <= '9' && ndig + 1 < sizeof digits) digits[ndig++] = c;
    }
    if (!after_point) point = ndig;
    // Leading zeros are not significant: `0.0001` is one digit and exponent -4.
    size_t lead = 0;
    while (lead + 1 < ndig && digits[lead] == '0') {
        lead++;
        point--;
    }
    memmove(digits, digits + lead, ndig - lead);
    ndig -= lead;
    while (ndig > 1 && digits[ndig - 1] == '0') ndig--;
    int exp = written_exp + (int)point - 1;
    size_t at = 0;
    if (negative) buf[at++] = '-';
    buf[at++] = digits[0];
    if (ndig > 1) {
        buf[at++] = '.';
        memcpy(buf + at, digits + 1, ndig - 1);
        at += ndig - 1;
    }
    buf[at++] = 'e';
    buf[at++] = exp < 0 ? '-' : '+';
    if (exp < 0) exp = -exp;
    char num[8];
    size_t n = 0;
    do {
        num[n++] = (char)('0' + exp % 10);
        exp /= 10;
    } while (exp);
    while (n) buf[at++] = num[--n];
    buf[at] = 0;
    return tandem_str_new(buf, at);
}

Value tandem_num_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                        Value a2, Value a3, Value a4, Value a5) {
    double d = is_num(self) ? to_double(self)
                            : tandem_to_number(self, "a number method", 0, 0);
    char buf[512];
    switch (id) {
        case M_NUM_VALUEOF:
            // A number is its own primitive form: this is the door a caller
            // uses when it does not know what kind of value it was handed.
            return from_double(d);
        case M_NUM_TOFIXED: {
            double digits = argc >= 1 ? arg_number(a0, 0) : 0;
            double whole = trunc(digits);
            if (!(whole >= 0 && whole <= 100))
                return digits_range_error(
                    "RangeError: toFixed() digits argument must be between 0 and 100");
            int places = (int)whole;
            // A number at or past 1e21 has no fixed spelling to give, so the
            // reference hands back its own text, and a zero has no sign to
            // keep: `(-0).toFixed(1)` is "0.0", not "-0.0".
            if (fabs(d) >= 1e21) {
                tandem_format_double(d, buf, sizeof buf);
                return tandem_str_new(buf, strlen(buf));
            }
            if (d == 0) {
                snprintf(buf, sizeof buf, "%.*f", places, 0.0);
                return tandem_str_new(buf, strlen(buf));
            }
            char body[768];
            size_t written = fixed_digits_half_up(fabs(d), places, body,
                                                  sizeof body);
            if (!written) {
                snprintf(buf, sizeof buf, "%.*f", places, d);
                return tandem_str_new(buf, strlen(buf));
            }
            size_t at = 0;
            if (d < 0) buf[at++] = '-';
            memcpy(buf + at, body, written);
            at += written;
            return tandem_str_new(buf, at);
        }
        case M_NUM_TOSTRING: {
            double radix = argc >= 1 ? arg_number(a0, 10) : 10;
            // A radix is a whole number in the reference: 10.9 is ten, 36.9 is
            // thirty-six, and NaN counts as zero. Outside 2..36 there is no
            // answer to give, so the call throws instead of printing base ten.
            double whole = trunc(radix);
            if (!(whole >= 2 && whole <= 36)) return num_radix_error();
            int base = (int)whole;
            // A double is a binary number, so it ends in a power-of-two base: the
            // fraction of `(255.5).toString(16)` is exactly "ff.8". The integer
            // part of a double is exact too, up to 2^127, which is why the digits
            // are carried in 128 bits: `(1e21).toString(16)` is eighteen hex
            // digits and its last four are zeros, not an exponent.
            //
            // Two cases fall back to the base ten form, and both are the
            // reference's shortest-round-trip search rather than an expansion this
            // runtime can write out: a base that is not a power of two with a
            // fraction in it, whose expansion repeats, and a value past 2^53 in such
            // a base, where the exact expansion is longer than the shortest string
            // that reads back. `docs/reference-divergences.md` records the pair.
            bool power_of_two = (base & (base - 1)) == 0;
            double mag = fabs(d);
            if (base == 10 || mag >= 1.7014118346046923e38 ||
                (!power_of_two && (mag != floor(mag) || mag >= 9007199254740992.0))) {
                tandem_format_double(d, buf, sizeof buf);
                return tandem_str_new(buf, strlen(buf));
            }
            bool negative = d < 0;
            __int128 u = (__int128)floor(mag);
            char digits[160];
            int n = 0;
            if (u == 0) digits[n++] = '0';
            while (u > 0) {
                int digit = (int)(u % base);
                digits[n++] = (char)(digit < 10 ? '0' + digit : 'a' + digit - 10);
                u /= base;
            }
            int at = 0;
            if (negative) buf[at++] = '-';
            while (n) buf[at++] = digits[--n];
            double frac = mag - floor(mag);
            if (frac > 0) {
                buf[at++] = '.';
                while (frac > 0 && at < 120) {
                    frac *= (double)base;
                    int digit = (int)floor(frac);
                    if (digit >= base) digit = base - 1;
                    buf[at++] = (char)(digit < 10 ? '0' + digit : 'a' + digit - 10);
                    frac -= (double)digit;
                }
            }
            buf[at] = 0;
            return tandem_str_new(buf, (size_t)at);
        }
        case M_NUM_TOPRECISION: {
            // No argument at all is the reference's `toString` spelling and not
            // six digits: `(1.234567).toPrecision()` is "1.234567".
            if (argc < 1) {
                tandem_format_double(d, buf, sizeof buf);
                return tandem_str_new(buf, strlen(buf));
            }
            double p = arg_number(a0, 6);
            double pwhole = trunc(p);
            if (!(pwhole >= 1 && pwhole <= 100))
                return digits_range_error(
                    "RangeError: toPrecision() argument must be between 1 and 100");
            int prec = (int)pwhole;
            // A zero has no sign to print, negative or not: `(-0).toPrecision(2)`
            // is "0.0", the same rule `toFixed` follows below.
            if (d == 0) d = 0.0;
            // The form is decided by the exponent, and both forms keep every
            // significant digit: `(5).toPrecision(2)` is "5.0", which is the
            // trailing zero `%g` would have dropped.
            int exp10 = 0;
            if (d != 0) {
                char tmp[64];
                snprintf(tmp, sizeof tmp, "%.*e", prec - 1, d);
                const char *e = strchr(tmp, 'e');
                if (e) exp10 = atoi(e + 1);
            }
            char body[768];
            size_t written;
            if (d == 0 || (exp10 >= -6 && exp10 < prec)) {
                int decimals = prec - 1 - exp10;
                if (decimals < 0) decimals = 0;
                written = fixed_digits_half_up(fabs(d), decimals, body,
                                               sizeof body);
            } else {
                written = exponential_digits_half_up(fabs(d), prec - 1, body,
                                                     sizeof body);
            }
            if (!written) {
                snprintf(buf, sizeof buf, "%.*g", prec, d);
                return tandem_str_new(buf, strlen(buf));
            }
            size_t at = 0;
            if (d < 0) buf[at++] = '-';
            memcpy(buf + at, body, written);
            at += written;
            return tandem_str_new(buf, at);
        }
        case M_NUM_TOEXPONENTIAL: {
            // No digit count: the shortest spelling in exponent form, not six.
            if (argc < 1) return shortest_exponential(d, buf, sizeof buf);
            double digits = arg_number(a0, 6);
            double ewhole = trunc(digits);
            if (!(ewhole >= 0 && ewhole <= 100))
                return digits_range_error(
                    "RangeError: toExponential() argument must be between 0 and 100");
            digits = ewhole;
            if (d == 0) d = 0.0;
            char body[768];
            size_t written = exponential_digits_half_up(fabs(d), (int)digits,
                                                        body, sizeof body);
            if (!written) {
                snprintf(buf, sizeof buf, "%.*e", (int)digits, d);
                size_t len = compact_exponent(buf);
                return tandem_str_new(buf, len);
            }
            size_t at = 0;
            if (d < 0) buf[at++] = '-';
            memcpy(buf + at, body, written);
            at += written;
            return tandem_str_new(buf, at);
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
    if (id == M_BOOL_VALUEOF) return self;
    tandem_panic("Type error: unknown boolean method", 0, 0);
    return V_UNDEF;
}

// ---- array methods ------------------------------------------------------

// flat's one rule: an element that is itself an array is spread, one level per
// count of depth, and anything else is copied as it stands. A depth below one
// spreads nothing, which is what the reference answers for flat(0) and for a
// negative depth.
static int flat_into_depth = 0;

static void flat_into(Value out, Arr *arr, long depth) {
    if (flat_into_depth >= 256) {
        tandem_panic("Range error: array nests too deeply to flatten", 0, 0);
        return;
    }
    flat_into_depth++;
    for (uint32_t i = 0; i < arr->len; i++) {
        Value item = arr->data[i];
        if (depth > 0 && is_ptr(item) && ((Obj *)to_ptr(item))->tag == T_ARR) {
            flat_into(out, as_arr(item), depth - 1);
        } else {
            tandem_array_push(out, item);
        }
    }
    flat_into_depth--;
}

// A sort over an array of strings is by far the common shape: listings, sort
// command runs, grouping by name. Going through the generic path converts
// each side of every comparison back to a Str and calls a comparator per
// pair, so this path copies the first eight bytes, the length and the value
// into a flat key array once and quicksorts the keys in place. Equal strings
// are indistinguishable, so the string-only path does not need the stability
// the generic merge keeps. Most comparisons decide on the packed first word;
// memcmp runs only when two keys share it. Small ranges close with insertion
// sort and an already ordered array returns before any sort.
typedef struct {
    uint64_t head;
    Value v;
    uint32_t len;
} SortKey;

static inline int sort_key_cmp(const SortKey *a, const SortKey *b) {
    if (a->head != b->head) return a->head < b->head ? -1 : 1;
    if (a->len <= 8 || b->len <= 8)
        return a->len == b->len ? 0 : (a->len < b->len ? -1 : 1);
    uint32_t n = a->len < b->len ? a->len : b->len;
    const char *pa = ((Str *)to_ptr(a->v))->data;
    const char *pb = ((Str *)to_ptr(b->v))->data;
    int c = memcmp(pa + 8, pb + 8, n - 8);
    if (c != 0) return c < 0 ? -1 : 1;
    return a->len == b->len ? 0 : (a->len < b->len ? -1 : 1);
}

#define SORT_STR_BLOCK 16

static void sort_keys_range(SortKey *keys, size_t lo, size_t hi) {
    while (hi - lo > SORT_STR_BLOCK) {
        size_t mid = lo + (hi - lo) / 2;
        if (sort_key_cmp(&keys[mid], &keys[lo]) < 0) {
            SortKey t = keys[mid]; keys[mid] = keys[lo]; keys[lo] = t;
        }
        if (sort_key_cmp(&keys[hi - 1], &keys[lo]) < 0) {
            SortKey t = keys[hi - 1]; keys[hi - 1] = keys[lo]; keys[lo] = t;
        }
        if (sort_key_cmp(&keys[hi - 1], &keys[mid]) < 0) {
            SortKey t = keys[hi - 1]; keys[hi - 1] = keys[mid]; keys[mid] = t;
        }
        SortKey pivot = keys[mid];
        size_t i = lo, j = hi - 1;
        for (;;) {
            while (sort_key_cmp(&keys[i], &pivot) < 0) i++;
            while (sort_key_cmp(&pivot, &keys[j]) < 0) j--;
            if (i >= j) break;
            SortKey t = keys[i]; keys[i] = keys[j]; keys[j] = t;
            i++;
            j--;
        }
        if (j + 1 - lo < hi - (j + 1)) {
            sort_keys_range(keys, lo, j + 1);
            lo = j + 1;
        } else {
            sort_keys_range(keys, j + 1, hi);
            hi = j + 1;
        }
    }
    for (size_t i = lo + 1; i < hi; i++) {
        SortKey k = keys[i];
        size_t j = i;
        while (j > lo && sort_key_cmp(&keys[j - 1], &k) > 0) {
            keys[j] = keys[j - 1];
            j--;
        }
        keys[j] = k;
    }
}

static void sort_str_keys(Value *data, size_t n) {
    SortKey *keys = (SortKey *)tandem_alloc(n * sizeof(SortKey));
    bool ordered = true;
    for (size_t i = 0; i < n; i++) {
        Value v = data[i];
        const char *p;
        uint32_t len;
        if (is_sstr(v)) {
            char sbuf[8];
            len = sstr_put_bytes(v, sbuf);
            uint64_t w = 0;
            memcpy(&w, sbuf, 8);
            keys[i].head = __builtin_bswap64(w);
            keys[i].v = v;
            keys[i].len = len;
        } else {
            Str *s = (Str *)to_ptr(v);
            p = s->data;
            len = s->len;
            uint64_t w = 0;
            uint32_t hn = len < 8 ? len : 8;
            memcpy(&w, p, hn);
            keys[i].head = __builtin_bswap64(w);
            keys[i].v = v;
            keys[i].len = len;
        }
        if (ordered && i > 0 && sort_key_cmp(&keys[i - 1], &keys[i]) > 0)
            ordered = false;
    }
    if (ordered) return;
    sort_keys_range(keys, 0, n);
    for (size_t i = 0; i < n; i++) data[i] = keys[i].v;
}

static void merge_sort(Value *data, Value *tmp, size_t n, Value cmp,
                       bool use_cmp) {
    if (n < 2) return;
    size_t mid = n / 2;
    merge_sort(data, tmp, mid, cmp, use_cmp);
    merge_sort(data + mid, tmp + mid, n - mid, cmp, use_cmp);
    // The comparator is called with the right-hand element first, so "the left
    // one is smaller" is a positive result. A tie has to keep the left element:
    // the merge is what makes the sort stable, and taking the right one on a
    // tie reverses every run of equal keys.
    size_t i = 0, j = mid, k = 0;
    while (i < mid && j < n) {
        bool take_left;
        if (use_cmp) {
            Value r = call2(cmp, data[j], data[i]);
            take_left = is_num(r) ? to_double(r) >= 0 : false;
        } else {
            take_left = tandem_str_cmp(tandem_str_from_value(data[j]),
                                       tandem_str_from_value(data[i])) >= 0;
        }
        tmp[k++] = take_left ? data[i++] : data[j++];
    }
    while (i < mid) tmp[k++] = data[i++];
    while (j < n) tmp[k++] = data[j++];
    memcpy(data, tmp, n * sizeof(Value));
}

// push and unshift are the two array methods declared to take any number of
// arguments. A call with more than six goes through the argv convention, so the
// six-slot body below cannot serve it; this takes the whole array instead and
// returns V_UNDEF when the method is not one of them.
// `s.concat(...)` takes any number of arguments, and the six slots cannot carry
// them, so a wider call arrives here with the whole argv instead of losing the
// tail. V_UNDEF means the method is not one of them.
Value tandem_str_method_many(uint32_t id, Value self, int argc, Value *argv) {
    if (id != M_STR_CONCAT) return V_UNDEF;
    Value out = self;
    for (int i = 0; i < argc; i++) out = tandem_str_concat(out, argv[i]);
    return out;
}

Value tandem_arr_method_many(uint32_t id, Value self, int argc, Value *argv) {
    Arr *arr = as_arr(self);
    switch (id) {
        case M_ARR_PUSH:
            for (int i = 0; i < argc; i++) tandem_array_push(self, argv[i]);
            return from_double((double)arr->len);
        case M_ARR_CONCAT: {
            long len = (long)arr->len;
            Value out = tandem_array_new((size_t)len + 8);
            for (long i = 0; i < len; i++) tandem_array_push(out, arr->data[i]);
            for (int i = 0; i < argc; i++) {
                if (is_ptr(argv[i]) && ((Obj *)to_ptr(argv[i]))->tag == T_ARR) {
                    Arr *other = as_arr(argv[i]);
                    for (uint32_t k = 0; k < other->len; k++)
                        tandem_array_push(out, other->data[k]);
                } else {
                    tandem_array_push(out, argv[i]);
                }
            }
            return out;
        }
        case M_ARR_UNSHIFT: {
            if (argc > 0) {
                long len = (long)arr->len;
                for (long i = len - 1; i >= 0; i--)
                    tandem_array_set(self, (double)(i + argc), arr->data[i]);
                for (int i = 0; i < argc; i++)
                    tandem_array_set(self, (double)i, argv[i]);
            }
            return from_double((double)arr->len);
        }
        default:
            return V_UNDEF;
    }
}

// Room for `need` more bytes of join, holding `at` already. The result's length
// is not known until the last piece is read, so the buffer doubles here instead
// of being measured first. Inlined because it sits in the loop that copies a
// piece, and a call there costs more than the test that keeps it out of the way:
// every local the copy loop keeps -- the buffer, the offset, the capacity --
// would otherwise live on the stack and be reloaded a piece.
//
// The buffer is usually the newest block in the arena, because a join of strings
// allocates nothing between pieces, and a block there extends where it stands:
// no copy, no second region to fault in. When something else was allocated
// since -- a piece that had to be converted, say -- the text moves into a
// doubled buffer instead.
// `ahead` is what the pieces already read say the pieces still to come will
// need -- zero when the caller has no answer, and the walk then just doubles.
// It is a guess, so it is capped: one long piece in front must not ask for the
// terabyte behind it, and asking for too much wastes a buffer while asking for
// too little only costs another grow.
static inline char *join_grow(Str **sp, char **buf, size_t *cap, size_t at,
                              size_t need, size_t ahead) {
    Str *s = *sp;
    size_t want = at + need;
    if (ahead && ahead < ((size_t)1 << 26)) want += ahead;
    // The pieces already read are the best evidence about the ones that are
    // left, so the growth aims at the size the current piece would give for the
    // rest of them: a join of long pieces then reaches its size in one step
    // instead of copying its way there, and a join of short pieces, whose first
    // piece is short too, is unaffected. A guess that large is capped, because
    // one long piece at the front must not ask for the terabyte behind it.
    size_t grown = *cap;
    while (grown < want) grown *= 2;
    size_t before = tdm_str_bytes((size_t)*cap);
    size_t after = tdm_str_bytes(grown);
    if (tandem_alloc_extend_tail(s->data, before, after)) {
        s->cap = (uint32_t)grown;
        *cap = grown;
        return s->data;
    }
    Str *bigger = tandem_str_alloc(grown);
    memcpy(bigger->data, *buf, at);
    *sp = bigger;
    *buf = bigger->data;
    *cap = grown;
    return *buf;
}

// The join, shared by Array#join and Array#toString: the separator defaults to
// a comma, and an element that is nullish is an empty field rather than the
// word (tandem_join_item).
//
// One pass. This used to measure the result first -- a walk over every piece to
// sum the lengths and decide the flag, then a walk that copied -- and the first
// walk is what the phase split in docs/optimization-register.md priced at 6.0
// instructions a piece. Each piece is now copied as it is read and the buffer
// grows by doubling when one does not fit, worth 6.4% on a join with a
// separator; on a null separator it only pays once the per-element test goes
// away, which is what the two loops at the top are for.
//
// An array whose every element is a string says so (BLOCK_KIND_STRINGS, kept by
// the array's write helpers), and for that array the copy loop needs no tag
// test per piece. That test is 5.0 a piece, and not because of the branch: a
// data-dependent `break` stops clang unrolling the loop. Everything else takes
// the general loop below, one element of it tested twice at worst and no piece
// read or converted twice.
//
// A piece that needs converting can allocate and can throw. The buffer's length
// stays zero until the last piece is in, so a collection inside a conversion
// finds an empty string rather than a half-built one, and a throwing conversion
// propagates with the same error and leaves the same reachable state as before:
// nothing, because the string the caller asked for was never built.
static Value array_join_with(Value self, Value sep_arg, int argc) {
    Arr *arr = as_arr(self);
    long len = (long)arr->len;
    const char *sep = ",";
    size_t sep_len = 1;
    // The separator's own bytes are part of the result, and its flag is the only
    // thing that says whether they are ASCII: a join of two ASCII pieces with a
    // separator that is not one used to answer a string claiming to be ASCII,
    // and then `.length` counted four bytes for "aéb" and `charCodeAt(1)`
    // answered 195 instead of 233.
    StrScratch sepst;
    Str *sep_str = NULL;
    if (argc >= 1 && sep_arg != V_UNDEF) {
        sep_str = str_scratch(tandem_str_from_value(sep_arg), &sepst);
        sep = sep_str->data;
        sep_len = sep_str->len;
    }
    // The separators are the only part of the result whose size is known before
    // any piece is read, and most pieces are a few bytes, so two a piece is the
    // guess. Nothing depends on it being right: a join of long pieces doubles a
    // few times and copies what it has, which is the walk it just stopped doing.
    size_t cap = len > 0 ? sep_len * (size_t)(len - 1) : 0;
    cap += (size_t)len * 2 + 16;
    Str *s = tandem_str_alloc(cap);
    char *buf = s->data;
    size_t at = 0;
    // A separator with no bytes says nothing about the result, and it is the one
    // a builder passes: an empty literal need not carry the flag, so the length
    // is asked first. A join with no argument at all has no separator object at
    // all -- the default comma is a literal here -- and asking that for its flags
    // is how this read a null pointer.
    bool ascii = sep_str == NULL || sep_len == 0 || (sep_str->cap & STR_ASCII) != 0;
    long i = 0;
    // Eight bytes of slack: a short piece moves as one 8-byte load and one
    // 8-byte store, and the store is allowed to run past the text it wrote.
    if (len > 0 && tandem_array_all_strings(self)) {
        if (sep_len == 0) {
            for (; i < len; i++) {
                Str *piece = str_view(arr->data[i]);
                size_t n = piece->len;
                if (at + n + 8 > cap)
                    buf = join_grow(&s, &buf, &cap, at, n + 8,
                                    i ? (at / (size_t)i) * (size_t)(len - i - 1) : 0);
                if (n <= 8) {
                    uint64_t word;
                    memcpy(&word, piece->data, sizeof word);
                    memcpy(buf + at, &word, sizeof word);
                } else {
                    memcpy(buf + at, piece->data, n);
                }
                at += n;
                ascii = ascii && (piece->cap & STR_ASCII) != 0;
            }
        } else {
            for (; i < len; i++) {
                Str *piece = str_view(arr->data[i]);
                size_t n = piece->len;
                size_t need = n + sep_len + 8;
                if (at + need > cap)
                    buf = join_grow(&s, &buf, &cap, at, need,
                                    i ? (at / (size_t)i) * (size_t)(len - i - 1) : 0);
                if (i) {
                    if (sep_len <= 8) {
                        uint64_t word;
                        memcpy(&word, sep, sizeof word);
                        memcpy(buf + at, &word, sizeof word);
                    } else {
                        memcpy(buf + at, sep, sep_len);
                    }
                    at += sep_len;
                }
                if (n <= 8) {
                    uint64_t word;
                    memcpy(&word, piece->data, sizeof word);
                    memcpy(buf + at, &word, sizeof word);
                } else {
                    memcpy(buf + at, piece->data, n);
                }
                at += n;
                ascii = ascii && (piece->cap & STR_ASCII) != 0;
            }
        }
    }
    for (; i < len; i++) {
        Value e = arr->data[i];
        Str *piece;
        if (is_str(e)) {
            piece = str_view(e);
        } else if (e == V_NULL || e == V_UNDEF) {
            piece = NULL;
        } else {
            piece = str_view(tandem_join_item(e));
        }
        size_t n = piece ? piece->len : 0;
        size_t add = n + (i && sep_len ? sep_len : 0);
        if (at + add + 8 > cap)
            buf = join_grow(&s, &buf, &cap, at, add + 8,
                            i ? (at / (size_t)i) * (size_t)(len - i - 1) : 0);
        if (i && sep_len) {
            if (sep_len <= 8) {
                uint64_t word;
                memcpy(&word, sep, sizeof word);
                memcpy(buf + at, &word, sizeof word);
            } else {
                memcpy(buf + at, sep, sep_len);
            }
            at += sep_len;
        }
        if (n) {
            if (n <= 8) {
                uint64_t word;
                memcpy(&word, piece->data, sizeof word);
                memcpy(buf + at, &word, sizeof word);
            } else {
                memcpy(buf + at, piece->data, n);
            }
            at += n;
        }
        if (piece) ascii = ascii && (piece->cap & STR_ASCII) != 0;
    }
    buf[at] = 0;
    s->len = (uint32_t)at;
    if (ascii || tandem_str_bytes_are_ascii(buf, at)) {
        s->cap |= STR_ASCII;
        s->cplen = (uint32_t)at;
    }
    return ptr_value(s);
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
            // into the pre-sized buffer instead of pushing one at a time. The
            // writes bypass the flag a join reads, so the buffer says it does
            // not know what it holds -- unless the receiver was all strings and
            // every result is one, which is the shape a map keeps.
            Value out = tandem_array_new((size_t)len);
            Arr *o = as_arr(out);
            bool strings = len > 0 &&
                tandem_array_all_strings(self);
            for (long i = 0; i < len; i++) {
                Value v = call3(a0, arr->data[i], from_double((double)i), self);
                if (strings && !is_str(v)) strings = false;
                o->data[i] = v;
            }
            o->len = (uint32_t)len;
            tandem_array_set_all_strings(out, strings);
            return out;
        }
        case M_ARR_FILTER: {
            Value out = tandem_array_new((size_t)len);
            Arr *o = as_arr(out);
            // A filter moves elements rather than writing new ones, so the
            // result is all strings exactly when the receiver was.
            bool strings = len > 0 && tandem_array_all_strings(self);
            uint32_t kept = 0;
            for (long i = 0; i < len; i++) {
                Value item = arr->data[i];
                Value keep = call3(a0, item, from_double((double)i), self);
                if (tandem_truthy(keep)) o->data[kept++] = item;
            }
            o->len = kept;
            tandem_array_set_all_strings(out, strings && kept > 0);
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
        case M_ARR_FINDINDEX: {
            for (long i = 0; i < len; i++) {
                Value item = arr->data[i];
                if (tandem_truthy(call3(a0, item, from_double((double)i), self)))
                    return from_double((double)i);
            }
            return from_double(-1);
        }
        case M_ARR_FINDLAST: {
            for (long i = len - 1; i >= 0; i--) {
                Value item = arr->data[i];
                if (tandem_truthy(call3(a0, item, from_double((double)i), self)))
                    return item;
            }
            return V_UNDEF;
        }
        case M_ARR_FINDLASTINDEX: {
            for (long i = len - 1; i >= 0; i--) {
                Value item = arr->data[i];
                if (tandem_truthy(call3(a0, item, from_double((double)i), self)))
                    return from_double((double)i);
            }
            return from_double(-1);
        }
        case M_ARR_REDUCERIGHT: {
            Value acc;
            long i = len - 1;
            if (argc >= 2) {
                acc = a1;
            } else {
                if (len == 0)
                    tandem_panic("Reduce of empty array with no initial value", 0,
                                 0);
                acc = arr->data[i];
                i--;
            }
            for (; i >= 0; i--)
                acc = call3(a0, acc, arr->data[i], self);
            return acc;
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
        case M_ARR_JOIN: return array_join_with(self, a0, argc);
        case M_ARR_INCLUDES: {
            long from = argc >= 2 ? array_search_start(a1, len) : 0;
            for (long i = from; i < len; i++)
                if (same_value_zero(arr->data[i], a0)) return V_TRUE;
            return V_FALSE;
        }
        case M_ARR_INDEXOF: {
            long from = argc >= 2 ? array_search_start(a1, len) : 0;
            for (long i = from; i < len; i++)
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
            bool use_cmp = argc >= 1 && a0 != V_UNDEF;
            if (!use_cmp) {
                bool all_str = true;
                for (uint32_t i = 0; i < arr->len; i++) {
                    if (!is_str(arr->data[i])) {
                        all_str = false;
                        break;
                    }
                }
                if (all_str) {
                    sort_str_keys(arr->data, (size_t)len);
                    return self;
                }
            }
            Value *tmp = (Value *)tandem_alloc((size_t)len * sizeof(Value));
            merge_sort(arr->data, tmp, (size_t)len, a0, use_cmp);
            return self;
        }
        // A sort and a reverse permute the slots, so the buffer keeps saying
        // whatever it said about its elements.
        case M_ARR_REVERSE: {
            for (long i = 0, j = len - 1; i < j; i++, j--) {
                Value t = arr->data[i];
                arr->data[i] = arr->data[j];
                arr->data[j] = t;
            }
            return self;
        }
        case M_ARR_AT: {
            // An index is read as an integer first, the way every index in the
            // reference is: NaN is zero and a fraction truncates toward zero. The
            // length was added before the truncation, so a negative fraction
            // landed one place left of the reference's answer -- at(-1.9) was the
            // second-to-last element and at(-0.5) was out of range.
            double d = arg_number(a0, 0);
            double i = (d != d) ? 0 : trunc(d);
            if (i < 0) i += (double)len;
            if (i < 0 || i >= (double)len) return V_UNDEF;
            return arr->data[(size_t)i];
        }
        case M_ARR_FLAT: {
            // flat(depth): one level when no depth is given, every level for
            // Infinity, nothing for zero or a negative. The depth was ignored
            // before this: flat answered one level whatever it was asked for,
            // so flat(0) flattened where it should have copied and flat(2) left
            // a level nested.
            double d = (argc >= 1 && a0 != V_UNDEF) ? arg_number(a0, 1) : 1.0;
            long depth;
            if (d != d) depth = 0;
            else if (d >= 1e18) depth = 0x7fffffffL;
            else depth = (long)d;
            Value out = tandem_array_new((size_t)len);
            flat_into(out, arr, depth);
            return out;
        }
        case M_ARR_FILL: {
            // fill(value, start, end): both ends take slice-style indices and
            // clamp, so a negative start counts from the end and a start past
            // the end writes nothing.
            long start = argc >= 2 ? clamp_index(arg_number(a1, 0), len) : 0;
            long end =
                argc >= 3 ? clamp_index(arg_number(a2, (double)len), len) : len;
            tandem_array_note_write(self, a0);
            for (long i = start; i < end; i++) arr->data[i] = a0;
            return self;
        }
        case M_ARR_FLATMAP: {
            // One level of flattening, like `flat`: an array result spreads,
            // any other result is a single element.
            Value out = tandem_array_new((size_t)len);
            for (long i = 0; i < len; i++) {
                Value r = call3(a0, arr->data[i], from_double((double)i), self);
                if (is_ptr(r) && ((Obj *)to_ptr(r))->tag == T_ARR) {
                    Arr *inner = as_arr(r);
                    for (uint32_t k = 0; k < inner->len; k++)
                        tandem_array_push(out, inner->data[k]);
                } else {
                    tandem_array_push(out, r);
                }
            }
            return out;
        }
        case M_ARR_SPLICE: {
            long start = (long)to_double(a0);
            if (start < 0) start += len;
            if (start < 0) start = 0;
            if (start > len) start = len;
            // The argument count decides, not the value: splice() and
            // toSpliced() with no arguments delete nothing, a lone start
            // deletes from there to the end, and an explicit undefined
            // deleteCount is zero. Reading argc >= 2 alone emptied the array
            // that an argument-less splice() was meant to leave alone.
            long del;
            if (argc == 0) del = 0;
            else if (argc >= 2 && a1 != V_UNDEF) del = (long)to_double(a1);
            else if (argc >= 2) del = 0;
            else del = len - start;
            if (del < 0) del = 0;
            if (start + del > len) del = len - start;
            long ins = argc > 2 ? (argc - 2 < 4 ? argc - 2 : 4) : 0;

            Value removed = tandem_array_new((size_t)del);
            Arr *rm = as_arr(removed);
            // The removed elements are a subset of the receiver's, so they are
            // all strings exactly when it was.
            bool removed_strings = del > 0 && tandem_array_all_strings(self);
            for (long i = 0; i < del; i++) rm->data[i] = arr->data[start + i];
            rm->len = (uint32_t)del;
            tandem_array_set_all_strings(removed, removed_strings);

            // Grow to the final length first, then move slots and write the
            // inserted ones directly: nothing allocates after this point, so a
            // collection cannot land between the moves and lose an element.
            long tail = len - (start + del);
            long newlen = len - del + ins;
            tandem_array_reserve(self, (size_t)newlen);
            if (ins != del)
                memmove(arr->data + start + ins, arr->data + start + del,
                        (size_t)tail * sizeof(Value));
            for (long i = 0; i < ins; i++) tandem_array_note_write(self, a[i + 2]);
            for (long i = 0; i < ins; i++) arr->data[start + i] = a[i + 2];
            arr->len = (uint32_t)newlen;
            return removed;
        }
        case M_ARR_LASTINDEXOF: {
            // The indexOf arm read backwards: fromIndex counts from the end when
            // it is negative, and past the last element clamps to it.
            long from = len - 1;
            if (argc >= 2) {
                double d = arg_number(a1, (double)(len - 1));
                // ToIntegerOrInfinity: NaN is +0, so the search starts there
                // and goes backwards to nothing but index zero.
                if (d != d) d = 0;
                if (d < 0) {
                    from = (long)d + len;
                    if (from < 0) return from_double(-1);
                } else {
                    from = (long)d < len - 1 ? (long)d : len - 1;
                }
            }
            for (long i = from; i >= 0; i--)
                if (tandem_strict_eq(arr->data[i], a0))
                    return from_double((double)i);
            return from_double(-1);
        }
        case M_ARR_TOLOCALESTRING:
        case M_ARR_TOSTRING: {
            // Array.prototype.toString is the join: an empty array is the empty
            // string, and a nullish element is an empty field.
            return array_join_with(self, V_UNDEF, 0);
        }
        case M_ARR_TOREVERSED: {
            Value out = tandem_array_new((size_t)len);
            for (long i = len - 1; i >= 0; i--) tandem_array_push(out, arr->data[i]);
            return out;
        }
        case M_ARR_TOSORTED: {
            Value out = tandem_array_new((size_t)len);
            for (long i = 0; i < len; i++) tandem_array_push(out, arr->data[i]);
            Arr *o = as_arr(out);
            if (o->len >= 2) {
                Value *tmp =
                    (Value *)tandem_alloc((size_t)o->len * sizeof(Value));
                merge_sort(o->data, tmp, (size_t)o->len, a0,
                           argc >= 1 && a0 != V_UNDEF);
            }
            return out;
        }
        case M_ARR_TOSPLICED: {
            // No argument means start at zero with nothing deleted from the
            // front, which for an empty deleteCount is the array itself.
            double first =
                argc >= 1 && a0 != V_UNDEF
                    ? tandem_to_number(a0, "toSpliced", 0, 0)
                    : 0;
            if (first != first) first = 0;
            long start = (long)first;
            if (start < 0) start += len;
            if (start < 0) start = 0;
            if (start > len) start = len;
            // The argument count decides, not the value: splice() and
            // toSpliced() with no arguments delete nothing, a lone start
            // deletes from there to the end, and an explicit undefined
            // deleteCount is zero. Reading argc >= 2 alone emptied the array
            // that an argument-less splice() was meant to leave alone.
            long del;
            if (argc == 0) del = 0;
            else if (argc >= 2 && a1 != V_UNDEF) del = (long)to_double(a1);
            else if (argc >= 2) del = 0;
            else del = len - start;
            if (del < 0) del = 0;
            if (start + del > len) del = len - start;
            long ins = argc > 2 ? (argc - 2 < 4 ? argc - 2 : 4) : 0;

            Value out = tandem_array_new((size_t)(len - del + ins));
            for (long i = 0; i < start; i++) tandem_array_push(out, arr->data[i]);
            for (long i = 0; i < ins; i++) tandem_array_push(out, a[i + 2]);
            for (long i = start + del; i < len; i++)
                tandem_array_push(out, arr->data[i]);
            return out;
        }
        case M_ARR_WITH: {
            // One element replaced in a copy, with the index going through the
            // same negative arithmetic as at(), and a RangeError rather than an
            // undefined where there is no element to replace.
            double d = arg_number(a0, 0);
            double given = d;
            if (d != d) d = 0; // ToIntegerOrInfinity: NaN is +0, not an error
            long i = (long)d;
            if (i < 0) i += len;
            if (i < 0 || i >= len) {
                // The reference's text, spacing and all: "Invalid index : 3",
                // with the index as it was written rather than normalised.
                char why[96];
                snprintf(why, sizeof why, "RangeError: Invalid index : %g",
                         given);
                tandem_throw(tandem_error_new(why));
                return V_UNDEF;
            }
            Value out = tandem_array_new((size_t)len);
            for (long k = 0; k < len; k++)
                tandem_array_push(out, k == i ? a1 : arr->data[k]);
            return out;
        }
        case M_ARR_COPYWITHIN: {
            long to = (long)to_double(a0);
            long from = argc >= 2 ? (long)to_double(a1) : 0;
            long end = argc >= 3 && a2 != V_UNDEF ? (long)to_double(a2) : len;
            if (to < 0) to += len;
            if (from < 0) from += len;
            if (end < 0) end += len;
            if (to < 0) to = 0;
            if (from < 0) from = 0;
            if (end > len) end = len;
            if (to > len) to = len;
            long count = end - from;
            if (count > len - to) count = len - to;
            if (count > 0) memmove(arr->data + to, arr->data + from,
                                   (size_t)count * sizeof(Value));
            return self;
        }
        default:
            tandem_panic("Type error: unknown array method", 0, 0);
            return V_UNDEF;
    }
}

// ---- host objects -------------------------------------------------------

static Str *str_arg(Value v) { return str_view(tandem_str_from_value(v)); }

// A cost `crypto.pbkdf2` cannot honour is raised, not clamped, and it is thrown
// rather than panicked so a caller can catch it: a stored hash that was weaker
// than its parameter said is the failure this exists to prevent, and a program
// that wants to fall back to a different cost needs to see it.
static __attribute__((noinline)) Value crypto_range_error(const char *why) {
    tandem_throw(tandem_error_new(why));
    return V_UNDEF;
}

// The crypto calls that take their input as a string require one. `str_arg`
// converts whatever it is handed, so a missing message became the nine
// characters `undefined` and `crypto.hmac("sha256", key)` answered a digest of
// the word -- a digest that verifies, because it is a real digest of real text.
// That is worse than a panic: the caller's own check of its output passes.
//
// The throw marks the exception and returns, so every caller returns here at
// once: letting the call carry on with a stand-in value would reach the length
// checks below it and panic instead of raising, and a panic cannot be caught.
static __attribute__((noinline)) Value crypto_string_error(const char *what,
                                                           const char *which, Value got) {
    char buf[220];
    snprintf(buf, sizeof buf, "TypeError: %s expects a string for the %s but got %s", what,
             which, tandem_value_type_name(got));
    tandem_throw(tandem_error_new(buf));
    return V_UNDEF;
}

// setFips records the request; nothing in this build changes with it.
static bool crypto_fips_requested;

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

// The replacer a stringify call was given, or two undefined values for none.
// A function is called for each member with its key and value; an array of keys
// names the members to keep, in the order the array gives them.
typedef struct {
    Value fn;
    Value keys;
} JsonReplacer;

typedef struct {
    const char *name;
    Value val;
} JsonMember;

// The spacer a stringify call was given: the text one nesting level indents by,
// or an empty one for the compact form. The reference takes ten characters of a
// string spacer at most and ignores anything that is not a number or a string.
typedef struct {
    const char *unit;
    size_t len;
} JsonSpacer;

// The two other callers of json_write -- the object printer and a log line --
// ask for no replacer and no spacer.
static const JsonReplacer JSON_NO_REPLACER = {V_UNDEF, V_UNDEF};
static const JsonSpacer JSON_NO_SPACER = {"", 0};

// The replacer applied to one member: a function is called with the member's
// key -- the empty string at the root -- and its value, and answers what to
// write instead. No replacer answers the value itself.
static Value json_replaced(const JsonReplacer *rep, const char *key, Value v) {
    if (rep->fn == V_UNDEF) return v;
    Value args[2] = {tandem_str_new(key, strlen(key)), v};
    return tandem_call(rep->fn, 2, args, 0, 0);
}

static bool json_name_taken(const JsonMember *out, uint32_t count, const char *name) {
    for (uint32_t i = 0; i < count; i++)
        if (!strcmp(out[i].name, name)) return true;
    return false;
}

static uint32_t json_object_members(ObjMap *m, const JsonReplacer *rep,
                                    JsonMember *out, uint32_t cap) {
    if (!is_arr(rep->keys)) {
        uint32_t *order = m->len ? (uint32_t *)malloc((size_t)m->len * sizeof(uint32_t))
                                 : NULL;
        uint32_t n = order ? tandem_objmap_order(m, order) : 0;
        uint32_t count = 0;
        for (uint32_t j = 0; j < m->len && count < cap; j++) {
            uint32_t i = j < n ? order[j] : j;
            out[count].name = m->keys[i];
            out[count].val = m->vals[i];
            count++;
        }
        free(order);
        return count;
    }
    Value obj = ptr_value(m);
    Arr *list = as_arr(rep->keys);
    uint32_t count = 0;
    for (uint32_t j = 0; j < list->len && count < cap; j++) {
        if (!is_str(list->data[j])) continue;
        const char *name = str_view(list->data[j])->data;
        if (json_name_taken(out, count, name)) continue;
        if (!tandem_objmap_has(obj, name)) continue;
        out[count].name = name;
        out[count].val = tandem_objmap_get(obj, name, 0, 0);
        count++;
    }
    return count;
}

static uint32_t json_instance_members(Inst *inst, Class *c, const JsonReplacer *rep,
                                      JsonMember *out, uint32_t cap) {
    if (!is_arr(rep->keys)) {
        uint32_t count = 0;
        for (uint32_t i = 0; i < c->nfields && count < cap; i++) {
            out[count].name = c->fields[i];
            out[count].val = inst->fields[i];
            count++;
        }
        return count;
    }
    Arr *list = as_arr(rep->keys);
    uint32_t count = 0;
    for (uint32_t j = 0; j < list->len && count < cap; j++) {
        if (!is_str(list->data[j])) continue;
        const char *name = str_view(list->data[j])->data;
        if (json_name_taken(out, count, name)) continue;
        for (uint32_t i = 0; i < c->nfields; i++) {
            if (strcmp(c->fields[i], name)) continue;
            out[count].name = c->fields[i];
            out[count].val = inst->fields[i];
            count++;
            break;
        }
    }
    return count;
}

static void json_write(Value v, const JsonReplacer *rep, const JsonSpacer *sp,
                       char **out, size_t *len, size_t *cap, bool *ok, int depth);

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

// Escapes a string's body for JSON, without the surrounding quotes. RFC 8259
// makes exactly two characters mandatory -- `"` and `\` -- and requires the
// control characters U+0000 to U+001F to be escaped; everything else, including
// every non-ASCII character, is written as it stands. Before this, a newline and
// a tab went out raw, the escape set was partial, and a `\u` escape on the way
// in was dropped for a `?`, so the round trip through Tandem hid all of it.
static void json_escape_str(char **out, size_t *len, size_t *cap, const char *s,
                            size_t n) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"': json_buf(out, len, cap, "\\\"", 2); break;
            case '\\': json_buf(out, len, cap, "\\\\", 2); break;
            case '\b': json_buf(out, len, cap, "\\b", 2); break;
            case '\f': json_buf(out, len, cap, "\\f", 2); break;
            case '\n': json_buf(out, len, cap, "\\n", 2); break;
            case '\r': json_buf(out, len, cap, "\\r", 2); break;
            case '\t': json_buf(out, len, cap, "\\t", 2); break;
            default:
                if (c < 0x20) {
                    char esc[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 0x0f]};
                    json_buf(out, len, cap, esc, 6);
                } else {
                    json_buf(out, len, cap, (const char *)&c, 1);
                }
        }
    }
}

// A line break and the indentation for a nesting level, or nothing at all when
// the caller asked for the compact form.
// The reviver JSON.parse was given walks the parsed value bottom-up and answers
// what to keep: a member it answers undefined for is dropped, and a member it
// answers another value for is that value. Without it the second argument was
// read and discarded, so a caller that asked for a transform received the text
// as written -- a wrong value rather than a missing name.
static Value json_revive_value(Value v, Value key, Value fn, uint32_t depth);

static Value json_revive_children(Value v, Value fn, uint32_t depth) {
    if (is_arr(v)) {
        Arr *a = as_arr(v);
        Value out = tandem_array_new(a->len ? a->len : 4);
        for (uint32_t i = 0; i < a->len; i++) {
            char index[16];
            snprintf(index, sizeof index, "%u", i);
            Value item = json_revive_value(a->data[i], tandem_str_new(index, strlen(index)),
                                           fn, depth + 1);
            tandem_array_push(out, item);
        }
        return out;
    }
    if (is_objmap(v)) {
        ObjMap *m = (ObjMap *)to_ptr(v);
        uint32_t *order = m->len ? (uint32_t *)malloc((size_t)m->len *
                                                      sizeof(uint32_t))
                                 : NULL;
        uint32_t n = order ? tandem_objmap_order(m, order) : 0;
        Value out = tandem_objmap_new();
        for (uint32_t j = 0; j < m->len; j++) {
            uint32_t i = j < n ? order[j] : j;
            Value item = json_revive_value(m->vals[i],
                                           tandem_str_new(m->keys[i], strlen(m->keys[i])),
                                           fn, depth + 1);
            if (item == V_UNDEF) continue;
            tandem_objmap_set(out, m->keys[i], item);
        }
        free(order);
        return out;
    }
    return v;
}

static Value json_revive_value(Value v, Value key, Value fn, uint32_t depth) {
    Value children = json_revive_children(v, fn, depth);
    Value args[2] = {key, children};
    return tandem_call(fn, 2, args, 0, 0);
}

static void json_break(char **out, size_t *len, size_t *cap, const JsonSpacer *sp,
                       int depth) {
    if (!sp->len) return;
    json_buf(out, len, cap, "\n", 1);
    for (int d = 0; d < depth; d++) json_buf(out, len, cap, sp->unit, sp->len);
}

// A value JSON has no form for: `undefined`, a function, a bound method, or a
// class. JavaScript *skips* such a member in an object and writes `null` for it
// in an array, because a hole is not a shorter array. Treating either one as a
// failure of the whole walk -- which is what this did -- makes a config object
// with one optional field unset stringify to `undefined`, and a request body
// built from it sends nothing at all.
static bool json_omitted(Value v) {
    if (is_imm(v)) return imm_code(v) == 3; // undefined
    if (!is_ptr(v)) return false;
    uint32_t tag = ((Obj *)to_ptr(v))->tag;
    return tag == T_FN || tag == T_BOUND || tag == T_MBOUND || tag == T_CLASS ||
           tag == T_PARTIAL;
}

static bool json_callable(Value v) {
    if (!is_ptr(v)) return false;
    uint32_t tag = ((Obj *)to_ptr(v))->tag;
    return tag == T_FN || tag == T_BOUND || tag == T_MBOUND || tag == T_PARTIAL;
}

static void json_write(Value v, const JsonReplacer *rep, const JsonSpacer *sp,
                       char **out, size_t *len, size_t *cap, bool *ok, int depth) {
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
    if (is_sstr(v)) {
        char sb[8];
        uint32_t n = sstr_put_bytes(v, sb);
        json_buf(out, len, cap, "\"", 1);
        json_escape_str(out, len, cap, sb, n);
        json_buf(out, len, cap, "\"", 1);
        return;
    }
    Obj *o = (Obj *)to_ptr(v);
    if (o->tag == T_STR) {
        Str *s = (Str *)o;
        json_buf(out, len, cap, "\"", 1);
        json_escape_str(out, len, cap, s->data, s->len);
        json_buf(out, len, cap, "\"", 1);
        return;
    }
    // A value that names its own JSON form is asked for it before any of its
    // fields are written, as the reference asks `toJSON`. That is every value
    // that can carry a member -- an instance or a plain object -- not only an
    // instance: a request body built from object literals is where a program is
    // likeliest to put one, and it used to write the fields instead. An array
    // has no member table here, so it is left alone.
    // The depth guard stops a `toJSON` that answers the value it was given.
    if (depth < 64 && (o->tag == T_INST || o->tag == T_OBJMAP)) {
        Value hook = tandem_member_get_optional(v, "toJSON", 0, 0);
        if (json_callable(hook)) {
            Value text = tandem_call(hook, 0, NULL, 0, 0);
            if (tandem_exception_flag) {
                *ok = false;
                return;
            }
            json_write(text, rep, sp, out, len, cap, ok, depth + 1);
            return;
        }
    }
    if (o->tag == T_ARR) {
        Arr *arr = (Arr *)o;
        json_buf(out, len, cap, "[", 1);
        for (uint32_t i = 0; i < arr->len; i++) {
            char index[16];
            snprintf(index, sizeof index, "%u", i);
            if (i) json_buf(out, len, cap, ",", 1);
            json_break(out, len, cap, sp, depth + 1);
            Value item = json_replaced(rep, index, arr->data[i]);
            if (tandem_exception_flag) {
                *ok = false;
                return;
            }
            if (json_omitted(item))
                json_buf(out, len, cap, "null", 4);
            else
                json_write(item, rep, sp, out, len, cap, ok, depth + 1);
            if (!*ok) return;
        }
        if (arr->len) json_break(out, len, cap, sp, depth);
        json_buf(out, len, cap, "]", 1);
        return;
    }
    if (o->tag == T_REGEX) {
        json_buf(out, len, cap, "{}", 2);
        return;
    }
    // A Map or a Set has no own enumerable properties in the reference, so its
    // JSON form is an empty object -- as an array element it is `{}`, not
    // `undefined`. The storage tag answered undefined, which also made a whole
    // document vanish when one stood at the root.
    if (o->tag == T_MAP) {
        json_buf(out, len, cap, "{}", 2);
        return;
    }
    if (o->tag == T_OBJMAP) {
        ObjMap *m = (ObjMap *)o;
        uint32_t room = is_arr(rep->keys) ? as_arr(rep->keys)->len : m->len;
        JsonMember *members =
            (JsonMember *)malloc((room ? room : 1) * sizeof(JsonMember));
        uint32_t count = json_object_members(m, rep, members, room ? room : 1);
        json_buf(out, len, cap, "{", 1);
        bool first = true;
        for (uint32_t i = 0; i < count; i++) {
            Value member = json_replaced(rep, members[i].name, members[i].val);
            if (tandem_exception_flag) {
                *ok = false;
                break;
            }
            if (json_omitted(member)) continue;
            if (!first) json_buf(out, len, cap, ",", 1);
            first = false;
            json_break(out, len, cap, sp, depth + 1);
            json_buf(out, len, cap, "\"", 1);
            json_escape_str(out, len, cap, members[i].name, strlen(members[i].name));
            json_buf(out, len, cap, sp->len ? "\": " : "\":", sp->len ? 3 : 2);
            json_write(member, rep, sp, out, len, cap, ok, depth + 1);
            if (!*ok) break;
        }
        free(members);
        if (!*ok) return;
        if (!first) json_break(out, len, cap, sp, depth);
        json_buf(out, len, cap, "}", 1);
        return;
    }
    // A value that names its own JSON form is asked for it, as the
    // reference asks toJSON: a Date answers its ISO text rather than the
    // fields of the object it is. The depth guard stops a toJSON that
    // answers the value it was given from looping.
    if (o->tag == T_INST) {
        Inst *inst = (Inst *)o;
        // A Map and a Set keep their entries in a field of the object -- `__data`
        // -- and the reference writes neither: they have no own enumerable
        // properties, so their JSON form is an empty object. Writing the field
        // instead made a document read `{"__data":{}}`, and made a Map at the
        // root make the whole answer undefined.
        if (inst->klass == tandem_Map_class || inst->klass == tandem_Set_class) {
            json_buf(out, len, cap, "{}", 2);
            return;
        }
        Class *c = as_class(inst->klass);
        uint32_t room = is_arr(rep->keys) ? as_arr(rep->keys)->len : c->nfields;
        JsonMember *members =
            (JsonMember *)malloc((room ? room : 1) * sizeof(JsonMember));
        uint32_t count = json_instance_members(inst, c, rep, members, room ? room : 1);
        json_buf(out, len, cap, "{", 1);
        bool first = true;
        for (uint32_t i = 0; i < count; i++) {
            Value member = json_replaced(rep, members[i].name, members[i].val);
            if (tandem_exception_flag) {
                free(members);
                *ok = false;
                return;
            }
            if (json_omitted(member)) continue;
            if (!first) json_buf(out, len, cap, ",", 1);
            first = false;
            json_break(out, len, cap, sp, depth + 1);
            json_buf(out, len, cap, "\"", 1);
            json_escape_str(out, len, cap, members[i].name, strlen(members[i].name));
            json_buf(out, len, cap, sp->len ? "\": " : "\":", sp->len ? 3 : 2);
            json_write(member, rep, sp, out, len, cap, ok, depth + 1);
            if (!*ok) {
                free(members);
                return;
            }
        }
        free(members);
        if (!first) json_break(out, len, cap, sp, depth);
        json_buf(out, len, cap, "}", 1);
        return;
    }
    *ok = false;
}

typedef struct {
    const char *p;
    const char *start; // so a failure can say where in the text it happened
    int depth;
} JsonParser;

#define JSON_MAX_DEPTH 512

// A JSON failure with a position. JSON.parse throws where the text stopped
// being JSON, as JavaScript does, so a malformed config can be caught and
// reported with the line and column that broke it. Throwing only parks the
// exception, so every caller returns at once and the parser stops reading.
static void json_fail(const JsonParser *jp, const char *what) {
    size_t offset = (size_t)(jp->p - jp->start);
    size_t line = 1, column = 1;
    for (size_t i = 0; i < offset; i++) {
        if (jp->start[i] == '\n') {
            line++;
            column = 1;
        } else {
            column++;
        }
    }
    char buf[256];
    snprintf(buf, sizeof buf,
             "SyntaxError: JSON.parse: %s at line %zu, column %zu (offset %zu)",
             what, line, column, offset);
    tandem_throw(tandem_error_new(buf));
}

static void json_skip(JsonParser *jp) {
    while (*jp->p == ' ' || *jp->p == '\t' || *jp->p == '\n' || *jp->p == '\r')
        jp->p++;
}

static Value json_value(JsonParser *jp);

// Four hex digits of a `\\u` escape. A digit that is not hex is a syntax
// error where it stands, which is what JSON.parse in JavaScript reports too.
static unsigned json_hex4(JsonParser *jp) {
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        unsigned char d = (unsigned char)jp->p[i];
        unsigned nib;
        if (d >= '0' && d <= '9') nib = d - '0';
        else if (d >= 'a' && d <= 'f') nib = d - 'a' + 10;
        else if (d >= 'A' && d <= 'F') nib = d - 'A' + 10;
        else {
            json_fail(jp, "a \\u escape needs four hex digits");
            return 0;
        }
        v = v * 16 + nib;
    }
    jp->p += 4;
    return v;
}

// Appends one code point to the string being built, as UTF-8.
static void json_str_push(char **buf, size_t *len, size_t *cap, unsigned cp) {
    unsigned char out[4];
    size_t n;
    if (cp < 0x80) {
        out[0] = (unsigned char)cp;
        n = 1;
    } else if (cp < 0x800) {
        out[0] = (unsigned char)(0xc0 | (cp >> 6));
        out[1] = (unsigned char)(0x80 | (cp & 0x3f));
        n = 2;
    } else if (cp < 0x10000) {
        out[0] = (unsigned char)(0xe0 | (cp >> 12));
        out[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3f));
        out[2] = (unsigned char)(0x80 | (cp & 0x3f));
        n = 3;
    } else {
        out[0] = (unsigned char)(0xf0 | (cp >> 18));
        out[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3f));
        out[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3f));
        out[3] = (unsigned char)(0x80 | (cp & 0x3f));
        n = 4;
    }
    if (*len + n + 1 > *cap) {
        while (*len + n + 1 > *cap) *cap *= 2;
        *buf = (char *)realloc(*buf, *cap);
    }
    memcpy(*buf + *len, out, n);
    *len += n;
}

// The bytes of a string that needs no unescaping, as a span of the document.
// `jp->p` must sit on the opening quote. On success both quotes are consumed and
// the span is returned; on failure nothing is consumed, so a caller that wants
// the reader below can hand the same position straight to it.
static bool json_string_span(JsonParser *jp, const char **start, size_t *len) {
    const char *s = jp->p + 1;
    const char *q = s;
    while (*q && *q != '"' && *q != '\\' && (unsigned char)*q >= 0x20) q++;
    if (*q != '"') return false;
    *start = s;
    *len = (size_t)(q - s);
    jp->p = q + 1;
    return true;
}

static Value json_string(JsonParser *jp) {
    // The fast path: no escape and no control character, which is every key and
    // almost every value in a document a machine wrote. The string is made
    // directly from the document's own bytes -- one allocation, no scratch
    // buffer, no copy -- and anything with an escape in it falls through to the
    // reader below, which is the one that defines every rule.
    const char *span;
    size_t span_len;
    if (json_string_span(jp, &span, &span_len)) return tandem_str_new(span, span_len);
    jp->p++; // opening quote: the reader below starts at the first character
    size_t cap = 32, len = 0;
    char *buf = (char *)malloc(cap);
    while (*jp->p && *jp->p != '"') {
        // RFC 8259 does not allow a control character inside a string, raw: it
        // has to be escaped. Accepting one meant a document that no other
        // parser reads was taken as valid, and the value carried a newline
        // that the caller could not have written.
        if ((unsigned char)*jp->p < 0x20) {
            json_fail(jp, "a control character in a string must be escaped");
            free(buf);
            return V_UNDEF;
        }
        char c = *jp->p++;
        if (c == '\\') {
            char e = *jp->p++;
            switch (e) {
                // The nine escapes RFC 8259 defines. `"`, `\\` and `/` used to
                // fall through to the default below, which happened to give the
                // right answer; they are named here because the default no
                // longer accepts anything.
                case '"': c = '"'; break;
                case '\\': c = '\\'; break;
                case '/': c = '/'; break;
                case 'n': c = '\n'; break;
                case 't': c = '\t'; break;
                case 'r': c = '\r'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case 'u': {
                    unsigned unit = json_hex4(jp);
                    if (tandem_exception_flag) {
                        free(buf);
                        return V_UNDEF;
                    }
                    unsigned cp = unit;
                    // A high surrogate followed by a low one is one character
                    // above U+FFFF. A lone surrogate is not a pair, and
                    // JavaScript keeps it rather than rejecting the document,
                    // so it is written back out as the code point it is.
                    if (unit >= 0xd800 && unit <= 0xdbff && jp->p[0] == '\\' &&
                        jp->p[1] == 'u') {
                        const char *save = jp->p;
                        jp->p += 2;
                        unsigned lo = json_hex4(jp);
                        if (tandem_exception_flag) {
                            free(buf);
                            return V_UNDEF;
                        }
                        if (lo >= 0xdc00 && lo <= 0xdfff)
                            cp = 0x10000u + ((unit - 0xd800u) << 10) + (lo - 0xdc00u);
                        else
                            jp->p = save; // not a pair: leave the second escape for the next turn
                    }
                    json_str_push(&buf, &len, &cap, cp);
                    continue;
                }
                default: {
                    // Anything else was taken as the character after the
                    // backslash, so `\q` read as `q` in a document JavaScript
                    // refuses (`Bad escaped character in JSON`). Point at the
                    // character, not at the backslash before it.
                    jp->p--;
                    json_fail(jp, "an escaped character JSON does not define");
                    free(buf);
                    return V_UNDEF;
                }
            }
        }
        if (len + 2 > cap) {
            cap *= 2;
            buf = (char *)realloc(buf, cap);
        }
        buf[len++] = c;
    }
    if (*jp->p != '"') {
        json_fail(jp, "unterminated string");
        free(buf);
        return V_UNDEF;
    }
    jp->p++;
    Value out = tandem_str_new(buf, len);
    free(buf);
    return out;
}

static Value json_value(JsonParser *jp) {
    json_skip(jp);
    char c = *jp->p;
    if (c == '"') return json_string(jp);
    if (c == '[') {
        if (jp->depth >= JSON_MAX_DEPTH) {
            json_fail(jp, "the document nests too deeply");
            return V_UNDEF;
        }
        jp->depth++;
        jp->p++;
        Value arr = tandem_array_new(8);
        json_skip(jp);
        if (*jp->p == ']') {
            jp->p++;
            jp->depth--;
            return arr;
        }
        for (;;) {
            // `json_fail` records the exception and returns; it does not unwind,
            // so the loop that called into the parser has to stop here. Without
            // this, the message from the element itself is overwritten by the
            // "expected a comma" that follows it, and the reader is told about
            // the token after the one that was wrong.
            Value item = json_value(jp);
            if (tandem_exception_flag) {
                jp->depth--;
                return V_UNDEF;
            }
            tandem_array_push(arr, item);
            json_skip(jp);
            if (*jp->p == ',') {
                jp->p++;
                continue;
            }
            if (*jp->p == ']') {
                jp->p++;
                jp->depth--;
                return arr;
            }
            json_fail(jp, "expected a comma or a closing bracket in an array");
            jp->depth--;
            return V_UNDEF;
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
        if (jp->depth >= JSON_MAX_DEPTH) {
            json_fail(jp, "the document nests too deeply");
            return V_UNDEF;
        }
        jp->depth++;
        jp->p++;
        Value obj = tandem_objmap_new();
        json_skip(jp);
        if (*jp->p == '}') {
            jp->p++;
            jp->depth--;
            return obj;
        }
        for (;;) {
            json_skip(jp);
            if (*jp->p != '"') {
                json_fail(jp, "expected a quoted key in an object");
                jp->depth--;
                return V_UNDEF;
            }
            // A key with no escape in it is placed straight from the document:
            // the map hashes those bytes and keeps its own copy either way, so
            // making a Str first was a block per key that nothing read. An
            // escaped key is materialised and goes through the string path, so
            // the two ways cannot disagree about what a key means.
            const char *kstart;
            size_t klen;
            bool raw = json_string_span(jp, &kstart, &klen);
            Value key = V_UNDEF;
            if (!raw) {
                key = json_string(jp);
                if (tandem_exception_flag) {
                    jp->depth--;
                    return V_UNDEF;
                }
            }
            json_skip(jp);
            if (*jp->p != ':') {
                json_fail(jp, "expected a colon after a key");
                jp->depth--;
                return V_UNDEF;
            }
            jp->p++;
            Value v = json_value(jp);
            if (tandem_exception_flag) {
                jp->depth--;
                return V_UNDEF;
            }
            if (raw) tandem_objmap_set_bytes(obj, kstart, klen, v);
            else tandem_objmap_set(obj, str_view(key)->data, v);
            json_skip(jp);
            if (*jp->p == ',') {
                jp->p++;
                continue;
            }
            if (*jp->p == '}') {
                jp->p++;
                jp->depth--;
                return obj;
            }
            json_fail(jp, "expected a comma or a closing brace in an object");
            jp->depth--;
            return V_UNDEF;
        }
    }
    char *end = NULL;
    double d = strtod(jp->p, &end);
    if (end == jp->p) {
        if (!*jp->p) json_fail(jp, "unexpected end of input");
        else json_fail(jp, "unexpected character");
        return V_UNDEF;
    }
    jp->p = end;
    return from_double(d);
}

// ---- Object / Array / env / Date helpers ---------------------------------

extern char **environ;

// The property names (and values) of an object-like value, in order.
// mode 0: keys, 1: values, 2: [key, value] entries.
static Value object_enumerate(Value v, int mode) {
    Value out = tandem_array_new(8);
    if (is_objmap(v)) {
        ObjMap *o = (ObjMap *)to_ptr(v);
        uint32_t *order = o->len ? (uint32_t *)malloc((size_t)o->len *
                                                      sizeof(uint32_t))
                                 : NULL;
        uint32_t n = order ? tandem_objmap_order(o, order) : 0;
        for (uint32_t j = 0; j < o->len; j++) {
            uint32_t i = j < n ? order[j] : j;
            Value k = tandem_str_new(o->keys[i], strlen(o->keys[i]));
            if (mode == 0) tandem_array_push(out, k);
            else if (mode == 1) tandem_array_push(out, o->vals[i]);
            else {
                Value pair = tandem_array_new(2);
                tandem_array_push(pair, k);
                tandem_array_push(pair, o->vals[i]);
                tandem_array_push(out, pair);
            }
        }
        free(order);
    } else if (is_inst(v)) {
        Inst *inst = as_inst(v);
        Class *c = as_class(inst->klass);
        for (uint32_t i = 0; i < c->nfields; i++) {
            Value k = tandem_str_new(c->fields[i], strlen(c->fields[i]));
            if (mode == 0) tandem_array_push(out, k);
            else if (mode == 1) tandem_array_push(out, inst->fields[i]);
            else {
                Value pair = tandem_array_new(2);
                tandem_array_push(pair, k);
                tandem_array_push(pair, inst->fields[i]);
                tandem_array_push(out, pair);
            }
        }
    } else if (is_arr(v)) {
        Arr *a = as_arr(v);
        for (uint32_t i = 0; i < a->len; i++) {
            char buf[32];
            int n = snprintf(buf, sizeof buf, "%u", i);
            Value k = tandem_str_new(buf, (size_t)n);
            if (mode == 0) tandem_array_push(out, k);
            else if (mode == 1) tandem_array_push(out, a->data[i]);
            else {
                Value pair = tandem_array_new(2);
                tandem_array_push(pair, k);
                tandem_array_push(pair, a->data[i]);
                tandem_array_push(out, pair);
            }
        }
    }
    return out;
}

static bool object_has_own(Value v, Value key) {
    if (is_objmap(v) && is_str(key)) return tandem_objmap_has(v, str_view(key)->data);
    if (is_inst(v)) {
        Value name = tandem_str_from_value(key);
        Class *c = as_class(as_inst(v)->klass);
        for (uint32_t i = 0; i < c->nfields; i++) {
            if (strcmp(c->fields[i], str_view(name)->data) == 0) return true;
        }
        return false;
    }
    if ((is_arr(v) || is_str(v)) && is_num(key)) {
        double d = to_double(key);
        if (d < 0 || d != (double)(size_t)d) return false;
        double len = is_arr(v) ? (double)as_arr(v)->len : tandem_str_cp_length(v);
        return d < len;
    }
    return false;
}

// One own property as the reference describes it: a plain data property with a
// `value` and the three flags. Every property this runtime can hold is a plain
// data property, so those four fields are the only answer there is; what varies
// is which of them are false for a string's index and for `length`. Answers
// false when the value does not own the key.
static bool obj_own_descriptor(Value target, Value name, Value *out) {
    const char *key = str_view(name)->data;
    bool writable = true, enumerable = true, configurable = true;
    Value val;
    // An array or string key may name an index even when it arrives as a
    // string, which is how `getOwnPropertyDescriptor(arr, "1")` reaches it in
    // the reference.
    long idx = -1;
    char *end = NULL;
    double as_num = strtod(key, &end);
    if (end && *end == '\0' && as_num >= 0 && as_num == (double)(long)as_num)
        idx = (long)as_num;
    if (is_arr(target)) {
        long len = (long)as_arr(target)->len;
        if (strcmp(key, "length") == 0) {
            val = from_double((double)len);
            enumerable = false;
            configurable = false;
        } else if (idx >= 0 && idx < len) {
            val = as_arr(target)->data[idx];
        } else {
            return false;
        }
    } else if (is_str(target)) {
        long len = (long)tandem_str_cp_length(target);
        if (strcmp(key, "length") == 0) {
            // A string's length counts code points here, the way length does
            // everywhere else in this runtime.
            val = from_double((double)len);
            writable = false;
            enumerable = false;
            configurable = false;
        } else if (idx >= 0 && idx < len) {
            // A string is indexed by code point, and only by a number:
            // tandem_member_get with a string key panics on a string receiver,
            // so read the character the way charAt does.
            val = tandem_str_char(target, (double)idx);
            writable = false;
            configurable = false;
        } else {
            return false;
        }
    } else if (object_has_own(target, name)) {
        val = is_inst(target) ? tandem_obj_get(target, key, 0, 0)
                              : tandem_member_get(target, key, 0, 0);
    } else {
        return false;
    }
    Value d = tandem_objmap_new();
    tandem_objmap_set(d, "value", val);
    tandem_objmap_set(d, "writable", writable ? V_TRUE : V_FALSE);
    tandem_objmap_set(d, "enumerable", enumerable ? V_TRUE : V_FALSE);
    tandem_objmap_set(d, "configurable", configurable ? V_TRUE : V_FALSE);
    *out = d;
    return true;
}

static Value env_all(void) {
    Value out = tandem_objmap_new();
    for (char **e = environ; e && *e; e++) {
        const char *eq = strchr(*e, '=');
        if (!eq) continue;
        char *name = (char *)tandem_alloc((size_t)(eq - *e) + 1);
        memcpy(name, *e, (size_t)(eq - *e));
        name[eq - *e] = 0;
        tandem_objmap_set(out, name, tandem_str_new(eq + 1, strlen(eq + 1)));
    }
    // Project .env entries the real environment does not override.
    for (size_t i = 0; i < tandem_dotenv_count(); i++) {
        const char *name = tandem_dotenv_key(i);
        if (!name || getenv(name)) continue;
        const char *v = tandem_dotenv_value_at(i);
        tandem_objmap_set(out, name, tandem_str_new(v, strlen(v)));
    }
    return out;
}

// ISO 8601 date/time, the subset Date.parse accepts:
// YYYY-MM-DD[(T| )HH:MM[:SS[.mmm]][Z|±HH:MM]]
static double date_from_tm(struct tm *tm, bool utc);

static double date_parse_iso(const char *s) {
    int y = 0, mo = 1, d = 1, h = 0, mi = 0, sec = 0, ms = 0, off = 0;
    int zoned = 1;
    int consumed = 0;
    bool bare = false;
    if (sscanf(s, "%d-%d-%d%n", &y, &mo, &d, &consumed) < 3) {
        // The format the reference parses allows a year, or a year and a month,
        // with no day: "2024" is 1 January 2024 and "2024-02" is 1 February
        // 2024, both at midnight UTC. Any other shape is not a date.
        int yy = 0, mm = 0, n = 0;
        if (sscanf(s, "%d-%d%n", &yy, &mm, &n) == 2 && s[n] == '\0') {
            y = yy;
            mo = mm;
        } else if (sscanf(s, "%d%n", &yy, &n) == 1 && s[n] == '\0') {
            y = yy;
        } else {
            return NAN;
        }
        bare = true;
    } else {
        s += consumed;
        // A date is the whole string or a date and a time: anything else after
        // the day is malformed, as it is in the reference.
        if (*s != '\0' && *s != 'T' && *s != ' ') return NAN;
    }
    if (!bare && (*s == 'T' || *s == ' ')) {
        s++;
        // A time with no zone after it is a wall clock; a date with no time is
        // midnight UTC. Only the second is an instant by itself.
        zoned = 0;
        consumed = 0;
        if (sscanf(s, "%d:%d%n", &h, &mi, &consumed) < 2) return NAN;
        s += consumed;
        if (*s == ':') {
            s++;
            consumed = 0;
            if (sscanf(s, "%d%n", &sec, &consumed) < 1) return NAN;
            s += consumed;
            if (*s == '.') {
                s++;
                int scale = 100;
                while (*s >= '0' && *s <= '9') {
                    ms += (*s - '0') * scale;
                    scale /= 10;
                    s++;
                }
            }
        }
        if (*s == 'Z') {
            s++;
            zoned = 1;
        } else if (*s == '+' || *s == '-') {
            int sign = *s == '-' ? -1 : 1;
            int oh = 0, om = 0;
            s++;
            if (sscanf(s, "%d:%d", &oh, &om) >= 1) off = sign * (oh * 60 + om);
            while (*s == '+' || *s == '-' || *s == ':' || (*s >= '0' && *s <= '9')) s++;
            zoned = 1;
        }
        if (*s != '\0') return NAN;
    }
    // The format names a month and a day of the month, so a month outside 1..12
    // or a day outside 1..31 is not a date. The calendar still rolls a day the
    // month is too short for -- "2024-02-30" is 1 March, as it is in the
    // reference -- because that day exists in the format.
    if (mo < 1 || mo > 12 || d < 1 || d > 31) return NAN;
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = sec;
    // A reading that names no zone is a wall clock, not a UTC one: the reference
    // reads `"2024-02-14T22:13:20"` as quarter past ten in the machine's own zone
    // and `"2024-02-14T22:13:20Z"` as the instant. Only the second is UTC, so a
    // zoned reading keeps the platform's UTC arithmetic unchanged.
    double base = zoned ? (double)timegm(&tm) * 1000.0 : date_from_tm(&tm, false);
    if (base != base) return NAN;
    return base + (double)ms - (double)off * 60000.0;
}

// The month a name opens with: "Jan" and "January" are the same month, and a name
// this table does not open is no month at all. `used` takes the letters read.
static int date_month_name(const char *s, int *used) {
    static const char *names[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    for (int i = 0; i < 12; i++) {
        if (strncmp(s, names[i], 3)) continue;
        int n = 3;
        while ((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= 'A' && s[n] <= 'Z')) n++;
        *used = n;
        return i;
    }
    return -1;
}

// The legacy form the reference also reads: the text `Date#toString` writes, and
// RFC 2822 beside it. "Thu Feb 14 2024 22:13:20 GMT+0100 (CET)" and
// "Thu, 01 Jan 1970 00:00:00 GMT" both name an instant there, and a program that
// stored a Date as the string its own toString wrote could not read it back.
//
// A reading with no zone is a wall clock, the way a zone-less time is in the
// numeric format; a reading with one is an instant.
static double date_parse_legacy(const char *s) {
    static const char *days[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    int used = 0;
    for (int i = 0; i < 7; i++) {
        if (strncmp(s, days[i], 3)) continue;
        while ((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z')) s++;
        if (*s == ',') s++;
        while (*s == ' ') s++;
        break;
    }
    // The day comes before the month in RFC 2822 and after it in the text the
    // reference's own toString writes, so both orders are read.
    int d = 0, n = 0, mo = date_month_name(s, &used);
    if (mo >= 0) {
        s += used;
        if (*s != ' ' && *s != '-') return NAN;
        s++;
        if (sscanf(s, "%d%n", &d, &n) != 1) return NAN;
        s += n;
        // "January 1, 1970" writes a comma after the day.
        if (*s == ',') s++;
    } else {
        if (sscanf(s, "%d%n", &d, &n) != 1) return NAN;
        s += n;
        if (*s != ' ' && *s != '-') return NAN;
        s++;
        mo = date_month_name(s, &used);
        if (mo < 0) return NAN;
        s += used;
    }
    if (*s != ' ' && *s != '-') return NAN;
    s++;
    int y = 0;
    if (sscanf(s, "%d%n", &y, &n) != 1) return NAN;
    s += n;
    // RFC 2822 splits a two-digit year at 50: 49 is 2049 and 50 is 1950.
    if (y >= 0 && y <= 49) y += 2000;
    else if (y >= 50 && y <= 99) y += 1900;
    if (d < 1 || d > 31) return NAN;
    int h = 0, mi = 0, sec = 0, zoned = 0, off = 0;
    while (*s == ' ') s++;
    if (*s != '\0') {
        if (sscanf(s, "%d:%d%n", &h, &mi, &n) != 2) return NAN;
        s += n;
        if (*s == ':') {
            s++;
            if (sscanf(s, "%d%n", &sec, &n) != 1) return NAN;
            s += n;
        }
        while (*s == ' ') s++;
        if (!strncmp(s, "GMT", 3) || !strncmp(s, "UTC", 3)) {
            s += 3;
            zoned = 1;
        } else if (!strncmp(s, "UT", 2)) {
            s += 2;
            zoned = 1;
        } else if (*s == 'Z') {
            s++;
            zoned = 1;
        }
        if (*s == '+' || *s == '-') {
            int sign = *s == '-' ? -1 : 1, oh = 0, om = 0, digits = 0;
            s++;
            while (digits < 2 && *s >= '0' && *s <= '9') {
                oh = oh * 10 + (*s - '0');
                s++;
                digits++;
            }
            if (digits == 0) return NAN;
            if (*s == ':') s++;
            digits = 0;
            while (digits < 2 && *s >= '0' && *s <= '9') {
                om = om * 10 + (*s - '0');
                s++;
                digits++;
            }
            off = sign * (oh * 60 + om);
            zoned = 1;
        }
        // A zone the letters above do not name is not one this parser reads, and
        // the reference reads several abbreviations this format never writes.
        if (*s != '\0' && *s != ' ' && *s != '(') return NAN;
    }
    while (*s == ' ') s++;
    // The parenthesised zone name the reference's own toString adds.
    if (*s == '(') {
        while (*s && *s != ')') s++;
        if (*s == ')') s++;
    }
    while (*s == ' ') s++;
    if (*s != '\0') return NAN;
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    tm.tm_year = y - 1900;
    tm.tm_mon = mo;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = sec;
    double base = zoned ? (double)timegm(&tm) * 1000.0 : date_from_tm(&tm, false);
    if (base != base) return NAN;
    return base - (double)off * 60000.0;
}

// Either of the reference's two written forms: the numeric one, and the legacy
// one `Date#toString` writes.
static double date_parse(const char *s) {
    double ms = date_parse_iso(s);
    if (ms == ms) return ms;
    return date_parse_legacy(s);
}

static Value date_iso(double ms) {
    if (ms != ms) return V_UNDEF;
    time_t sec = (time_t)floor(ms / 1000.0);
    int frac = (int)(ms - (double)sec * 1000.0);
    if (frac < 0) {
        frac += 1000;
        sec--;
    }
    struct tm tm;
    gmtime_r(&sec, &tm);
    char buf[64];
    // The year is formatted here rather than by strftime: "%Y" prints a year below
    // 1000 unpadded, and the reference pads every year in 0-9999 to four digits and
    // writes anything outside that range as six digits with a sign.
    char year[16];
    int y = tm.tm_year + 1900;
    if (y >= 0 && y <= 9999) snprintf(year, sizeof year, "%04d", y);
    else if (y < 0) snprintf(year, sizeof year, "-%06d", -y);
    else snprintf(year, sizeof year, "+%06d", y);
    int n = snprintf(buf, sizeof buf, "%s-%02d-%02dT%02d:%02d:%02d.%03dZ", year,
                     tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, frac);
    if (n < 0 || (size_t)n >= sizeof buf) return V_UNDEF;
    return tandem_str_new(buf, (size_t)n);
}

// ---- Date -----------------------------------------------------------------
//
// `Date` is a native class (the analyser's DATE spec in analyze.c): one slot
// holding milliseconds since the epoch, because that is what getTime() returns
// and what the whole surface is defined in. `time_t` appears only at the
// boundary where the platform's calendar arithmetic runs -- mktime and
// gmtime_r/localtime_r -- since it cannot hold milliseconds and is 32 bits on
// some platforms. The value is a double, so an unparseable date is NaN, the way
// it is in JavaScript, and every getter answers NaN for it.
//
// The component form rolls over the way the platform does: mktime normalises
// month 12 to January of the next year and day 32 to the next month, which is
// the behaviour that made this constructor worth having.

Value tandem_Date_class;

// The calling shape every native method on the class shares: the receiver, the
// argument count, and the six positional values the convention allows.
#define NATIVE(name)                                                           \
    static Value name(Value self, int argc, Value a0, Value a1, Value a2,       \
                      Value a3, Value a4, Value a5)

#define DATE_FIELD_MS 0u
#define DATE_MS_PER_DAY 86400000.0

static Value date_native(void *code, int min, int max) {
    return tandem_closure_new(code, (uint32_t)max, FN_BUILTIN, 0, (uint32_t)min,
                              (uint32_t)max);
}

// The argv form, for the two component calls that read seven values.
static Value date_native_mem(void *code, int min, int max) {
    return tandem_closure_new(code, (uint32_t)max, FN_BUILTIN | FN_MEM, 0,
                              (uint32_t)min, (uint32_t)max);
}

// A time value is a whole number of milliseconds, so the fraction is dropped
// here rather than leaking into every timestamp a program prints.
static double date_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return floor((double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6);
}

// The slot, read as the number the class stores.
static double date_ms(Value self) {
    if (!is_inst(self)) return NAN;
    Value v = as_inst(self)->fields[DATE_FIELD_MS];
    return is_num(v) ? to_double(v) : NAN;
}

static double date_floor_sec(double ms) { return floor(ms / 1000.0); }

static int date_fraction(double ms) {
    double sec = date_floor_sec(ms);
    int frac = (int)(ms - sec * 1000.0);
    if (frac < 0) frac += 1000;
    return frac;
}

static struct tm date_tm(double ms, bool utc) {
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    if (ms != ms) return tm;
    time_t sec = (time_t)date_floor_sec(ms);
    if (utc)
        gmtime_r(&sec, &tm);
    else
        localtime_r(&sec, &tm);
    return tm;
}

// The milliseconds a calendar reading names. `utc` picks timegm over mktime,
// and mktime with tm_isdst = -1 asks the platform which side of a daylight
// change the local time falls on.
static double date_from_tm(struct tm *tm, bool utc) {
    if (utc) {
        tm->tm_isdst = 0;
        // -1 is the second before the epoch as well as the platform's failure
        // answer, so the error is read from errno and not from the value: a
        // reading at 1969-12-31T23:59:59Z names a real instant.
        errno = 0;
        time_t t = timegm(tm);
        return errno != 0 ? NAN : (double)t * 1000.0;
    }
    // A wall clock is not one-to-one with an instant in a zone that keeps
    // daylight time: an hour is repeated when it ends and an hour is skipped
    // when it starts. The first call normalises the fields (month 13 is
    // January, day 32 is the next month) and is the answer when neither reading
    // below names the same clock. Otherwise both readings are built and read
    // back, and the earliest that round-trips is the one the reference answers:
    // of the two instants a repeated hour names, the daylight one comes first.
    struct tm norm = *tm;
    norm.tm_isdst = -1;
    time_t plain = mktime(&norm);
    if (plain == (time_t)-1) return NAN;
    double best = NAN;
    for (int dst = 1; dst >= 0; dst--) {
        struct tm cand = norm;
        cand.tm_isdst = dst;
        time_t t = mktime(&cand);
        if (t == (time_t)-1) continue;
        struct tm back;
        if (localtime_r(&t, &back) == NULL) continue;
        if (back.tm_year != norm.tm_year || back.tm_mon != norm.tm_mon ||
            back.tm_mday != norm.tm_mday || back.tm_hour != norm.tm_hour ||
            back.tm_min != norm.tm_min || back.tm_sec != norm.tm_sec)
            continue;
        double ms = (double)t * 1000.0;
        if (best != best || ms < best) best = ms;
    }
    return best == best ? best : (double)plain * 1000.0;
}

// Years 0..99 are 1900..1999, the way they are on the platform's own calendar
// functions and in JavaScript.
static int date_year(int y) { return y >= 0 && y <= 99 ? y + 1900 : y; }

// The component forms take milliseconds as a seventh value, and six slots hold
// six, so both read the whole argument list instead.
static Value date_ctor_mem(Value self, int argc, Value *argv) {
    Inst *inst = as_inst(self);
    double ms;
    if (argc == 0) {
        ms = date_now_ms();
    } else if (argc == 1 && is_str(argv[0])) {
        ms = date_parse(str_view(argv[0])->data);
    } else if (argc == 1) {
        ms = tandem_to_number(argv[0], "new Date()", 0, 0);
    } else {
        struct tm tm;
        memset(&tm, 0, sizeof tm);
        tm.tm_year =
            date_year((int)tandem_to_number(argv[0], "new Date()", 0, 0)) - 1900;
        tm.tm_mon = (int)tandem_to_number(argv[1], "new Date()", 0, 0);
        tm.tm_mday = argc > 2 ? (int)tandem_to_number(argv[2], "new Date()", 0, 0) : 1;
        tm.tm_hour = argc > 3 ? (int)tandem_to_number(argv[3], "new Date()", 0, 0) : 0;
        tm.tm_min = argc > 4 ? (int)tandem_to_number(argv[4], "new Date()", 0, 0) : 0;
        tm.tm_sec = argc > 5 ? (int)tandem_to_number(argv[5], "new Date()", 0, 0) : 0;
        ms = date_from_tm(&tm, false);
        // The seventh component is the fraction of the second, and the
        // reference adds it after the calendar arithmetic rather than inside
        // it: 1500 rolls the second over, -1 rolls it back.
        if (argc > 6) ms += tandem_to_number(argv[6], "new Date()", 0, 0);
    }
    inst->fields[DATE_FIELD_MS] = from_double(ms);
    return V_UNDEF;
}

NATIVE(date_get_time) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return from_double(date_ms(self));
}

// Minutes behind UTC, so a zone east of Greenwich answers a negative number:
// the same sign JavaScript uses.
NATIVE(date_get_timezone_offset) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double ms = date_ms(self);
    if (ms != ms) return from_double(NAN);
    time_t sec = (time_t)date_floor_sec(ms);
    struct tm local;
    memset(&local, 0, sizeof local);
    localtime_r(&sec, &local);
    time_t as_utc = timegm(&local);
    // A zone's own local mean time is not a whole number of minutes -- Berlin
    // ran 53 minutes 28 seconds east of UTC until 1893 -- and the reference
    // answers whole minutes, truncated toward zero, so the fraction never
    // reaches a caller: -53, not -53.4666.
    return from_double(trunc((double)(sec - as_utc) / 60.0));
}

#define DATE_GETTER(fn, field)                                                 \
    NATIVE(fn) {                                                               \
        (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; \
        double ms = date_ms(self);                                             \
        if (ms != ms) return from_double(NAN);                                 \
        struct tm tm = date_tm(ms, false);                                     \
        return from_double((double)(field));                                   \
    }

#define DATE_GETTER_UTC(fn, field)                                             \
    NATIVE(fn) {                                                               \
        (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; \
        double ms = date_ms(self);                                             \
        if (ms != ms) return from_double(NAN);                                 \
        struct tm tm = date_tm(ms, true);                                      \
        return from_double((double)(field));                                   \
    }

DATE_GETTER(date_get_year, tm.tm_year + 1900)
DATE_GETTER(date_get_month, tm.tm_mon)
DATE_GETTER(date_get_date, tm.tm_mday)
DATE_GETTER(date_get_day, tm.tm_wday)
DATE_GETTER(date_get_hours, tm.tm_hour)
DATE_GETTER(date_get_minutes, tm.tm_min)
DATE_GETTER(date_get_seconds, tm.tm_sec)
DATE_GETTER_UTC(date_get_utc_year, tm.tm_year + 1900)
DATE_GETTER_UTC(date_get_utc_month, tm.tm_mon)
DATE_GETTER_UTC(date_get_utc_date, tm.tm_mday)
DATE_GETTER_UTC(date_get_utc_day, tm.tm_wday)
DATE_GETTER_UTC(date_get_utc_hours, tm.tm_hour)
DATE_GETTER_UTC(date_get_utc_minutes, tm.tm_min)
DATE_GETTER_UTC(date_get_utc_seconds, tm.tm_sec)

NATIVE(date_get_milliseconds) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double ms = date_ms(self);
    if (ms != ms) return from_double(NAN);
    return from_double((double)date_fraction(ms));
}

NATIVE(date_get_utc_milliseconds) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double ms = date_ms(self);
    if (ms != ms) return from_double(NAN);
    return from_double((double)date_fraction(ms));
}

// An instance formats as its ISO 8601 text, which is also the format
// Date.toISOString has always printed.
NATIVE(date_to_iso) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return date_iso(date_ms(self));
}

// The statics: the four entry points that used to hang off the Date host
// object, now on the class.
NATIVE(date_value_of) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return from_double(date_ms(self));
}

NATIVE(date_to_json) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double ms = date_ms(self);
    // The reference answers null for a date with no instant, and its ISO text
    // otherwise; toISOString would throw instead, which is why they differ.
    if (ms != ms) return V_NULL;
    return date_iso(ms);
}

// The reference's toUTCString: the RFC 7231 form, in UTC whatever the process
// zone is, and the words "Invalid Date" for a value that holds no instant. The
// day and month names are written out here rather than through strftime, which
// would answer in whatever locale the process happens to carry.
NATIVE(date_to_utc_string) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double ms = date_ms(self);
    if (ms != ms) return tandem_str_new("Invalid Date", 12);
    time_t sec = (time_t)date_floor_sec(ms);
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    gmtime_r(&sec, &tm);
    static const char *const DAYS[] = {"Sun", "Mon", "Tue", "Wed",
                                       "Thu", "Fri", "Sat"};
    static const char *const MONTHS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    char buf[40];
    snprintf(buf, sizeof buf, "%s, %02d %s %04d %02d:%02d:%02d GMT",
             DAYS[tm.tm_wday % 7], tm.tm_mday, MONTHS[tm.tm_mon % 12],
             tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec);
    return tandem_str_new(buf, strlen(buf));
}

NATIVE(date_now) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return from_double(date_now_ms());
}

NATIVE(date_parse_static) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    if (argc < 1 || !is_str(a0)) return from_double(NAN);
    return from_double(date_parse(str_view(a0)->data));
}

NATIVE(date_to_iso_static) {
    (void)a2; (void)a3; (void)a4; (void)a5;
    double ms = argc > 0 && a0 != V_UNDEF ? tandem_to_number(a0, "Date.toISOString", 0, 0)
                                          : date_now_ms();
    return date_iso(ms);
}

static Value date_utc_mem(Value self, int argc, Value *argv) {
    (void)self;
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    tm.tm_year = date_year((int)tandem_to_number(argv[0], "Date.UTC", 0, 0)) - 1900;
    tm.tm_mon = argc > 1 ? (int)tandem_to_number(argv[1], "Date.UTC", 0, 0) : 0;
    tm.tm_mday = argc > 2 ? (int)tandem_to_number(argv[2], "Date.UTC", 0, 0) : 1;
    tm.tm_hour = argc > 3 ? (int)tandem_to_number(argv[3], "Date.UTC", 0, 0) : 0;
    tm.tm_min = argc > 4 ? (int)tandem_to_number(argv[4], "Date.UTC", 0, 0) : 0;
    tm.tm_sec = argc > 5 ? (int)tandem_to_number(argv[5], "Date.UTC", 0, 0) : 0;
    double ms = date_from_tm(&tm, true);
    if (argc > 6) ms += tandem_to_number(argv[6], "Date.UTC", 0, 0);
    return from_double(ms);
}

// ---- formatting -----------------------------------------------------------
//
// A pattern is literal text with the tokens below replaced from the calendar
// the caller asked for; every other character is copied through, so the
// pattern reads as the output does. There is no locale and no month names:
// the same pattern gives the same bytes on every machine, which is what a log
// line or a file name needs. `Z` is the numeric offset (+05:30), not the UTC
// designator, so `format("YYYY-MM-DDTHH:mm:ssZ")` is valid ISO 8601 in any
// zone; use formatUtc for a Z-suffixed form.

enum {
    DATE_TOK_FULL_YEAR,
    DATE_TOK_SHORT_YEAR,
    DATE_TOK_MONTH,
    DATE_TOK_DAY,
    DATE_TOK_HOUR,
    DATE_TOK_MINUTE,
    DATE_TOK_SECOND,
    DATE_TOK_MILLIS,
    DATE_TOK_OFFSET_COLON,
    DATE_TOK_OFFSET_PLAIN,
};

typedef struct {
    const char *name;
    int kind;
} DateToken;

// Longest token first wherever two share a first letter, so YYYY is one token
// and ZZ is not read as Z followed by Z.
static const DateToken DATE_TOKENS[] = {
    {"YYYY", DATE_TOK_FULL_YEAR},  {"SSS", DATE_TOK_MILLIS},
    {"YY", DATE_TOK_SHORT_YEAR},   {"MM", DATE_TOK_MONTH},
    {"DD", DATE_TOK_DAY},          {"HH", DATE_TOK_HOUR},
    {"mm", DATE_TOK_MINUTE},       {"ss", DATE_TOK_SECOND},
    {"ZZ", DATE_TOK_OFFSET_PLAIN}, {"Z", DATE_TOK_OFFSET_COLON},
    {NULL, 0},
};

// Minutes east of UTC: Karachi answers 330, which formats as +05:30. The UTC
// view is zero by definition and does not consult the platform's zone.
static int date_offset_minutes(const struct tm *tm, time_t sec, bool utc) {
    if (utc) return 0;
    struct tm copy = *tm;
    return (int)((timegm(&copy) - sec) / 60);
}

static void date_append_token(char **out, size_t *len, size_t *cap, int kind,
                              const struct tm *tm, int millis, int offset) {
    char buf[16];
    int east = offset < 0 ? -offset : offset;
    switch (kind) {
        case DATE_TOK_FULL_YEAR:
            snprintf(buf, sizeof buf, "%04d", tm->tm_year + 1900);
            break;
        case DATE_TOK_SHORT_YEAR:
            snprintf(buf, sizeof buf, "%02d", (tm->tm_year + 1900) % 100);
            break;
        case DATE_TOK_MONTH: snprintf(buf, sizeof buf, "%02d", tm->tm_mon + 1); break;
        case DATE_TOK_DAY: snprintf(buf, sizeof buf, "%02d", tm->tm_mday); break;
        case DATE_TOK_HOUR: snprintf(buf, sizeof buf, "%02d", tm->tm_hour); break;
        case DATE_TOK_MINUTE: snprintf(buf, sizeof buf, "%02d", tm->tm_min); break;
        case DATE_TOK_SECOND: snprintf(buf, sizeof buf, "%02d", tm->tm_sec); break;
        case DATE_TOK_MILLIS: snprintf(buf, sizeof buf, "%03d", millis); break;
        case DATE_TOK_OFFSET_COLON:
            snprintf(buf, sizeof buf, "%c%02d:%02d", offset < 0 ? '-' : '+',
                     east / 60, east % 60);
            break;
        case DATE_TOK_OFFSET_PLAIN:
            snprintf(buf, sizeof buf, "%c%02d%02d", offset < 0 ? '-' : '+',
                     east / 60, east % 60);
            break;
        default: return;
    }
    tandem_buf_str(out, len, cap, buf);
}

// The instance's calendar under `pattern`. An unparseable date answers the
// string JavaScript's toString gives for it, so a caller can print one.
static Value date_format_with(Value self, Value pattern, bool utc) {
    if (!is_str(pattern)) {
        tandem_throw(tandem_error_new("Date.format expects a string pattern"));
        return V_UNDEF;
    }
    double ms = date_ms(self);
    if (ms != ms) return tandem_str_new("Invalid Date", 12);
    struct tm tm = date_tm(ms, utc);
    int offset = date_offset_minutes(&tm, (time_t)date_floor_sec(ms), utc);
    int millis = date_fraction(ms);
    char *out = NULL;
    size_t len = 0, cap = 0;
    for (const char *p = str_view(pattern)->data; *p;) {
        int kind = -1;
        size_t width = 0;
        for (const DateToken *t = DATE_TOKENS; t->name; t++) {
            size_t n = strlen(t->name);
            if (strncmp(p, t->name, n) != 0) continue;
            kind = t->kind;
            width = n;
            break;
        }
        if (kind < 0) {
            tandem_buf_add(&out, &len, &cap, p, 1);
            p++;
            continue;
        }
        date_append_token(&out, &len, &cap, kind, &tm, millis, offset);
        p += width;
    }
    Value s = tandem_str_new(out ? out : "", len);
    free(out);
    return s;
}

NATIVE(date_format) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return date_format_with(self, a0, false);
}

NATIVE(date_format_utc) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return date_format_with(self, a0, true);
}

// ---- clocks and durations -------------------------------------------------
//
// Date.now and Date.monotonicMs answer different questions. The wall clock
// jumps when the machine's time is corrected, which makes a measured duration
// wrong by that jump; CLOCK_MONOTONIC never goes backwards and has no epoch
// worth printing, so the pair is: measure with monotonicMs, print with
// duration, or read a calendar instant with now.
NATIVE(date_monotonic_ms) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return from_double((double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6);
}

// Milliseconds elapsed since `start` on the wall clock, for timestamps that
// came from Date.now.
NATIVE(date_since) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double start = tandem_to_number(a0, "Date.since", 0, 0);
    return from_double(date_now_ms() - start);
}

// A duration as text: the two largest units that are not zero, so 90 000 ms
// reads "1m 30s" instead of "0d 0h 1m 30s 0ms". Under a second it keeps
// milliseconds, which is what a timing loop prints.
static Value date_duration_text(double ms) {
    if (ms != ms) return tandem_str_new("NaN", 3);
    bool neg = ms < 0;
    if (neg) ms = -ms;
    long long total = (long long)(ms + 0.5);
    long long d = total / 86400000LL;
    total %= 86400000LL;
    long long h = total / 3600000LL;
    total %= 3600000LL;
    long long m = total / 60000LL;
    total %= 60000LL;
    long long s = total / 1000LL;
    long long frac = total % 1000LL;
    char buf[64];
    int n;
    if (d) n = snprintf(buf, sizeof buf, "%s%lldd %lldh", neg ? "-" : "", d, h);
    else if (h) n = snprintf(buf, sizeof buf, "%s%lldh %lldm", neg ? "-" : "", h, m);
    else if (m) n = snprintf(buf, sizeof buf, "%s%lldm %llds", neg ? "-" : "", m, s);
    else if (s) n = snprintf(buf, sizeof buf, "%s%lld.%03llds", neg ? "-" : "", s, frac);
    else n = snprintf(buf, sizeof buf, "%s%lldms", neg ? "-" : "", frac);
    return tandem_str_new(buf, (size_t)n);
}

// Every setter answers the new time value, and stores it whether or not it is
// a number: setting an invalid time leaves the instance invalid rather than
// silently keeping the old one.
static Value date_store(Value self, double ms) {
    // The reference's TimeClip: a time is a whole number of milliseconds inside
    // the range a double can name exactly, and anything else is an invalid date.
    double t = ms == ms ? trunc(ms) : NAN;
    if (t == t && (t < -8.64e15 || t > 8.64e15)) t = NAN;
    as_inst(self)->fields[DATE_FIELD_MS] = from_double(t);
    return from_double(t);
}

// The deprecated year accessors, which the reference still has and a ported
// program still calls. The two are not each other's inverse, which is the trap:
// `getYear` is the year **minus 1900 with no window at all** -- 2026 reads 126,
// 1899 reads -1, 2100 reads 200 -- because that is the whole of its algorithm
// (YearFromTime - 1900). `setYear` is the one with a window: 0..99 names a year
// in the 1900s, and anything else is the year it says. A first version put the
// window on both sides and read 2026 as 2026; case 1389 caught it.
NATIVE(date_get_legacy_year) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double ms = date_ms(self);
    if (ms != ms) return from_double(NAN);
    struct tm tm = date_tm(ms, false);
    return from_double((double)tm.tm_year);
}

NATIVE(date_set_legacy_year) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setYear", 0, 0);
    if (cur != cur || v != v) return date_store(self, NAN);
    double frac = (double)date_fraction(cur);
    double whole = cur - frac;
    struct tm tm = date_tm(whole, false);
    double y = trunc(v);
    if (y >= 0 && y <= 99) y += 1900;
    tm.tm_year = (int)y - 1900;
    return date_store(self, date_from_tm(&tm, false) + frac);
}

NATIVE(date_set_time) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return date_store(self, tandem_to_number(a0, "Date.setTime", 0, 0));
}

// A setter that names one field of the local calendar: the fields it is not
// given keep their current values, and the value it is given may be out of range
// and rolls over, which is why the answer comes from mktime rather than from
// arithmetic on the number.
NATIVE(date_set_milliseconds) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setMilliseconds", 0, 0);
    if (cur != cur || v != v) return date_store(self, NAN);
    // The sub-second part is not in the broken-down time, so it is added back
    // after the whole second the calendar names.
    double whole = cur - (double)date_fraction(cur);
    return date_store(self, whole + trunc(v));
}

// The minute field, then optionally the second and the millisecond. Absent
// arguments keep the values the instant already has.
NATIVE(date_set_minutes) {
    (void)a3; (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setMinutes", 0, 0);
    double sec_arg = argc > 1 ? tandem_to_number(a1, "Date.setMinutes", 0, 0) : 0.0;
    double ms_arg = argc > 2 ? tandem_to_number(a2, "Date.setMinutes", 0, 0) : 0.0;
    if (cur != cur || v != v || sec_arg != sec_arg || ms_arg != ms_arg)
        return date_store(self, NAN);
    double frac = argc > 2 ? trunc(ms_arg) : (double)date_fraction(cur);
    double whole = cur - (double)date_fraction(cur);
    struct tm tm = date_tm(whole, false);
    tm.tm_min = (int)trunc(v);
    if (argc > 1) tm.tm_sec = (int)trunc(sec_arg);
    return date_store(self, date_from_tm(&tm, false) + frac);
}

// The day of the local month. Day 0 is the last day of the previous month and
// day 32 of a 30-day month is the 2nd of the next, so the value counts days from
// the first rather than being checked against the calendar.
NATIVE(date_set_date) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setDate", 0, 0);
    if (cur != cur || v != v) return date_store(self, NAN);
    double frac = (double)date_fraction(cur);
    double whole = cur - frac;
    struct tm tm = date_tm(whole, false);
    tm.tm_mday = (int)trunc(v);
    return date_store(self, date_from_tm(&tm, false) + frac);
}

// The second field, with an optional millisecond argument -- and a millisecond
// argument that is absent keeps the fraction the instant already had.
NATIVE(date_set_seconds) {
    (void)a2; (void)a3; (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setSeconds", 0, 0);
    bool has_ms = argc > 1;
    double ms_arg = has_ms ? tandem_to_number(a1, "Date.setSeconds", 0, 0) : 0.0;
    if (cur != cur || v != v || ms_arg != ms_arg) return date_store(self, NAN);
    double frac = has_ms ? trunc(ms_arg) : (double)date_fraction(cur);
    double whole = cur - (double)date_fraction(cur);
    struct tm tm = date_tm(whole, false);
    tm.tm_sec = (int)trunc(v);
    return date_store(self, date_from_tm(&tm, false) + frac);
}

// The hour field, then optionally the minute, second and millisecond. The hours
// are local, so a daylight change in the zone shows in the instant behind a clock
// reading rather than in the reading itself.
NATIVE(date_set_hours) {
    (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setHours", 0, 0);
    double min_arg = argc > 1 ? tandem_to_number(a1, "Date.setHours", 0, 0) : 0.0;
    double sec_arg = argc > 2 ? tandem_to_number(a2, "Date.setHours", 0, 0) : 0.0;
    double ms_arg = argc > 3 ? tandem_to_number(a3, "Date.setHours", 0, 0) : 0.0;
    if (cur != cur || v != v || min_arg != min_arg || sec_arg != sec_arg ||
        ms_arg != ms_arg)
        return date_store(self, NAN);
    double frac = argc > 3 ? trunc(ms_arg) : (double)date_fraction(cur);
    double whole = cur - (double)date_fraction(cur);
    struct tm tm = date_tm(whole, false);
    tm.tm_hour = (int)trunc(v);
    if (argc > 1) tm.tm_min = (int)trunc(min_arg);
    if (argc > 2) tm.tm_sec = (int)trunc(sec_arg);
    return date_store(self, date_from_tm(&tm, false) + frac);
}

// The month of the local date, then optionally the day with it. Month 12 is
// January of the next year, -1 is December of the previous one, and a day the
// target month does not have rolls into the month after -- which is why the day
// is applied in the same breath rather than afterwards.
NATIVE(date_set_month) {
    (void)a2; (void)a3; (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setMonth", 0, 0);
    double day_arg = argc > 1 ? tandem_to_number(a1, "Date.setMonth", 0, 0) : 0.0;
    if (cur != cur || v != v || day_arg != day_arg) return date_store(self, NAN);
    double frac = (double)date_fraction(cur);
    double whole = cur - frac;
    struct tm tm = date_tm(whole, false);
    tm.tm_mon = (int)trunc(v);
    if (argc > 1) tm.tm_mday = (int)trunc(day_arg);
    return date_store(self, date_from_tm(&tm, false) + frac);
}

// The year of the local date, then optionally the month and the day. Unlike the
// constructor, a year below 100 is that year and not 1900 more: setFullYear(99)
// is the year 99, which is the rule the reference keeps and the one a port gets
// wrong by reusing the constructor's window.
NATIVE(date_set_full_year) {
    (void)a3; (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setFullYear", 0, 0);
    double mon_arg = argc > 1 ? tandem_to_number(a1, "Date.setFullYear", 0, 0) : 0.0;
    double day_arg = argc > 2 ? tandem_to_number(a2, "Date.setFullYear", 0, 0) : 0.0;
    if (cur != cur || v != v || mon_arg != mon_arg || day_arg != day_arg)
        return date_store(self, NAN);
    double frac = (double)date_fraction(cur);
    double whole = cur - frac;
    struct tm tm = date_tm(whole, false);
    tm.tm_year = (int)trunc(v) - 1900;
    if (argc > 1) tm.tm_mon = (int)trunc(mon_arg);
    if (argc > 2) tm.tm_mday = (int)trunc(day_arg);
    return date_store(self, date_from_tm(&tm, false) + frac);
}

// The second field as UTC, then optionally the millisecond. The local pair is
// setSeconds/setMilliseconds; these name the UTC clock, so an offset that moves
// the local reading cannot move the field this call writes.
NATIVE(date_set_utc_seconds) {
    (void)a2; (void)a3; (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setUTCSeconds", 0, 0);
    bool has_ms = argc > 1;
    double ms_arg = has_ms ? tandem_to_number(a1, "Date.setUTCSeconds", 0, 0) : 0.0;
    if (cur != cur || v != v || ms_arg != ms_arg) return date_store(self, NAN);
    double frac = has_ms ? trunc(ms_arg) : (double)date_fraction(cur);
    double whole = cur - (double)date_fraction(cur);
    struct tm tm = date_tm(whole, true);
    tm.tm_sec = (int)trunc(v);
    return date_store(self, date_from_tm(&tm, true) + frac);
}

// The millisecond field, which no broken-down time carries: the whole second
// the UTC calendar names, plus the fraction this call writes.
NATIVE(date_set_utc_milliseconds) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setUTCMilliseconds", 0, 0);
    if (cur != cur || v != v) return date_store(self, NAN);
    double whole = cur - (double)date_fraction(cur);
    return date_store(self, whole + trunc(v));
}

// The minute field as UTC, then optionally the second and the millisecond. The
// broken-down time comes from gmtime, so this call names the UTC clock and the
// local clock follows the instant it produces.
NATIVE(date_set_utc_minutes) {
    (void)a3; (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setUTCMinutes", 0, 0);
    bool has_s = argc > 1;
    bool has_ms = argc > 2;
    double s_arg = has_s ? tandem_to_number(a1, "Date.setUTCMinutes", 0, 0) : 0.0;
    double ms_arg = has_ms ? tandem_to_number(a2, "Date.setUTCMinutes", 0, 0) : 0.0;
    if (cur != cur || v != v || s_arg != s_arg || ms_arg != ms_arg)
        return date_store(self, NAN);
    double frac = has_ms ? trunc(ms_arg) : (double)date_fraction(cur);
    double whole = cur - (double)date_fraction(cur);
    struct tm tm = date_tm(whole, true);
    tm.tm_min = (int)trunc(v);
    if (has_s) tm.tm_sec = (int)trunc(s_arg);
    return date_store(self, date_from_tm(&tm, true) + frac);
}

// The hour field as UTC, then optionally the minute, second and millisecond. The
// broken-down time comes from gmtime, so a local zone that crosses a date
// boundary cannot move the field this call names.
NATIVE(date_set_utc_hours) {
    (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setUTCHours", 0, 0);
    bool has_mi = argc > 1;
    bool has_s = argc > 2;
    bool has_ms = argc > 3;
    double mi_arg = has_mi ? tandem_to_number(a1, "Date.setUTCHours", 0, 0) : 0.0;
    double s_arg = has_s ? tandem_to_number(a2, "Date.setUTCHours", 0, 0) : 0.0;
    double ms_arg = has_ms ? tandem_to_number(a3, "Date.setUTCHours", 0, 0) : 0.0;
    if (cur != cur || v != v || mi_arg != mi_arg || s_arg != s_arg || ms_arg != ms_arg)
        return date_store(self, NAN);
    double frac = has_ms ? trunc(ms_arg) : (double)date_fraction(cur);
    double whole = cur - (double)date_fraction(cur);
    struct tm tm = date_tm(whole, true);
    tm.tm_hour = (int)trunc(v);
    if (has_mi) tm.tm_min = (int)trunc(mi_arg);
    if (has_s) tm.tm_sec = (int)trunc(s_arg);
    return date_store(self, date_from_tm(&tm, true) + frac);
}

// The day of the month as UTC. The time of day is carried across untouched, which
// is the whole point of the call: only the date it names moves, and a day that
// overflows the month rolls the month the way the reference does.
NATIVE(date_set_utc_date) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setUTCDate", 0, 0);
    if (cur != cur || v != v) return date_store(self, NAN);
    double frac = (double)date_fraction(cur);
    double whole = cur - (double)date_fraction(cur);
    struct tm tm = date_tm(whole, true);
    tm.tm_mday = (int)trunc(v);
    return date_store(self, date_from_tm(&tm, true) + frac);
}

// The month field as UTC, then optionally the day of the month. The broken-down
// time comes from gmtime, and a month outside 0-11 rolls the year rather than
// clamping, which is the reference's behaviour.
NATIVE(date_set_utc_month) {
    (void)a2; (void)a3; (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setUTCMonth", 0, 0);
    bool has_day = argc > 1;
    double day = has_day ? tandem_to_number(a1, "Date.setUTCMonth", 0, 0) : 0.0;
    if (cur != cur || v != v || day != day) return date_store(self, NAN);
    double frac = (double)date_fraction(cur);
    double whole = cur - (double)date_fraction(cur);
    struct tm tm = date_tm(whole, true);
    tm.tm_mon = (int)trunc(v);
    if (has_day) tm.tm_mday = (int)trunc(day);
    return date_store(self, date_from_tm(&tm, true) + frac);
}

// The year as UTC, then optionally the month and the day. There is no two-digit
// rule here: the year the caller passes is the year that lands, and a day the
// month cannot hold rolls the month the way the reference does.
NATIVE(date_set_utc_full_year) {
    (void)a3; (void)a4; (void)a5;
    double cur = date_ms(self);
    double v = tandem_to_number(a0, "Date.setUTCFullYear", 0, 0);
    bool has_mon = argc > 1;
    bool has_day = argc > 2;
    double mon = has_mon ? tandem_to_number(a1, "Date.setUTCFullYear", 0, 0) : 0.0;
    double day = has_day ? tandem_to_number(a2, "Date.setUTCFullYear", 0, 0) : 0.0;
    if (cur != cur || v != v || mon != mon || day != day) return date_store(self, NAN);
    double frac = (double)date_fraction(cur);
    double whole = cur - (double)date_fraction(cur);
    struct tm tm = date_tm(whole, true);
    tm.tm_year = (int)trunc(v) - 1900;
    if (has_mon) tm.tm_mon = (int)trunc(mon);
    if (has_day) tm.tm_mday = (int)trunc(day);
    return date_store(self, date_from_tm(&tm, true) + frac);
}

// The reference's two local-zone strings, built from the same broken-down time
// the getters use. toDateString is exact; toTimeString names the zone from
// libc's abbreviation (UTC, PKT, EST) rather than the reference's long zone name,
// which this runtime has no table for -- the case pins that difference.
static const char *const DATE_DAY_NAMES[] = {"Sun", "Mon", "Tue", "Wed", "Thu",
                                             "Fri", "Sat"};
static const char *const DATE_MONTH_NAMES[] = {"Jan", "Feb", "Mar", "Apr", "May",
                                               "Jun", "Jul", "Aug", "Sep", "Oct",
                                               "Nov", "Dec"};

NATIVE(date_to_date_string) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double ms = date_ms(self);
    if (ms != ms) return tandem_str_new("Invalid Date", 12);
    struct tm tm = date_tm(ms, false);
    char buf[64];
    snprintf(buf, sizeof buf, "%s %s %02d %04d",
             DATE_DAY_NAMES[tm.tm_wday % 7], DATE_MONTH_NAMES[tm.tm_mon % 12],
             tm.tm_mday, tm.tm_year + 1900);
    return tandem_str_new(buf, strlen(buf));
}

NATIVE(date_to_time_string) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double ms = date_ms(self);
    if (ms != ms) return tandem_str_new("Invalid Date", 12);
    struct tm tm = date_tm(ms, false);
    // The offset is the local time minus the same fields read as UTC, which is
    // the arithmetic the getters already do so this does not depend on a
    // platform extension.
    time_t sec = (time_t)date_floor_sec(ms);
    struct tm local;
    memset(&local, 0, sizeof local);
    localtime_r(&sec, &local);
    // East of UTC is positive: the local fields read as UTC are the real
    // instant plus the offset. (getTimezoneOffset answers the negation of this,
    // which is the reference's own inversion.)
    // The zone name is read before the offset is computed: timegm rewrites the
    // tz state glibc keeps for the current thread, which leaves a later
    // strftime answering "GMT" for a zone that is not GMT at all.
    char zone_buf[32];
    zone_buf[0] = 0;
    strftime(zone_buf, sizeof zone_buf, "%Z", &local);
    const char *zone = zone_buf[0] ? zone_buf : "UTC";
    long off_min = (long)((double)(timegm(&local) - sec) / 60.0);
    long hh = labs(off_min) / 60;
    long mm = labs(off_min) % 60;
    char buf[64];
    snprintf(buf, sizeof buf, "%02d:%02d:%02d GMT%c%02ld%02ld (%s)", tm.tm_hour,
             tm.tm_min, tm.tm_sec, off_min < 0 ? '-' : '+', hh, mm, zone);
    return tandem_str_new(buf, strlen(buf));
}

// The reference's toString: the date and the time of day, both read from the
// local calendar, joined by one space. Answering the ISO form here wrote UTC
// text where the reference writes local text, and this is what a program gets
// when it prints a Date or concatenates one into a string.
NATIVE(date_to_string) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    double ms = date_ms(self);
    if (ms != ms) return tandem_str_new("Invalid Date", 12);
    struct tm tm = date_tm(ms, false);
    time_t sec = (time_t)date_floor_sec(ms);
    struct tm local;
    memset(&local, 0, sizeof local);
    localtime_r(&sec, &local);
    char zone_buf[32];
    zone_buf[0] = 0;
    strftime(zone_buf, sizeof zone_buf, "%Z", &local);
    const char *zone = zone_buf[0] ? zone_buf : "UTC";
    long off_min = (long)((double)(timegm(&local) - sec) / 60.0);
    long hh = labs(off_min) / 60;
    long mm = labs(off_min) % 60;
    char buf[96];
    snprintf(buf, sizeof buf, "%s %s %02d %04d %02d:%02d:%02d GMT%c%02ld%02ld (%s)",
             DATE_DAY_NAMES[tm.tm_wday % 7], DATE_MONTH_NAMES[tm.tm_mon % 12],
             tm.tm_mday, tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec,
             off_min < 0 ? '-' : '+', hh, mm, zone);
    return tandem_str_new(buf, strlen(buf));
}

NATIVE(date_duration) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return date_duration_text(tandem_to_number(a0, "Date.duration", 0, 0));
}

void tandem_date_init(void) {
    static const char *date_fields[] = {"time"};
    tandem_Date_class = tandem_class_new("Date", V_UNDEF, 1, date_fields, 0, NULL);
    tandem_class_set_ctor(tandem_Date_class, date_native_mem((void *)date_ctor_mem, 0, 7));

    tandem_class_add_method(tandem_Date_class, "now", date_native((void *)date_now, 0, 0),
                            METHOD_STATIC);
    tandem_class_add_method(tandem_Date_class, "parse",
                            date_native((void *)date_parse_static, 1, 1), METHOD_STATIC);
    tandem_class_add_method(tandem_Date_class, "UTC",
                            date_native_mem((void *)date_utc_mem, 1, 7),
                            METHOD_STATIC);
    tandem_class_add_method(tandem_Date_class, "toISOString",
                            date_native((void *)date_to_iso_static, 0, 1), METHOD_STATIC);
    tandem_class_add_method(tandem_Date_class, "iso",
                            date_native((void *)date_to_iso_static, 0, 1), METHOD_STATIC);
    tandem_class_add_method(tandem_Date_class, "monotonicMs",
                            date_native((void *)date_monotonic_ms, 0, 0), METHOD_STATIC);
    tandem_class_add_method(tandem_Date_class, "duration",
                            date_native((void *)date_duration, 1, 1), METHOD_STATIC);
    tandem_class_add_method(tandem_Date_class, "since",
                            date_native((void *)date_since, 1, 1), METHOD_STATIC);

    tandem_class_add_method(tandem_Date_class, "getTime",
                            date_native((void *)date_get_time, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "valueOf",
                            date_native((void *)date_value_of, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "toJSON",
                            date_native((void *)date_to_json, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "toUTCString",
                            date_native((void *)date_to_utc_string, 0, 0),
                            METHOD_INSTANCE);
    // toGMTString is the reference's deprecated spelling of toUTCString: the
    // same value, kept because code in the wild still calls it.
    tandem_class_add_method(tandem_Date_class, "setMilliseconds",
                            date_native((void *)date_set_milliseconds, 1, 1),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setMinutes",
                            date_native((void *)date_set_minutes, 1, 3), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setDate",
                            date_native((void *)date_set_date, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setSeconds",
                            date_native((void *)date_set_seconds, 1, 2), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setHours",
                            date_native((void *)date_set_hours, 1, 4), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setMonth",
                            date_native((void *)date_set_month, 1, 2), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setYear",
                            date_native((void *)date_set_legacy_year, 1, 1),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setFullYear",
                            date_native((void *)date_set_full_year, 1, 3),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setUTCSeconds",
                            date_native((void *)date_set_utc_seconds, 1, 2),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setUTCMilliseconds",
                            date_native((void *)date_set_utc_milliseconds, 1, 1),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setUTCMinutes",
                            date_native((void *)date_set_utc_minutes, 1, 3),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setUTCHours",
                            date_native((void *)date_set_utc_hours, 1, 4),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setUTCDate",
                            date_native((void *)date_set_utc_date, 1, 1),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setUTCMonth",
                            date_native((void *)date_set_utc_month, 1, 2),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setUTCFullYear",
                            date_native((void *)date_set_utc_full_year, 1, 3),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "toGMTString",
                            date_native((void *)date_to_utc_string, 0, 0),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "setTime",
                            date_native((void *)date_set_time, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "toDateString",
                            date_native((void *)date_to_date_string, 0, 0),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "toTimeString",
                            date_native((void *)date_to_time_string, 0, 0),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getTimezoneOffset",
                            date_native((void *)date_get_timezone_offset, 0, 0),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getFullYear",
                            date_native((void *)date_get_year, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getYear",
                            date_native((void *)date_get_legacy_year, 0, 0),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getMonth",
                            date_native((void *)date_get_month, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getDate",
                            date_native((void *)date_get_date, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getDay",
                            date_native((void *)date_get_day, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getHours",
                            date_native((void *)date_get_hours, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getMinutes",
                            date_native((void *)date_get_minutes, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getSeconds",
                            date_native((void *)date_get_seconds, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getMilliseconds",
                            date_native((void *)date_get_milliseconds, 0, 0),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getUTCFullYear",
                            date_native((void *)date_get_utc_year, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getUTCMonth",
                            date_native((void *)date_get_utc_month, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getUTCDate",
                            date_native((void *)date_get_utc_date, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getUTCDay",
                            date_native((void *)date_get_utc_day, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getUTCHours",
                            date_native((void *)date_get_utc_hours, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getUTCMinutes",
                            date_native((void *)date_get_utc_minutes, 0, 0),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getUTCSeconds",
                            date_native((void *)date_get_utc_seconds, 0, 0),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "getUTCMilliseconds",
                            date_native((void *)date_get_utc_milliseconds, 0, 0),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "toISOString",
                            date_native((void *)date_to_iso, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "toString",
                            date_native((void *)date_to_string, 0, 0),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "format",
                            date_native((void *)date_format, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Date_class, "formatUtc",
                            date_native((void *)date_format_utc, 1, 1), METHOD_INSTANCE);
}

// ---- log ------------------------------------------------------------------
//
// Structured logging with a threshold: four levels, a text form and a JSON
// line form, and stderr as the default sink so a program's stdout stays the
// program's output. The timestamp is always UTC ISO 8601 with milliseconds --
// one shape, so lines from different machines sort and compare -- and a fields
// object becomes key=value in the text form and extra members in the JSON
// form, which is what a collector reads.
//
// The threshold and the form are read from TANDEM_LOG and TANDEM_LOG_FORMAT
// once, on the first line, so a run or a debugger session can turn debug lines
// on without a code change; setLevel and setFormat override them afterwards.

enum { LOG_DEBUG = 0, LOG_INFO = 1, LOG_WARN = 2, LOG_ERROR = 3 };

static const char *const LOG_LEVEL_NAMES[] = {"debug", "info", "warn", "error"};
static const char *const LOG_LEVEL_TAGS[] = {"DEBUG", "INFO", "WARN", "ERROR"};

typedef struct {
    int level;
    bool json;
    FILE *out;
    bool configured;
} LogState;

static LogState g_log = {LOG_INFO, false, NULL, false};

static int log_parse_level(const char *name) {
    for (int i = 0; i < 4; i++)
        if (strcmp(name, LOG_LEVEL_NAMES[i]) == 0) return i;
    return -1;
}

static void log_ensure(void) {
    if (g_log.configured) return;
    g_log.configured = true;
    g_log.level = LOG_INFO;
    g_log.json = false;
    g_log.out = stderr;
    const char *env = getenv("TANDEM_LOG");
    if (env && *env) {
        int level = log_parse_level(env);
        if (level >= 0) g_log.level = level;
    }
    env = getenv("TANDEM_LOG_FORMAT");
    if (env && strcmp(env, "json") == 0) g_log.json = true;
}

static void log_timestamp(char *buf, size_t cap) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    gmtime_r(&ts.tv_sec, &tm);
    int n = (int)strftime(buf, cap, "%Y-%m-%dT%H:%M:%S", &tm);
    snprintf(buf + n, cap - (size_t)n, ".%03ldZ", ts.tv_nsec / 1000000L);
}

// The members of a fields object in insertion order. json_write decides how a
// value prints, so a string is quoted and a nested object or array stays valid
// JSON in both forms.
static void log_fields(Value fields, bool json, char **out, size_t *len,
                       size_t *cap) {
    if (!is_objmap(fields)) return;
    ObjMap *m = (ObjMap *)to_ptr(fields);
    for (uint32_t i = 0; i < m->len; i++) {
        if (json) tandem_buf_str(out, len, cap, ",\"");
        else tandem_buf_str(out, len, cap, " ");
        for (const char *k = m->keys[i]; *k; k++) {
            if (json && (*k == '"' || *k == '\\')) tandem_buf_str(out, len, cap, "\\");
            tandem_buf_add(out, len, cap, k, 1);
        }
        tandem_buf_str(out, len, cap, json ? "\":" : "=");
        bool ok = true;
        json_write(m->vals[i], &JSON_NO_REPLACER, &JSON_NO_SPACER, out, len,
                   cap, &ok, 0);
    }
}

// clang lowers its own cbrt builtin and answers 3.0000000000000004 for
// cbrt(27), where gcc and the reference implementations answer 3. The contract
// is "the cube root", so take the candidate whose cube is closest to the input:
// for a perfect cube that is the exact integer, and for anything else it is
// within one ulp of the library's answer. A cube that overflows is infinite for
// every candidate and they tie, so `r` stands -- stated because a tie broken by
// nextafter order would be arbitrary and silent.
static double nearest_cube_root(double x) {
    double r = cbrt(x);
    double best = r;
    double best_err = fabs(r * r * r - x);
    for (int i = 0; i < 2; i++) {
        double c = nextafter(r, i == 0 ? -INFINITY : INFINITY);
        double err = fabs(c * c * c - x);
        if (err < best_err) {
            best_err = err;
            best = c;
        }
    }
    return best;
}

// f16round asks for the nearest value a half-precision float can hold, widened
// back to a double. The 11-bit significand and the 5-bit exponent are the whole
// answer: above 65504 the result is infinity, below 2^-14 it lands on the 2^-24
// grid, and every rounding is ties-to-even -- which is what nearbyint asks for
// in the default mode, so 1024.5 rounds to 1024. Both paths were checked
// against the reference at the boundaries and at the ties (case 1385).
static double half_round(double d) {
    if (d != d || isinf(d) || d == 0.0) return d;
    int e = 0;
    double m = frexp(fabs(d), &e); // |d| = m * 2^e, with m in [0.5, 1)
    if (e < -13) {
        // A subnormal half, or zero: the answer is a multiple of 2^-24, and a
        // value that rounds up to 1024 of them is the smallest normal, which
        // the same product already yields.
        double r = nearbyint(fabs(d) * 16777216.0); // 2^24
        if (r >= 1024.0) r = 1024.0;
        double out = r / 16777216.0;
        return d < 0 ? -out : out;
    }
    double q = nearbyint(m * 2048.0); // the significand, 1024..2048
    if (q >= 2048.0) {
        q = 1024.0;
        e++;
    }
    double out = ldexp(q, e - 11);
    if (out > 65504.0) out = INFINITY;
    return d < 0 ? -out : out;
}

static Value log_emit(int level, Value msg, Value fields) {
    log_ensure();
    if (level < g_log.level) return V_UNDEF;
    // A message is any value, rendered the way print renders it: a log call is
    // not the place to make a caller stringify its own error object.
    if (!is_str(msg)) msg = tandem_str_from_value(msg);
    char ts[40];
    log_timestamp(ts, sizeof ts);
    char *out = NULL;
    size_t len = 0, cap = 0;
    if (g_log.json) {
        tandem_buf_str(&out, &len, &cap, "{\"time\":\"");
        tandem_buf_str(&out, &len, &cap, ts);
        tandem_buf_str(&out, &len, &cap, "\",\"level\":\"");
        tandem_buf_str(&out, &len, &cap, LOG_LEVEL_NAMES[level]);
        tandem_buf_str(&out, &len, &cap, "\",\"msg\":");
        bool ok = true;
        json_write(msg, &JSON_NO_REPLACER, &JSON_NO_SPACER, &out, &len, &cap,
                   &ok, 0);
        log_fields(fields, true, &out, &len, &cap);
        tandem_buf_str(&out, &len, &cap, "}\n");
    } else {
        tandem_buf_str(&out, &len, &cap, ts);
        tandem_buf_str(&out, &len, &cap, " ");
        tandem_buf_str(&out, &len, &cap, LOG_LEVEL_TAGS[level]);
        tandem_buf_str(&out, &len, &cap, " ");
        tandem_buf_add(&out, &len, &cap, str_view(msg)->data, str_view(msg)->len);
        log_fields(fields, false, &out, &len, &cap);
        tandem_buf_str(&out, &len, &cap, "\n");
    }
    fwrite(out, 1, len, g_log.out);
    fflush(g_log.out);
    free(out);
    return V_UNDEF;
}

// The level argument every compressor here takes: 0 is stored blocks, 9 is the
// longest search, and 6 is zlib's own default -- which is also the level whose
// bytes `gzip.compress` has always written. A bad level throws like a bad body
// does: both are the caller's input, and both are recoverable.
static int zlib_level(Value v, const char *name) {
    if (v == V_UNDEF) return 6;
    char buf[160];
    if (!is_num(v)) {
        snprintf(buf, sizeof buf, "Type error: %s level expects a number", name);
        tandem_throw(tandem_error_new(buf));
        return 6;
    }
    double d = to_double(v);
    if (!(d >= 0 && d <= 9) || d != (double)(int)d) {
        snprintf(buf, sizeof buf,
                 "Range error: %s level must be an integer from 0 to 9", name);
        tandem_throw(tandem_error_new(buf));
        return 6;
    }
    return (int)d;
}

// Object.is is SameValue: NaN equals itself, +0 and -0 are different values,
// and everything else compares as === does.
static bool same_value(Value a, Value b) {
    if (is_num(a) && is_num(b)) {
        double x = to_double(a), y = to_double(b);
        if (x != x && y != y) return true;
        if (x == 0 && y == 0) return signbit(x) == signbit(y);
        return x == y;
    }
    if (is_str(a) && is_str(b)) return tandem_str_eq(a, b);
    return a == b;
}

// `Math.max`, `Math.min` and `Math.hypot` take any number of arguments in the
// reference. This dispatch is written in six slots, so a wider call used to lose
// everything past the sixth without a word -- `Math.max(1, 2, 3, 4, 5, 6, 7)`
// answered 6 -- and once the analyzer learned the three signatures it refused
// the call instead of answering it wrongly. Both the slot form and the argv form
// land here now, and `argc` is the caller's own count in either case.
static Value math_varargs(uint32_t id, int argc, const Value *a) {
    if (id == M_MATH_MAX || id == M_MATH_MIN) {
        bool is_max = id == M_MATH_MAX;
        double best = is_max ? -(double)INFINITY : (double)INFINITY;
        bool any = false;
        bool pos_zero = false, neg_zero = false;
        for (int i = 0; i < argc; i++) {
            double d = tandem_to_number(a[i], is_max ? "Math.max" : "Math.min", 0, 0);
            if (d != d) return from_double(NAN);
            if (d == 0) {
                if (signbit(d)) neg_zero = true;
                else pos_zero = true;
            }
            if (!any || (is_max ? d > best : d < best)) best = d;
            any = true;
        }
        // With no arguments the identity is the answer, which is what a fold
        // over an empty array needs. Two zeros that compare equal keep the sign
        // the reference picks: max prefers +0, min prefers -0.
        if (best == 0) {
            if (is_max) return from_double(neg_zero && !pos_zero ? -0.0 : 0.0);
            return from_double(neg_zero ? -0.0 : 0.0);
        }
        return from_double(best);
    }
    // The hypot half, scaling explained where the sum is taken: an infinite
    // side wins outright even beside a NaN, and the squares are taken in units
    // of the largest side so a large or denormal distance survives.
    double largest = 0;
    bool infinite = false, not_a_number = false;
    for (int i = 0; i < argc; i++) {
        double d = tandem_to_number(a[i], "Math.hypot", 0, 0);
        if (d == (double)INFINITY || d == -(double)INFINITY) infinite = true;
        else if (d != d) not_a_number = true;
        if (d < 0) d = -d;
        if (d > largest) largest = d;
    }
    if (infinite) return from_double((double)INFINITY);
    if (not_a_number) return from_double((double)NAN);
    if (largest == 0) return from_double(0);
    double sum = 0;
    for (int i = 0; i < argc; i++) {
        double d = tandem_to_number(a[i], "Math.hypot", 0, 0);
        if (d < 0) d = -d;
        double side = d / largest;
        sum += side * side;
    }
    return from_double(largest * sqrt(sum));
}

// The `length` of a value Array.from is about to read as an array-like, or
// V_UNDEF when the value has no property table to carry one. A number, a
// boolean, null and undefined are refused rather than read: there is nothing on
// them to read, and the reference's answer for a length they do not have is a
// question this runtime does not ask.
static Value array_like_length(Value v) {
    if (!is_ptr(v)) return V_UNDEF;
    switch (((Obj *)to_ptr(v))->tag) {
        case T_OBJMAP:
        case T_INST:
        case T_FN:
        case T_BOUND:
        case T_MBOUND:
        case T_PARTIAL:
            return tandem_member_get_optional(v, "length", 0, 0);
        default:
            return V_UNDEF;
    }
}

// `path.join` and `path.resolve` take any number of parts, so a call wider than
// the six slots of the host dispatch used to build a shorter path out of a
// longer one without a word. The path block sits outside every method family,
// which is why this is reached from tandem_method_call rather than from the host
// dispatch: without its own branch a wide path call is an unknown method.
Value tandem_path_method_many(uint32_t id, int argc, Value *argv) {
#ifndef TANDEM_ALLOC_TIER
    const char **parts = (const char **)malloc(sizeof(char *) * (size_t)(argc > 0 ? argc : 1));
    if (!parts) return V_UNDEF;
    int n = 0;
    for (int i = 0; i < argc; i++) parts[n++] = str_arg(argv[i])->data;
    if (n == 0 && id == M_PATH_RESOLVE) parts[n++] = ".";
    char *out = id == M_PATH_JOIN ? tandem_path_join(n, parts) : tandem_path_resolve(n, parts);
    Value r = tandem_str_new(out, strlen(out));
    free(out);
    free((void *)parts);
    return r;
#else
    (void)id;
    (void)argc;
    (void)argv;
    return V_UNDEF;
#endif
}

Value tandem_host_method_many(uint32_t id, Value self, int argc, Value *argv) {
    (void)self;
#ifndef TANDEM_ALLOC_TIER
    if (id >= M_OS_MIN && id <= M_OS_MAX) return tandem_os_method_many(id, argc, argv);
#endif
    if (id != M_MATH_MAX && id != M_MATH_MIN && id != M_MATH_HYPOT) return V_UNDEF;
    return math_varargs(id, argc, argv);
}

// A file URL this runtime cannot turn into a path is thrown rather than
// panicked: a program validating an address before it touches the filesystem
// needs to be able to catch it.
static __attribute__((noinline)) Value url_type_error(const char *why) {
    tandem_throw(tandem_error_new(why));
    return V_UNDEF;
}

Value tandem_host_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                         Value a2, Value a3, Value a4, Value a5) {
    Value a[6] = {a0, a1, a2, a3, a4, a5};

    switch (id) {
#ifndef TANDEM_ALLOC_TIER
        // unicode: one entry point for the namespace, in runtime/unicode.c
        case M_UNICODE_NORMALIZE:
        case M_UNICODE_LOWER:
        case M_UNICODE_UPPER:
        case M_UNICODE_FOLD:
        case M_UNICODE_EQUAL_FOLD:
        case M_UNICODE_WIDTH:
        case M_UNICODE_TRUNCATE:
            return tandem_unicode_method(id, argc, a0, a1);
        // tui: one entry point for the namespace, in runtime/tui.c
        case M_TUI_START:
        case M_TUI_STOP:
        case M_TUI_ATTACHED:
        case M_TUI_SIZE:
        case M_TUI_RESIZE:
        case M_TUI_CLEAR:
        case M_TUI_TEXT:
        case M_TUI_BOX:
        case M_TUI_CURSOR:
        case M_TUI_PRESENT:
        case M_TUI_FEED:
        case M_TUI_KEY:
        case M_TUI_MOUSE:
        case M_TUI_RESTORE:
        case M_TUI_INPUT:
        case M_TUI_INPUT_KEY:
        case M_TUI_INPUT_DRAW:
        case M_TUI_INPUT_SET:
            return tandem_tui_method(id, argc, a0, a1, a2, a3, a4, a5);
        // sqlite: one entry point for the namespace, in runtime/sqlite.c
        case M_SQLITE_OPEN:
        case M_SQLITE_CLOSE:
        case M_SQLITE_EXEC:
        case M_SQLITE_PREPARE:
        case M_SQLITE_BIND:
        case M_SQLITE_STEP:
        case M_SQLITE_COLUMN:
        case M_SQLITE_COLUMN_TYPE:
        case M_SQLITE_FINALIZE:
        case M_SQLITE_LAST_INSERT_ROWID:
        case M_SQLITE_CHANGES:
        case M_SQLITE_ERRMSG:
        case M_SQLITE_AVAILABLE:
        case M_SQLITE_VERSION:
        case M_SQLITE_OPEN_WITH:
        case M_SQLITE_COLUMN_BLOB:
        case M_SQLITE_COLUMN_COUNT:
        case M_SQLITE_COLUMN_NAME:
        case M_SQLITE_ERROR_CODE:
        case M_SQLITE_ERROR_NAME:
        case M_SQLITE_BIND_COUNT:
        case M_SQLITE_COLUMN_DECLTYPE:
        case M_SQLITE_RESET:
            return tandem_sqlite_method(id, argc, a0, a1, a2);
        // log
        case M_LOG_DEBUG: return log_emit(LOG_DEBUG, a0, a1);
        case M_LOG_INFO: return log_emit(LOG_INFO, a0, a1);
        case M_LOG_WARN: return log_emit(LOG_WARN, a0, a1);
        case M_LOG_ERROR: return log_emit(LOG_ERROR, a0, a1);
        case M_LOG_GET_LEVEL: {
            log_ensure();
            const char *name = LOG_LEVEL_NAMES[g_log.level];
            return tandem_str_new(name, strlen(name));
        }
        case M_LOG_SET_LEVEL: {
            if (!is_str(a0)) {
                tandem_throw(tandem_error_new("log.setLevel expects a level name"));
                return V_UNDEF;
            }
            int level = log_parse_level(str_view(a0)->data);
            if (level < 0) {
                char buf[160];
                snprintf(buf, sizeof buf,
                         "log.setLevel expects debug, info, warn or error but got '%s'",
                         str_view(a0)->data);
                tandem_throw(tandem_error_new(buf));
                return V_UNDEF;
            }
            log_ensure();
            g_log.level = level;
            return V_UNDEF;
        }
        case M_LOG_SET_FORMAT: {
            if (is_str(a0) && strcmp(str_view(a0)->data, "text") == 0) {
                log_ensure();
                g_log.json = false;
                return V_UNDEF;
            }
            if (is_str(a0) && strcmp(str_view(a0)->data, "json") == 0) {
                log_ensure();
                g_log.json = true;
                return V_UNDEF;
            }
            tandem_throw(tandem_error_new("log.setFormat expects json or text"));
            return V_UNDEF;
        }
        case M_LOG_SET_OUTPUT: {
            if (!is_str(a0)) {
                tandem_throw(tandem_error_new("log.setOutput expects stderr, stdout or a path"));
                return V_UNDEF;
            }
            const char *target = str_view(a0)->data;
            log_ensure();
            if (strcmp(target, "stderr") == 0) {
                g_log.out = stderr;
                return V_UNDEF;
            }
            if (strcmp(target, "stdout") == 0) {
                g_log.out = stdout;
                return V_UNDEF;
            }
            FILE *f = fopen(target, "a");
            if (!f) {
                char buf[256];
                snprintf(buf, sizeof buf, "log.setOutput cannot open '%s': %s",
                         target, strerror(errno));
                tandem_throw(tandem_error_new(buf));
                return V_UNDEF;
            }
            if (g_log.out && g_log.out != stderr && g_log.out != stdout)
                fclose(g_log.out);
            g_log.out = f;
            return V_UNDEF;
        }
#endif
        // Math
        case M_MATH_FLOOR: return from_double(floor(tandem_to_number(a0, "Math.floor", 0, 0)));
        case M_MATH_CEIL: return from_double(ceil(tandem_to_number(a0, "Math.ceil", 0, 0)));
        case M_MATH_ROUND: {
            double d = tandem_to_number(a0, "Math.round", 0, 0);
            // `floor(d + 0.5)` is not the reference's rule: the addition itself
            // rounds, so the double just below a half -- 0.49999999999999994 --
            // sums to exactly 1.0 and came out as 1 where the reference answers
            // 0. Rounding the distance from the floor instead never forms that
            // sum: floor is exact, and the comparison happens on `d - floor`.
            double base = floor(d);
            double r = base + ((d - base) >= 0.5 ? 1.0 : 0.0);
            // Every negative value from -0.5 up answers a negative zero in the
            // reference, and floor(d + 0.5) is +0 there: the sign is lost with
            // the fraction. It is only visible through 1/x, which is why a
            // program that reads it found it and a program that prints it did
            // not.
            if (r == 0 && d < 0) r = -0.0;
            return from_double(r);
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
        case M_MATH_ASIN:
            return from_double(asin(tandem_to_number(a0, "Math.asin", 0, 0)));
        case M_MATH_ACOS:
            return from_double(acos(tandem_to_number(a0, "Math.acos", 0, 0)));
        case M_MATH_ATAN:
            return from_double(atan(tandem_to_number(a0, "Math.atan", 0, 0)));
        case M_MATH_ATAN2:
            return from_double(atan2(tandem_to_number(a0, "Math.atan2", 0, 0),
                                     tandem_to_number(a1, "Math.atan2", 0, 0)));
        case M_MATH_SINH:
            return from_double(sinh(tandem_to_number(a0, "Math.sinh", 0, 0)));
        case M_MATH_COSH:
            return from_double(cosh(tandem_to_number(a0, "Math.cosh", 0, 0)));
        case M_MATH_TANH:
            return from_double(tanh(tandem_to_number(a0, "Math.tanh", 0, 0)));
        case M_MATH_ASINH:
            return from_double(asinh(tandem_to_number(a0, "Math.asinh", 0, 0)));
        case M_MATH_ACOSH:
            return from_double(acosh(tandem_to_number(a0, "Math.acosh", 0, 0)));
        case M_MATH_ATANH:
            return from_double(atanh(tandem_to_number(a0, "Math.atanh", 0, 0)));
        case M_MATH_CBRT:
            return from_double(nearest_cube_root(tandem_to_number(a0, "Math.cbrt", 0, 0)));
        case M_MATH_MAX:
        case M_MATH_MIN:
        case M_MATH_HYPOT:
            return math_varargs(id, argc, a);
        case M_MATH_LOG2:
            return from_double(log2(tandem_to_number(a0, "Math.log2", 0, 0)));
        case M_MATH_LOG10:
            return from_double(log10(tandem_to_number(a0, "Math.log10", 0, 0)));
        case M_MATH_LOG1P:
            return from_double(log1p(tandem_to_number(a0, "Math.log1p", 0, 0)));
        case M_MATH_EXPM1:
            return from_double(expm1(tandem_to_number(a0, "Math.expm1", 0, 0)));
        case M_MATH_FROUND:
            return from_double((double)(float)tandem_to_number(a0, "Math.fround", 0, 0));
        case M_MATH_IMUL: {
            int32_t x = (int32_t)(uint32_t)(long long)tandem_to_number(a0, "Math.imul", 0, 0);
            int32_t y = (int32_t)(uint32_t)(long long)tandem_to_number(a1, "Math.imul", 0, 0);
            return from_double((double)(int32_t)((uint32_t)x * (uint32_t)y));
        }
        case M_MATH_CLZ32: {
            uint32_t x = (uint32_t)(long long)tandem_to_number(a0, "Math.clz32", 0, 0);
            return from_double(x ? (double)__builtin_clz(x) : 32.0);
        }
        case M_MATH_F16ROUND:
            return from_double(half_round(tandem_to_number(a0, "Math.f16round", 0, 0)));
        case M_MATH_POW:
            return from_double(pow(tandem_to_number(a0, "Math.pow", 0, 0),
                                   tandem_to_number(a1, "Math.pow", 0, 0)));
        case M_MATH_RANDOM:
            return from_double((double)rand() / ((double)RAND_MAX + 1.0));

        // JSON
        case M_JSON_STRINGIFY: {
            // JSON.stringify(value, replacer, space): the second argument is
            // the replacer and the third is the spacer. An array replacer names
            // the members to keep and the order to write them in, at every
            // depth -- the reference's own rule. A number in the second slot is
            // not a spacer: the reference ignores it.
            // A number is a count of spaces; a string is the text one level
            // indents by, of which the reference takes ten characters at most.
            // It used to read the number only, so a tab spacer -- the commonest
            // way to ask for one -- was documented as accepted and silently
            // ignored, and the document came back compact.
            char space_buf[11];
            JsonSpacer spacer = {"", 0};
            if (argc >= 3 && is_num(a2)) {
                // The reference indents by ten spaces at most, and reads the
                // count the way ToInteger does: an infinite count is ten, and a
                // count that is not a number is none. The clamp is compared as a
                // double so an infinite count cannot reach the int conversion.
                double want = to_double(a2);
                int n = want > 10.0 ? 10 : (want > 0.0 ? (int)want : 0);
                if (n > 0) {
                    for (int i = 0; i < n; i++) space_buf[i] = ' ';
                    space_buf[n] = 0;
                    spacer.unit = space_buf;
                    spacer.len = (size_t)n;
                }
            } else if (argc >= 3 && is_str(a2)) {
                size_t n = str_view(a2)->len;
                if (n > 10) n = 10;
                spacer.unit = str_view(a2)->data;
                spacer.len = n;
            }
            JsonReplacer rep = {V_UNDEF, V_UNDEF};
            if (argc >= 2 && is_arr(a1)) rep.keys = a1;
            else if (argc >= 2 && json_callable(a1)) rep.fn = a1;
            // A value with no JSON form is no document: node answers
            // `undefined` for `JSON.stringify(undefined)` and for a function,
            // and the declared result already admits it. The replacer sees the
            // root first, with an empty key, as the reference calls it.
            Value root = json_replaced(&rep, "", a0);
            if (tandem_exception_flag) return V_UNDEF;
            if (json_omitted(root)) return V_UNDEF;
            char *buf = NULL;
            size_t len = 0, cap = 0;
            bool ok = true;
            json_write(root, &rep, &spacer, &buf, &len, &cap, &ok, 0);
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
            // One view: a short string lives in a rotating scratch, and the
            // parser subtracts start from p, so both have to be the same pointer.
            const char *src_data = str_view(src)->data;
            JsonParser jp = {src_data, src_data, 0};
            Value out = json_value(&jp);
            if (tandem_exception_flag) return V_UNDEF;
            json_skip(&jp);
            if (*jp.p) {
                json_fail(&jp, "unexpected content after the value");
                return V_UNDEF;
            }
            if (argc >= 2 && json_callable(a1))
                out = json_revive_value(out, tandem_str_new("", 0), a1, 0);
            return out;
        }

        // Date
        // Object / Array statics
        case M_OBJ_KEYS:
        case M_OBJ_GETOWNNAMES:
            // Every field here is enumerable and already insertion ordered, so
            // this is literally Object.keys. A program cannot tell them apart;
            // the name exists so reference code that reaches for it runs.
            return object_enumerate(a0, 0);
        case M_OBJ_IS:
            return same_value(a0, a1) ? V_TRUE : V_FALSE;
        case M_OBJ_VALUES:
            return object_enumerate(a0, 1);
        case M_OBJ_ENTRIES:
            return object_enumerate(a0, 2);
        case M_OBJ_HASOWN:
            return object_has_own(a0, a1) ? V_TRUE : V_FALSE;
        case M_OBJ_ASSIGN: {
            Value target = a0;
            for (int i = 1; i < argc && i < 6; i++) {
                if (is_objmap(target)) {
                    tandem_objmap_spread(target, a[i], 0, 0);
                } else if (is_objmap(a[i])) {
                    ObjMap *o = (ObjMap *)to_ptr(a[i]);
                    for (uint32_t k = 0; k < o->len; k++)
                        tandem_member_set(target, o->keys[k], o->vals[k], 0, 0);
                }
            }
            return target;
        }
        case M_OBJ_FROM_ENTRIES: {
            Value out = tandem_objmap_new();
            if (is_arr(a0)) {
                Arr *pairs = as_arr(a0);
                for (uint32_t i = 0; i < pairs->len; i++) {
                    Value pair = pairs->data[i];
                    if (!is_arr(pair)) continue;
                    Arr *kv = as_arr(pair);
                    if (kv->len < 2) continue;
                    Value key = tandem_str_from_value(kv->data[0]);
                    tandem_objmap_set(out, str_view(key)->data, kv->data[1]);
                }
            }
            return out;
        }
        case M_OBJ_GROUPBY: {
            // The reference walks any iterable; an array is what Tandem has, and
            // a non-array is an empty result rather than a panic. Keys are the
            // callback's answers as property keys, and each bucket keeps the
            // items in the order they arrived.
            Value out = tandem_objmap_new();
            if (!is_arr(a0)) return out;
            Arr *items = as_arr(a0);
            for (uint32_t i = 0; i < items->len; i++) {
                Value item = items->data[i];
                // The reference calls the callback with the element and its
                // index only: a third argument here would be a difference, not
                // a kindness.
                Value key = call3(a1, item, from_double((double)i), V_UNDEF);
                if (tandem_exception_flag) return V_UNDEF;
                Value name = tandem_str_from_value(key);
                const char *k = str_view(name)->data;
                Value bucket = tandem_objmap_get(out, k, 0, 0);
                if (!is_arr(bucket)) {
                    bucket = tandem_array_new(4);
                    tandem_objmap_set(out, k, bucket);
                }
                tandem_array_push(bucket, item);
            }
            return out;
        }
        case M_OBJ_GETOWNDESCRIPTOR: {
            Value name = tandem_str_from_value(a1);
            Value d;
            if (!obj_own_descriptor(a0, name, &d)) return V_UNDEF;
            return d;
        }
        // The reference's three integrity predicates, on a language that cannot
        // change an object's integrity at all: `freeze`, `seal` and
        // `preventExtensions` are absent, so nothing here can make an object
        // frozen or sealed, and nothing prevents a field being added. The honest
        // answers follow from that and they are constants -- a program that
        // branches on them is branching on nothing -- which the divergence note
        // says in as many words so nobody later "fixes" isFrozen to true because
        // a port looked happier.
        case M_OBJ2_IS_FROZEN:
        case M_OBJ2_IS_SEALED:
            return V_FALSE;
        case M_OBJ2_IS_EXTENSIBLE:
            return V_TRUE;
        case M_OBJ2_GET_OWN_DESCRIPTORS: {
            // The plural of getOwnPropertyDescriptor over the object's own keys,
            // so the two agree key for key. An array and a string answer their
            // indices and `length` here, which object_enumerate does not answer
            // for a string.
            Value out = tandem_objmap_new();
            if (is_arr(a0) || is_str(a0)) {
                long len = is_arr(a0) ? (long)as_arr(a0)->len
                                      : (long)tandem_str_cp_length(a0);
                for (long i = 0; i < len; i++) {
                    char buf[24];
                    int n = snprintf(buf, sizeof buf, "%ld", i);
                    Value k = tandem_str_new(buf, (size_t)n);
                    Value d;
                    if (obj_own_descriptor(a0, k, &d))
                        tandem_objmap_set(out, buf, d);
                }
                Value lk = tandem_str_new("length", 6);
                Value d;
                if (obj_own_descriptor(a0, lk, &d))
                    tandem_objmap_set(out, "length", d);
            } else {
                Value keys = object_enumerate(a0, 0);
                Arr *ka = as_arr(keys);
                for (uint32_t i = 0; i < ka->len; i++) {
                    Value k = ka->data[i];
                    Value d;
                    if (obj_own_descriptor(a0, k, &d))
                        tandem_objmap_set(out, str_view(k)->data, d);
                }
            }
            return out;
        }
        case M_ARR_ISARRAY:
            return is_arr(a0) ? V_TRUE : V_FALSE;
        case M_ARR_OF: {
            Value out = tandem_array_new(8);
            for (int i = 0; i < argc && i < 6; i++) tandem_array_push(out, a[i]);
            return out;
        }
        case M_ARR_FROM_ASYNC: {
            // Array.fromAsync(items, mapFn) builds the array Array.from would
            // and answers it as a promise, so the call composes with a chain
            // instead of forcing the loop to be written out by hand.
            Value out = tandem_array_new(8);
            Value iter = tandem_iter_begin(a0, 0, 0);
            uint32_t index = 0;
            for (;;) {
                Value item = tandem_iter_step(iter);
                if (tandem_iter_done(iter)) break;
                if (argc >= 2 && json_callable(a1)) {
                    Value args[2] = {item, from_double((double)index)};
                    item = tandem_call(a1, 2, args, 0, 0);
                    if (tandem_exception_flag) return tandem_promise_rejected(tandem_exception_value);
                }
                tandem_array_push(out, item);
                index++;
            }
            return tandem_promise_resolved(out);
        }
        case M_ARR_FROM: {
            // An iterable contributes the units for-of walks (a string gives
            // its code points, a Set its members, a Map its entries); anything
            // else is read as an array-like through its length and indices.
            // The optional second argument maps every element of either form,
            // which is what the reference does with it.
            Value out = tandem_array_new(8);
            bool mapped = argc >= 2 && json_callable(a1);
            if (tandem_is_iterable(a0)) {
                Value iter = tandem_iter_begin(a0, 0, 0);
                uint32_t index = 0;
                for (;;) {
                    Value item = tandem_iter_step(iter);
                    if (tandem_iter_done(iter)) break;
                    if (mapped) {
                        Value args[2] = {item, from_double((double)index)};
                        item = tandem_call(a1, 2, args, 0, 0);
                        if (tandem_exception_flag) return V_UNDEF;
                    }
                    tandem_array_push(out, item);
                    index++;
                }
                return out;
            }
            // What is left has to be an array-like: a value carrying a length.
            // A number has none and neither has a plain { a: 1 }, and answering
            // an empty array for either hides the mistake, so the call is
            // refused at its own span instead.
            Value length = array_like_length(a0);
            if (length == V_UNDEF) {
                tandem_panic_value(
                    "Type error: Array.from needs an iterable or an array-like "
                    "object but got ",
                    a0, "", 0, 0);
                return V_UNDEF;
            }
            double d = tandem_to_number(length, "Array.from", 0, 0);
            if (d != d || d <= 0) return out;
            uint32_t len = (uint32_t)d;
            for (uint32_t i = 0; i < len; i++) {
                char key[16];
                snprintf(key, sizeof key, "%u", i);
                Value item = tandem_member_get(a0, key, 0, 0);
                if (mapped) {
                    Value args[2] = {item, from_double((double)i)};
                    item = tandem_call(a1, 2, args, 0, 0);
                    if (tandem_exception_flag) return V_UNDEF;
                }
                tandem_array_push(out, item);
            }
            return out;
        }

#ifndef TANDEM_ALLOC_TIER
        // env
        case M_ENV_GET: {
            Value name = tandem_str_from_value(a0);
            const char *v = tandem_env_value(str_view(name)->data);
            return v ? tandem_str_new(v, strlen(v)) : V_UNDEF;
        }
        case M_ENV_HAS: {
            Value name = tandem_str_from_value(a0);
            return tandem_env_value(str_view(name)->data) ? V_TRUE : V_FALSE;
        }
        case M_ENV_ALL:
            return env_all();

        // Promise
        case M_PROMISE_ALL:
            return tandem_promise_all(a0);
        case M_PROMISE_ALL_SETTLED:
            return tandem_promise_all_settled(a0);
        case M_PROMISE_RACE:
            return tandem_promise_race(a0);
        case M_PROMISE_ANY:
            return tandem_promise_any(a0);
        case M_PROMISE_RESOLVE:
            return tandem_promise_resolved(a0);
        case M_PROMISE_REJECT:
            return tandem_promise_rejected(a0);
        case M_PROMISE_TRY: {
            // Promise.try(fn, ...args) calls the function and answers a promise:
            // a synchronous throw becomes a rejection instead of escaping the
            // call, and a promise the function answers is adopted.
            Value rest[5] = {a1, a2, a3, a4, a5};
            int n = argc > 1 ? argc - 1 : 0;
            if (n > 5) n = 5;
            Value got = tandem_call(a0, n, rest, 0, 0);
            if (tandem_exception_flag) {
                Value err = tandem_exception_value;
                tandem_exception_flag = 0;
                return tandem_promise_rejected(err);
            }
            return tandem_promise_resolved(got);
        }
        case M_PROMISE_WITH_RESOLVERS: {
            // Promise.withResolvers() answers the three things a hand-built
            // promise needs: the promise, and the two functions that settle it.
            // The functions carry the promise as their receiver and an id that
            // names the settling, so they are callable values like any other.
            Value p = tandem_promise_new();
            Value out = tandem_objmap_new();
            tandem_objmap_set(out, "promise", p);
            tandem_objmap_set(out, "resolve", tandem_bound_new(p, M_PROMISE_CAP_RESOLVE));
            tandem_objmap_set(out, "reject", tandem_bound_new(p, M_PROMISE_CAP_REJECT));
            return out;
        }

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

        // path
        case M_PATH_JOIN: {
            // join(...parts): every argument, in order, with one separator.
            const char *parts[8];
            int n = 0;
            Value args[6] = {a0, a1, a2, a3, a4, a5};
            for (int i = 0; i < argc && i < 6; i++) {
                Str *sp = str_arg(args[i]);
                parts[n++] = sp->data;
            }
            if (n == 0) return tandem_str_new(".", 1);
            char *out = tandem_path_join(n, parts);
            Value r = tandem_str_new(out, strlen(out));
            free(out);
            return r;
        }
        case M_PATH_RESOLVE: {
            const char *parts[8];
            int n = 0;
            Value args[6] = {a0, a1, a2, a3, a4, a5};
            for (int i = 0; i < argc && i < 6; i++) {
                Str *sp = str_arg(args[i]);
                parts[n++] = sp->data;
            }
            if (n == 0) parts[n++] = ".";
            char *out = tandem_path_resolve(n, parts);
            Value r = tandem_str_new(out, strlen(out));
            free(out);
            return r;
        }
        case M_PATH_BASENAME: {
            Str *sp = str_arg(a0);
            char *out = tandem_path_basename(sp->data);
            Value r = tandem_str_new(out, strlen(out));
            free(out);
            return r;
        }
        case M_PATH_DIRNAME: {
            Str *sp = str_arg(a0);
            char *out = tandem_path_dirname(sp->data);
            Value r = tandem_str_new(out, strlen(out));
            free(out);
            return r;
        }
        case M_PATH_EXTNAME: {
            Str *sp = str_arg(a0);
            char *out = tandem_path_extname(sp->data);
            Value r = tandem_str_new(out, strlen(out));
            free(out);
            return r;
        }
        case M_PATH_NORMALIZE: {
            Str *sp = str_arg(a0);
            char *out = tandem_path_normalize(sp->data);
            Value r = tandem_str_new(out, strlen(out));
            free(out);
            return r;
        }
        case M_PATH_RELATIVE: {
            Str *from = str_arg(a0);
            Str *to = str_arg(a1);
            char *out = tandem_path_relative(from->data, to->data);
            Value r = tandem_str_new(out, strlen(out));
            free(out);
            return r;
        }
        case M_PATH_ISABSOLUTE: {
            Str *sp = str_arg(a0);
            return tandem_path_is_absolute(sp->data) ? V_TRUE : V_FALSE;
        }
        case M_PATH_SEP: return tandem_str_new("/", 1);
        case M_PATH_DELIMITER: return tandem_str_new(":", 1);

        // dyn: a library loaded at run time.
        // the host dispatch carries no span, so the site is the one generated
        // code recorded for the call in flight -- which is where the DynError
        // should point.
        case M_DYN_OPEN: return tandem_dyn_open(a0, tandem_here_line, tandem_here_col);
        case M_DYN_SYM: return tandem_dyn_sym(a0, a1, a2, tandem_here_line, tandem_here_col);
        case M_DYN_VALUE:
            return tandem_dyn_value(a0, a1, a2, tandem_here_line, tandem_here_col);
        case M_DYN_LIBS: return tandem_dyn_libs();

        // url
        case M_URL_PARSE: {
            Str *sp = str_arg(a0);
            return tandem_url_parse_value(sp->data);
        }
        case M_URL_FORMAT: {
            char *out = tandem_url_format_value(a0);
            Value r = tandem_str_new(out, strlen(out));
            free(out);
            return r;
        }
        case M_URL_ENCODE: {
            Str *sp = str_arg(a0);
            char *out = tandem_url_encode(sp->data, true);
            Value r = tandem_str_new(out, strlen(out));
            free(out);
            return r;
        }
        case M_URL_ENCODE_COMPONENT: {
            Str *sp = str_arg(a0);
            char *out = tandem_url_encode(sp->data, false);
            Value r = tandem_str_new(out, strlen(out));
            free(out);
            return r;
        }
        case M_URL_SEARCH_PARAMS: {
            Str *sp = str_arg(a0);
            return tandem_params_new(sp->data);
        }
        case M_URL_DECODE:
        case M_URL_DECODE_COMPONENT: {
            Str *sp = str_arg(a0);
            char *out = tandem_url_decode(sp->data);
            Value r = tandem_str_new(out, strlen(out));
            free(out);
            return r;
        }

        // The reference's file-URL pair. `pathToFileURL` answers the parsed URL
        // this runtime answers for every other URL -- there is no URL class here
        // -- and `fileURLToPath` takes that object or the href it carries.
        case M_URL2_PATH_TO_FILE_URL: {
            Str *sp = str_arg(a0);
            // The reference resolves the path first, so a relative path is
            // answered against the working directory rather than refused.
            const char *parts[1] = {sp->data};
            char *abs = tandem_path_resolve(1, parts);
            char *escaped = tandem_file_path_escape(abs);
            free(abs);
            size_t n = strlen(escaped) + 8;
            char *href = (char *)malloc(n);
            if (!href) abort();
            snprintf(href, n, "file://%s", escaped);
            free(escaped);
            Value out = tandem_url_parse_value(href);
            free(href);
            return out;
        }
        case M_URL2_FILE_URL_TO_PATH: {
            Str *href = NULL;
            if (is_str(a0)) {
                href = str_view(a0);
            } else if (is_objmap(a0) && tandem_objmap_has(a0, "href")) {
                Value h = tandem_objmap_get(a0, "href", 0, 0);
                if (is_str(h)) href = str_view(h);
            }
            if (!href)
                return url_type_error("Type error: url.fileURLToPath needs a file URL or the "
                                      "object url.parse answers");
            UrlParts u;
            if (!tandem_url_split(href->data, &u))
                return url_type_error("Type error: url.fileURLToPath got a malformed URL");
            if (strcmp(u.scheme, "file") != 0) {
                char why[128];
                snprintf(why, sizeof why,
                         "Type error: url.fileURLToPath needs a file: URL, not a %s: one",
                         u.scheme[0] ? u.scheme : "(none)");
                tandem_url_parts_clear(&u);
                return url_type_error(why);
            }
            // A host is a network location, and this runtime reads files on this
            // machine: the reference refuses every host but an empty one and
            // localhost, and so does this.
            if (u.host[0] && strcmp(u.host, "localhost") != 0) {
                tandem_url_parts_clear(&u);
                return url_type_error("Type error: url.fileURLToPath needs a file: URL whose "
                                      "host is empty or localhost");
            }
            // An escaped '/' would name a directory separator the URL does not
            // have, so the reference refuses the conversion rather than decoding
            // it into a path nobody wrote.
            for (const char *p = u.path; p[0] && p[1] && p[2]; p++) {
                if (p[0] == '%' && p[1] == '2' && (p[2] == 'f' || p[2] == 'F')) {
                    tandem_url_parts_clear(&u);
                    return url_type_error("Type error: url.fileURLToPath cannot convert a path "
                                          "with an encoded '/' (%2F)");
                }
            }
            size_t len = 0;
            char *path = tandem_uri_decode(u.path, true, &len);
            tandem_url_parts_clear(&u);
            if (!path) return V_UNDEF; // URIError has already been thrown
            Value r = tandem_str_new(path, len);
            free(path);
            return r;
        }

        // gzip
        case M_GZIP_COMPRESS:
        case M_ZLIB2_GZIP_SYNC: {
            Str *s = str_arg(a0);
            int level = zlib_level(a1, id == M_GZIP_COMPRESS ? "gzip.compress" : "zlib.gzipSync");
            if (tandem_exception_flag) return V_UNDEF;
            unsigned char *out = NULL;
            size_t n = 0;
            if (!tandem_gzip_deflate_level((const unsigned char *)s->data, s->len, level, &out,
                                           &n))
                tandem_panic("gzip.compress failed", 0, 0);
            Value r = tandem_str_new((const char *)out, n);
            free(out);
            return r;
        }
        case M_GZIP_DECOMPRESS:
        case M_ZLIB2_GUNZIP_SYNC: {
            // A decoder reads bytes it did not write, so a bad stream is a
            // catchable error rather than a panic that takes the program down.
            // Accept a byte array as well as a string: a network body arrives
            // as bytes and cannot always pass through UTF-8 unchanged.
            unsigned char *owned = NULL;
            const unsigned char *input = NULL;
            size_t input_len = 0;
            if (is_arr(a0)) {
                Arr *arr = as_arr(a0);
                input_len = arr->len;
                owned = (unsigned char *)malloc(input_len ? input_len : 1);
                if (!owned) tandem_panic("out of memory", 0, 0);
                for (uint32_t i = 0; i < arr->len; i++) {
                    double d = to_double(arr->data[i]);
                    owned[i] = (unsigned char)((long)d & 0xFF);
                }
                input = owned;
            } else {
                Str *s = str_arg(a0);
                input = (const unsigned char *)s->data;
                input_len = s->len;
            }
            unsigned char *out = NULL;
            size_t n = 0;
            if (!tandem_gzip_inflate(input, input_len, &out, &n)) {
                free(owned);
                tandem_throw(tandem_error_new(
                    "Type error: gzip.decompress got invalid gzip input"));
                return V_UNDEF;
            }
            free(owned);
            Value r = tandem_str_new((const char *)out, n);
            free(out);
            return r;
        }

        // zlib: raw DEFLATE and the zlib container around the same encoder.
        case M_ZLIB_DEFLATE:
        case M_ZLIB_DEFLATE_RAW:
        case M_ZLIB2_DEFLATE_SYNC:
        case M_ZLIB2_DEFLATE_RAW_SYNC: {
            bool wrap = id == M_ZLIB_DEFLATE || id == M_ZLIB2_DEFLATE_SYNC;
            const char *name = id == M_ZLIB2_DEFLATE_SYNC     ? "zlib.deflateSync"
                               : id == M_ZLIB2_DEFLATE_RAW_SYNC ? "zlib.deflateRawSync"
                               : wrap                           ? "zlib.deflate"
                                                                : "zlib.deflateRaw";
            Str *s = str_arg(a0);
            int level = zlib_level(a1, name);
            unsigned char *out = NULL;
            size_t n = 0;
            bool ok = wrap
                          ? tandem_zlib_deflate((const unsigned char *)s->data, s->len,
                                                level, &out, &n)
                          : tandem_deflate_raw((const unsigned char *)s->data, s->len,
                                               level, &out, &n);
            if (!ok) {
                char buf[160];
                snprintf(buf, sizeof buf, "%s: could not compress the input", name);
                tandem_throw(tandem_error_new(buf));
                return V_UNDEF;
            }
            Value r = tandem_str_new((const char *)out, n);
            free(out);
            return r;
        }
        // The reference's two checksums, over a running value the caller can
        // carry: zero starts a fresh one and a value a previous call answered
        // continues it, so a stream read in pieces checksums the same as the
        // whole buffer.
        case M_ZLIB2_CRC32:
        case M_ZLIB2_CRC32C: {
            Str *s = str_arg(a0);
            double seed = argc >= 2 && a1 != V_UNDEF
                              ? tandem_to_number(a1, "zlib.crc32 value", 0, 0)
                              : 0.0;
            uint32_t crc =
                id == M_ZLIB2_CRC32
                    ? tandem_crc32_run((uint32_t)seed, (const unsigned char *)s->data, s->len)
                    : tandem_crc32c_run((uint32_t)seed, (const unsigned char *)s->data,
                                        s->len);
            return from_double((double)crc);
        }

        case M_ZLIB_INFLATE:
        case M_ZLIB_INFLATE_RAW:
        case M_ZLIB2_INFLATE_SYNC:
        case M_ZLIB2_INFLATE_RAW_SYNC: {
            bool wrap = id == M_ZLIB_INFLATE || id == M_ZLIB2_INFLATE_SYNC;
            const char *name = id == M_ZLIB2_INFLATE_SYNC     ? "zlib.inflateSync"
                               : id == M_ZLIB2_INFLATE_RAW_SYNC ? "zlib.inflateRawSync"
                               : wrap                           ? "zlib.inflate"
                                                                : "zlib.inflateRaw";
            Str *s = str_arg(a0);
            unsigned char *out = NULL;
            size_t n = 0;
            bool ok = wrap
                          ? tandem_zlib_inflate((const unsigned char *)s->data, s->len, &out, &n)
                          : tandem_inflate_raw((const unsigned char *)s->data, s->len, &out, &n);
            if (!ok) {
                char buf[160];
                snprintf(buf, sizeof buf,
                         "%s: the input is not a valid %s stream", name,
                         wrap ? "zlib" : "DEFLATE");
                tandem_throw(tandem_error_new(buf));
                return V_UNDEF;
            }
            Value r = tandem_str_new((const char *)out, n);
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
            if (!is_str(a1)) return crypto_string_error("crypto.hmac", "key", a1);
            if (!is_str(a2)) return crypto_string_error("crypto.hmac", "message", a2);
            Str *key = str_view(a1);
            Str *msg = str_view(a2);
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
            // Both of these decide how strong the derived key is, so a value
            // out of range is refused rather than clamped: a caller who asked
            // for a million iterations and was given one, or asked for a
            // 4096-byte key and was given 1024, would store a hash that is
            // weaker than its own parameter claims and never know.
            double iterations = tandem_to_number(a3, "crypto.pbkdf2 iterations", 0, 0);
            double key_len = tandem_to_number(a4, "crypto.pbkdf2 keyLength", 0, 0);
            if (!(iterations >= 1 && iterations <= 1e9) || iterations != floor(iterations))
                return crypto_range_error("RangeError: crypto.pbkdf2 iterations must be "
                                          "a whole number from 1 to 1000000000");
            if (!(key_len >= 1 && key_len <= 1024) || key_len != floor(key_len))
                return crypto_range_error("RangeError: crypto.pbkdf2 keyLength must be "
                                          "a whole number from 1 to 1024");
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
            if (!is_str(a0)) return crypto_string_error("crypto.aesEncrypt", "key", a0);
            if (!is_str(a1)) return crypto_string_error("crypto.aesEncrypt", "iv", a1);
            if (!is_str(a2))
                return crypto_string_error("crypto.aesEncrypt", "plaintext", a2);
            bool has_aad = argc >= 4 && a3 != V_UNDEF;
            if (has_aad && !is_str(a3))
                return crypto_string_error("crypto.aesEncrypt", "additional data", a3);
            Str *key = str_view(a0);
            Str *iv = str_view(a1);
            Str *pt = str_view(a2);
            Str *aad = has_aad ? str_view(a3) : NULL;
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
            if (!is_str(a0)) return crypto_string_error("crypto.aesDecrypt", "key", a0);
            if (!is_str(a1)) return crypto_string_error("crypto.aesDecrypt", "iv", a1);
            if (!is_str(a2))
                return crypto_string_error("crypto.aesDecrypt", "ciphertext", a2);
            bool has_aad = argc >= 4 && a3 != V_UNDEF;
            if (has_aad && !is_str(a3))
                return crypto_string_error("crypto.aesDecrypt", "additional data", a3);
            Str *key = str_view(a0);
            Str *iv = str_view(a1);
            Str *data = str_view(a2);
            Str *aad = has_aad ? str_view(a3) : NULL;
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

        // ---- crypto: the reference's names -------------------------------
        //
        // The reference answers a Buffer for the two derived keys. Every
        // digest in this runtime answers a hex string, so these answer hex too
        // and the bytes are the reference's own -- which is what a case can
        // check against the reference's output rather than against itself.
        case M_CRYPTO2_RANDOM_UUID: {
            char buf[37];
            if (!tandem_uuid_v4(buf))
                tandem_panic("crypto: no secure random source is available", 0, 0);
            return tandem_str_new(buf, 36);
        }

        // pbkdf2Sync(password, salt, iterations, keyLength, digest): the
        // reference's argument order, which puts the digest last.
        case M_CRYPTO2_PBKDF2_SYNC: {
            Str *pw = str_arg(a0);
            Str *salt = str_arg(a1);
            double iterations = tandem_to_number(a2, "crypto.pbkdf2Sync iterations", 0, 0);
            double key_len = tandem_to_number(a3, "crypto.pbkdf2Sync keyLength", 0, 0);
            TandemHash algo;
            hash_algo(a4, &algo, "crypto.pbkdf2Sync");
            if (!(iterations >= 1 && iterations <= 1e9) || iterations != floor(iterations))
                return crypto_range_error("RangeError: crypto.pbkdf2Sync iterations must be "
                                          "a whole number from 1 to 1000000000");
            if (!(key_len >= 1 && key_len <= 1024) || key_len != floor(key_len))
                return crypto_range_error("RangeError: crypto.pbkdf2Sync keyLength must be "
                                          "a whole number from 1 to 1024");
            size_t n = (size_t)key_len;
            uint8_t *out = (uint8_t *)malloc(n);
            tandem_pbkdf2(algo, (const uint8_t *)pw->data, pw->len,
                          (const uint8_t *)salt->data, salt->len,
                          (uint32_t)iterations, out, n);
            Value r = hex_string(out, n);
            free(out);
            return r;
        }

        // hkdfSync(digest, ikm, salt, info, keyLength): HKDF as RFC 5869
        // writes it -- extract with the salt as the HMAC key, then expand one
        // block at a time over the previous block, the info and a counter.
        case M_CRYPTO2_HKDF_SYNC: {
            TandemHash algo;
            hash_algo(a0, &algo, "crypto.hkdfSync");
            Str *ikm = str_arg(a1);
            Str *salt = str_arg(a2);
            Str *info = str_arg(a3);
            double key_len = tandem_to_number(a4, "crypto.hkdfSync keyLength", 0, 0);
            size_t hlen = tandem_hash_size(algo);
            // 255 blocks is the format's own ceiling: the counter is one byte.
            if (!(key_len >= 1 && key_len <= (double)(255 * hlen)) ||
                key_len != floor(key_len))
                return crypto_range_error("RangeError: crypto.hkdfSync keyLength must be a "
                                          "whole number from 1 to 255 times the digest size");
            uint8_t prk[64];
            size_t prk_len = hlen;
            tandem_hmac(algo, (const uint8_t *)salt->data, salt->len,
                        (const uint8_t *)ikm->data, ikm->len, prk, &prk_len);
            size_t want = (size_t)key_len;
            uint8_t *okm = (uint8_t *)malloc(want);
            uint8_t block[64];
            size_t block_len = 0, done = 0;
            uint8_t counter = 1;
            while (done < want && counter) {
                size_t msg_len = block_len + info->len + 1;
                uint8_t *msg = (uint8_t *)malloc(msg_len);
                if (block_len) memcpy(msg, block, block_len);
                if (info->len) memcpy(msg + block_len, info->data, info->len);
                msg[msg_len - 1] = counter;
                block_len = hlen;
                tandem_hmac(algo, prk, prk_len, msg, msg_len, block, &block_len);
                free(msg);
                size_t take = want - done < block_len ? want - done : block_len;
                memcpy(okm + done, block, take);
                done += take;
                counter++;
            }
            Value r = hex_string(okm, want);
            free(okm);
            return r;
        }

        // timingSafeEqual(a, b): the reference refuses two inputs of different
        // lengths rather than answering false, because a length difference is a
        // caller's mistake, not a comparison result.
        case M_CRYPTO2_TIMING_SAFE_EQUAL: {
            Str *x = str_arg(a0);
            Str *y = str_arg(a1);
            if (x->len != y->len)
                return crypto_range_error("RangeError: crypto.timingSafeEqual inputs must "
                                          "have the same byte length");
            unsigned char diff = 0;
            for (uint32_t i = 0; i < x->len; i++)
                diff |= (unsigned char)(x->data[i] ^ y->data[i]);
            return diff == 0 ? V_TRUE : V_FALSE;
        }

        // getHashes: the digest names this runtime can actually take, rather
        // than the reference's list widened with names that answer nothing.
        case M_CRYPTO2_GET_HASHES: {
            static const char *const names[] = {"md5", "sha1", "sha256", "sha512"};
            Value arr = tandem_array_new(4);
            for (int i = 0; i < 4; i++)
                tandem_array_push(arr, tandem_str_new(names[i], strlen(names[i])));
            return arr;
        }

        // FIPS: this build has no validated module, so the flag records the
        // request and the crypto does not change -- which is exactly what the
        // reference does on a build without FIPS support.
        case M_CRYPTO2_GET_FIPS: return from_double(crypto_fips_requested ? 1.0 : 0.0);
        case M_CRYPTO2_SET_FIPS:
            crypto_fips_requested = (a0 == V_TRUE || (is_num(a0) && to_double(a0) != 0.0));
            return V_UNDEF;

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
        case M_MEM_COLLECT:
            tandem_gc_collect();
            return V_UNDEF;
        case M_MEM_LIVE:
            return from_double(tandem_gc_live_bytes());
        case M_MEM_STATS:
            return tandem_mem_stats();
        case M_MEM_VIEW:
            return tandem_manual_view(
                a0, tandem_to_number(a1, "memory.view", 0, 0), 0, 0);

        // typed buffer access
        case M_BUF_GET_BYTE:
            return tandem_buffer_get(self, 1,
                                     tandem_to_number(a0, "getByte", 0, 0), 0, 0);
        case M_BUF_SET_BYTE:
            tandem_buffer_set(self, 1, tandem_to_number(a0, "setByte", 0, 0), a1, 0, 0);
            return V_UNDEF;
        case M_BUF_GET_U16:
            return tandem_buffer_get(self, 2,
                                     tandem_to_number(a0, "getU16", 0, 0), 0, 0);
        case M_BUF_SET_U16:
            tandem_buffer_set(self, 2, tandem_to_number(a0, "setU16", 0, 0), a1, 0, 0);
            return V_UNDEF;
        case M_BUF_GET_U32:
            return tandem_buffer_get(self, 4,
                                     tandem_to_number(a0, "getU32", 0, 0), 0, 0);
        case M_BUF_SET_U32:
            tandem_buffer_set(self, 4, tandem_to_number(a0, "setU32", 0, 0), a1, 0, 0);
            return V_UNDEF;
        case M_BUF_GET_WORD:
            return tandem_buffer_get(self, 8,
                                     tandem_to_number(a0, "getWord", 0, 0), 0, 0);
        case M_BUF_SET_WORD:
            tandem_buffer_set(self, 8, tandem_to_number(a0, "setWord", 0, 0), a1, 0, 0);
            return V_UNDEF;
        case M_BUF_PTR:
            return tandem_buffer_ptr(self, 0, 0);
        case M_BUF_GET_PTR:
            return tandem_buffer_get_ptr(
                self, tandem_to_number(a0, "getPtr", 0, 0), 0, 0);
        case M_BUF_SET_PTR:
            tandem_buffer_set_ptr(
                self, tandem_to_number(a0, "setPtr", 0, 0), a1, 0, 0);
            return V_UNDEF;

        default:
            if ((id >= M_NET_MIN && id <= M_NET_MAX) ||
                (id >= M_NET2_MIN && id <= M_NET2_MAX))
                return tandem_net_method(id, argc, a0, a1, a2, a3, a4, a5);
            if (id >= M_DNS_MIN && id <= M_DNS_MAX)
                return tandem_dns_method(id, argc, a0, a1, a2, a3, a4, a5);
            if ((id >= M_HTTP_MIN && id <= M_HTTP_MAX) ||
                (id >= M_HTTP2_MIN && id <= M_HTTP2_MAX) ||
                (id >= M_HTTP3_MIN && id <= M_HTTP3_MAX))
                return tandem_http_method(id, argc, a0, a1, a2, a3, a4, a5);
            if ((id >= M_WS_MIN && id <= M_WS_MAX) ||
                (id >= M_WS2_MIN && id <= M_WS2_MAX))
                return tandem_ws_method(id, argc, a0, a1, a2, a3, a4, a5);
            if (id >= M_H2_MIN && id <= M_H2_MAX)
                return tandem_h2_method(id, argc, a0, a1, a2, a3, a4, a5);
            if ((id >= M_FS_MIN && id <= M_FS_MAX) ||
                (id >= M_FS2_MIN && id <= M_FS2_MAX) ||
                (id >= M_FS_JOB_MIN && id <= M_FS_JOB_MAX) ||
                (id >= M_FS_TEMP_MIN && id <= M_FS_TEMP_MAX) ||
                id == M_FS_SCAN_FILES_ASYNC || id == M_FS_RMDIR_ASYNC)
                return tandem_fs_method(id, argc, a0, a1, a2, a3, a4, a5);
            if (id >= M_OS_MIN && id <= M_OS_MAX)
                return tandem_os_method(id, argc, a0, a1, a2, a3, a4, a5);
            if (id >= M_STREAM_MIN && id <= M_STREAM_MAX)
                return tandem_stream_method(id, argc, a0, a1, a2, a3, a4, a5);
            if (id >= M_TAR_MIN && id <= M_TAR_MAX)
                return tandem_tar_method(id, argc, a0, a1, a2);
            if (id >= M_ZIP_MIN && id <= M_ZIP_MAX)
                return tandem_zip_method(id, argc, a0, a1, a2);
            if (id >= M_LZ4_MIN && id <= M_LZ4_MAX)
                return tandem_lz4_method(id, argc, a0, a1, a2);
            if (id >= M_SNAPPY_MIN && id <= M_SNAPPY_MAX)
                return tandem_snappy_method(id, argc, a0, a1, a2);
            if (id >= M_ZSTD_MIN && id <= M_ZSTD_MAX)
                return tandem_zstd_method(id, argc, a0, a1, a2);
            if (id >= M_XZ_MIN && id <= M_XZ_MAX)
                return tandem_xz_method(id, argc, a0, a1, a2);
            if (id >= M_CSV_MIN && id <= M_CSV_MAX)
                return tandem_csv_method(id, argc, a0, a1, a2);
            if (id >= M_TOML_MIN && id <= M_TOML_MAX)
                return tandem_toml_method(id, argc, a0, a1, a2);
            if (id >= M_CBOR_MIN && id <= M_CBOR_MAX)
                return tandem_cbor_method(id, argc, a0, a1, a2);
            if (id >= M_MSGPACK_MIN && id <= M_MSGPACK_MAX)
                return tandem_msgpack_method(id, argc, a0, a1, a2);
            if (id >= M_YAML_MIN && id <= M_YAML_MAX)
                return tandem_yaml_method(id, argc, a0, a1, a2);
            if (id >= M_PROTO_MIN && id <= M_PROTO_MAX)
                return tandem_proto_method(id, argc, a0, a1, a2);
            if (id >= M_MD_MIN && id <= M_MD_MAX)
                return tandem_md_method(id, argc, a0, a1, a2);
            if (id >= M_TOON_MIN && id <= M_TOON_MAX)
                return tandem_toon_method(id, argc, a0, a1, a2);
            if (id >= M_CRUSH_MIN && id <= M_CRUSH_MAX)
                return tandem_crush_method(id, argc, a0, a1, a2);
            if (id >= M_JSTREAM_MIN && id <= M_JSTREAM_MAX)
                return tandem_jstream_method(id, argc, a0, a1, a2);
            if (id >= M_PROCESS_MIN && id <= M_PROCESS_MAX)
                return tandem_process_method(id, argc, a0, a1, a2, a3, a4, a5);
            if (id >= M_IMAGE_MIN && id <= M_IMAGE_MAX)
                return tandem_image_method(id, argc, a0, a1, a2, a3, a4, a5);
            if (id >= M_CANVAS_MIN && id <= M_CANVAS_MAX)
                return tandem_canvas_method(id, argc, a0, a1, a2, a3, a4, a5);
            tandem_panic("Type error: unknown host method", 0, 0);
            return V_UNDEF;
#else
        default: return V_UNDEF;
#endif
    }
}
