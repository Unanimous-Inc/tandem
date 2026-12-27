// TOML: tables, dotted keys, arrays, inline tables and the four scalars.
//
// A document is key/value pairs and table headers. `[a.b]` makes the table a
// keyed by b inside a; dotted keys (`a.b = 1`) do the same on one line; `[[a]]`
// appends to an array of tables. Values are a basic string ("..." with the
// usual escapes), a literal string ('...'), an integer, a float, a boolean, an
// array, or an inline table. A date or time is kept as the text it was written
// with, because the reader has no date value to hand back.
//
// The shape is the object Tandem already has, so a program walks a parsed
// document the way it walks JSON.

#include "tandem.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *s;
    size_t n, i;
    bool failed;
    int depth;
} Toml;

#define TOML_MAX_DEPTH 128

static void toml_ws(Toml *p) {
    while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t')) p->i++;
}

static bool toml_nl(Toml *p) {
    toml_ws(p);
    if (p->i < p->n && p->s[p->i] == '#') {
        while (p->i < p->n && p->s[p->i] != '\n') p->i++;
    }
    if (p->i < p->n && p->s[p->i] == '\r') p->i++;
    if (p->i < p->n && p->s[p->i] == '\n') {
        p->i++;
        return true;
    }
    return false;
}

static void toml_fail(Toml *p, const char *msg) {
    if (p->failed) return;
    p->failed = true;
    char buf[160];
    snprintf(buf, sizeof buf, "toml: %s", msg);
    tandem_throw(tandem_error_new(buf));
}

static Value toml_string(Toml *p) {
    char quote = p->s[p->i++];
    size_t cap = 32, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        toml_fail(p, "out of memory");
        return V_UNDEF;
    }
    while (p->i < p->n && p->s[p->i] != quote) {
        char c = p->s[p->i++];
        if (quote == '"' && c == '\\' && p->i < p->n) {
            char e = p->s[p->i++];
            switch (e) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            case 'u':
            case 'U': {
                int digits = e == 'u' ? 4 : 8;
                unsigned cp = 0;
                for (int k = 0; k < digits && p->i < p->n; k++) {
                    char h = p->s[p->i++];
                    cp = cp * 16 + (unsigned)(h >= '0' && h <= '9' ? h - '0'
                                              : h >= 'a' && h <= 'f' ? h - 'a' + 10
                                              : h >= 'A' && h <= 'F' ? h - 'A' + 10 : 0);
                }
                // Encode the code point as UTF-8.
                char u[4];
                int ul = 0;
                if (cp < 0x80) u[ul++] = (char)cp;
                else if (cp < 0x800) {
                    u[ul++] = (char)(0xC0 | (cp >> 6));
                    u[ul++] = (char)(0x80 | (cp & 0x3F));
                } else if (cp < 0x10000) {
                    u[ul++] = (char)(0xE0 | (cp >> 12));
                    u[ul++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                    u[ul++] = (char)(0x80 | (cp & 0x3F));
                } else {
                    u[ul++] = (char)(0xF0 | (cp >> 18));
                    u[ul++] = (char)(0x80 | ((cp >> 12) & 0x3F));
                    u[ul++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                    u[ul++] = (char)(0x80 | (cp & 0x3F));
                }
                for (int k = 0; k < ul; k++) {
                    if (len + 1 > cap) {
                        cap *= 2;
                        buf = (char *)realloc(buf, cap);
                    }
                    buf[len++] = u[k];
                }
                continue;
            }
            default: c = e; break;
            }
        }
        if (len + 1 > cap) {
            cap *= 2;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) {
                free(buf);
                toml_fail(p, "out of memory");
                return V_UNDEF;
            }
            buf = nb;
        }
        buf[len++] = c;
    }
    if (p->i >= p->n || p->s[p->i] != quote) {
        free(buf);
        toml_fail(p, "a string is not closed");
        return V_UNDEF;
    }
    p->i++;
    Value v = tandem_str_new(buf, len);
    free(buf);
    return v;
}

static Value toml_value(Toml *p);

static Value toml_array_inner(Toml *p);

static Value toml_array(Toml *p) {
    if (p->depth >= TOML_MAX_DEPTH) {
        toml_fail(p, "the document nests too deeply");
        return V_UNDEF;
    }
    p->depth++;
    Value v = toml_array_inner(p);
    p->depth--;
    return v;
}

static Value toml_array_inner(Toml *p) {
    p->i++; // [
    Value arr = tandem_array_new(4);
    for (;;) {
        while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t' || p->s[p->i] == '\n' ||
                               p->s[p->i] == '\r'))
            p->i++;
        if (p->i < p->n && p->s[p->i] == '#') {
            while (p->i < p->n && p->s[p->i] != '\n') p->i++;
            continue;
        }
        if (p->i >= p->n) {
            toml_fail(p, "an array is not closed");
            return V_UNDEF;
        }
        if (p->s[p->i] == ']') {
            p->i++;
            return arr;
        }
        Value v = toml_value(p);
        if (p->failed) return V_UNDEF;
        tandem_array_push(arr, v);
        while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t' || p->s[p->i] == '\n' ||
                               p->s[p->i] == '\r'))
            p->i++;
        if (p->i < p->n && p->s[p->i] == ',') {
            p->i++;
            continue;
        }
        if (p->i < p->n && p->s[p->i] == ']') {
            p->i++;
            return arr;
        }
        toml_fail(p, "an array needs a comma or a closing bracket");
        return V_UNDEF;
    }
}

static void toml_key_path(Toml *p, char ***parts, size_t **lens, size_t *count);

static Value toml_inline_inner(Toml *p);

static Value toml_inline(Toml *p) {
    if (p->depth >= TOML_MAX_DEPTH) {
        toml_fail(p, "the document nests too deeply");
        return V_UNDEF;
    }
    p->depth++;
    Value v = toml_inline_inner(p);
    p->depth--;
    return v;
}

static Value toml_inline_inner(Toml *p) {
    p->i++; // {
    Value obj = tandem_objmap_new();
    for (;;) {
        toml_ws(p);
        if (p->i >= p->n) {
            toml_fail(p, "an inline table is not closed");
            return V_UNDEF;
        }
        if (p->s[p->i] == '}') {
            p->i++;
            return obj;
        }
        char **parts = NULL;
        size_t *lens = NULL, count = 0;
        toml_key_path(p, &parts, &lens, &count);
        if (p->failed) return V_UNDEF;
        toml_ws(p);
        if (p->i >= p->n || p->s[p->i] != '=') {
            for (size_t k = 0; k < count; k++) free(parts[k]);
            free(parts);
            free(lens);
            toml_fail(p, "a key needs =");
            return V_UNDEF;
        }
        p->i++;
        Value v = toml_value(p);
        if (p->failed) return V_UNDEF;
        Value cur = obj;
        for (size_t k = 0; k + 1 < count; k++) {
            Value next = tandem_member_get_optional(cur, parts[k], 0, 0);
            if (!is_objmap(next)) {
                next = tandem_objmap_new();
                tandem_objmap_set(cur, parts[k], next);
            }
            cur = next;
        }
        Value existing = tandem_member_get_optional(cur, parts[count - 1], 0, 0);
        if (tandem_objmap_has(cur, parts[count - 1])) {
            (void)existing;
        }
        tandem_objmap_set(cur, parts[count - 1], v);
        for (size_t k = 0; k < count; k++) free(parts[k]);
        free(parts);
        free(lens);
        toml_ws(p);
        if (p->i < p->n && p->s[p->i] == ',') {
            p->i++;
            continue;
        }
    }
}

static Value toml_value(Toml *p) {
    toml_ws(p);
    if (p->i >= p->n) {
        toml_fail(p, "a value is missing");
        return V_UNDEF;
    }
    char c = p->s[p->i];
    if (c == '"' || c == '\'') return toml_string(p);
    if (c == '[') return toml_array(p);
    if (c == '{') return toml_inline(p);
    // A bare token: number, boolean, or a date/time kept as text.
    size_t start = p->i;
    while (p->i < p->n && p->s[p->i] != ',' && p->s[p->i] != ']' && p->s[p->i] != '}' &&
           p->s[p->i] != '\n' && p->s[p->i] != '\r' && p->s[p->i] != '#')
        p->i++;
    size_t end = p->i;
    while (end > start && (p->s[end - 1] == ' ' || p->s[end - 1] == '\t')) end--;
    size_t len = end - start;
    if (len == 0) {
        toml_fail(p, "a value is missing");
        return V_UNDEF;
    }
    if (len == 4 && memcmp(p->s + start, "true", 4) == 0) return V_TRUE;
    if (len == 5 && memcmp(p->s + start, "false", 5) == 0) return V_FALSE;
    // A date or time (2024-01-02, 03:04:05, 2024-01-02T03:04:05Z) is kept as text.
    bool date = false;
    for (size_t k = start; k < end; k++)
        if (p->s[k] == '-' || p->s[k] == ':') date = true;
    if (!date) {
        char buf[128];
        if (len < sizeof buf) {
            size_t w = 0;
            for (size_t k = start; k < end && w + 1 < sizeof buf; k++)
                if (p->s[k] != '_') buf[w++] = p->s[k];
            buf[w] = 0;
            char *endp = NULL;
            bool floaty = strpbrk(buf, ".eE") != NULL;
            if (w > 0 && !(buf[0] == '0' && (buf[1] == 'x' || buf[1] == 'o' || buf[1] == 'b'))) {
                double d = strtod(buf, &endp);
                if (endp && *endp == 0) {
                    if (floaty) return from_double(d);
                    return from_double((double)(long long)d);
                }
            }
        }
    }
    return tandem_str_new(p->s + start, len);
}

// A key, or a dotted key: bare, basic-quoted or literal-quoted parts.
static void toml_key_path(Toml *p, char ***parts, size_t **lens, size_t *count) {
    *parts = NULL;
    *lens = NULL;
    *count = 0;
    for (;;) {
        toml_ws(p);
        size_t start, len;
        if (p->i < p->n && (p->s[p->i] == '"' || p->s[p->i] == '\'')) {
            char quote = p->s[p->i++];
            start = p->i;
            while (p->i < p->n && p->s[p->i] != quote) p->i++;
            len = p->i - start;
            if (p->i < p->n) p->i++;
        } else {
            start = p->i;
            while (p->i < p->n &&
                   (p->s[p->i] == '_' || p->s[p->i] == '-' ||
                    (p->s[p->i] >= 'a' && p->s[p->i] <= 'z') ||
                    (p->s[p->i] >= 'A' && p->s[p->i] <= 'Z') ||
                    (p->s[p->i] >= '0' && p->s[p->i] <= '9')))
                p->i++;
            len = p->i - start;
        }
        if (len == 0) {
            toml_fail(p, "a key is missing");
            return;
        }
        *parts = (char **)realloc(*parts, (*count + 1) * sizeof(char *));
        *lens = (size_t *)realloc(*lens, (*count + 1) * sizeof(size_t));
        (*parts)[*count] = (char *)malloc(len + 1);
        memcpy((*parts)[*count], p->s + start, len);
        (*parts)[*count][len] = 0;
        (*lens)[*count] = len;
        (*count)++;
        toml_ws(p);
        if (p->i < p->n && p->s[p->i] == '.') {
            p->i++;
            continue;
        }
        return;
    }
}

// toml.parse(text) -> the document as objects, arrays and scalars.
static Value toml_parse(Value v) {
    if (!is_str(v)) {
        tandem_throw(tandem_error_new("Type error: toml.parse expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(v);
    Toml p = {s->data, s->len, 0, false, 0};
    Value root = tandem_objmap_new();
    Value table = root;
    // The path of the current table, so a nested key lands in the right place.
    char **path = NULL;
    size_t *path_len = NULL;
    size_t path_count = 0;

    for (;;) {
        toml_ws(&p);
        if (p.i < p.n && p.s[p.i] == '#') {
            while (p.i < p.n && p.s[p.i] != '\n') p.i++;
        }
        if (p.i >= p.n) break;
        if (p.s[p.i] == '\n' || p.s[p.i] == '\r') {
            toml_nl(&p);
            continue;
        }
        if (p.s[p.i] == '[') {
            bool array_of_tables = p.i + 1 < p.n && p.s[p.i + 1] == '[';
            p.i += array_of_tables ? 2 : 1;
            char **parts = NULL;
            size_t *lens = NULL, count = 0;
            toml_key_path(&p, &parts, &lens, &count);
            if (p.failed) goto fail;
            toml_ws(&p);
            if (p.i + (array_of_tables ? 1 : 0) >= p.n ||
                p.s[p.i] != ']' ||
                (array_of_tables && (p.i + 1 >= p.n || p.s[p.i + 1] != ']'))) {
                toml_fail(&p, "a table header is not closed");
                goto fail;
            }
            p.i += array_of_tables ? 2 : 1;
            toml_nl(&p);

            Value cur = root;
            for (size_t k = 0; k < count; k++) {
                Value next;
                if (k + 1 == count && array_of_tables) {
                    Value arr = tandem_member_get_optional(cur, parts[k], 0, 0);
                    if (!is_arr(arr)) {
                        arr = tandem_array_new(4);
                        tandem_objmap_set(cur, parts[k], arr);
                    }
                    Value fresh = tandem_objmap_new();
                    tandem_array_push(arr, fresh);
                    next = fresh;
                } else {
                    next = tandem_member_get_optional(cur, parts[k], 0, 0);
                    if (is_arr(next)) {
                        // A table under an array of tables is the last element.
                        Arr *a = as_arr(next);
                        next = a->len ? a->data[a->len - 1] : tandem_objmap_new();
                    }
                    if (!is_objmap(next)) {
                        next = tandem_objmap_new();
                        tandem_objmap_set(cur, parts[k], next);
                    }
                }
                cur = next;
            }
            table = cur;
            for (size_t k = 0; k < path_count; k++) free(path[k]);
            free(path);
            free(path_len);
            path = parts;
            path_len = lens;
            path_count = count;
            continue;
        }
        char **parts = NULL;
        size_t *lens = NULL, count = 0;
        toml_key_path(&p, &parts, &lens, &count);
        if (p.failed) goto fail;
        toml_ws(&p);
        if (p.i >= p.n || p.s[p.i] != '=') {
            toml_fail(&p, "a key needs =");
            goto fail;
        }
        p.i++;
        Value val = toml_value(&p);
        if (p.failed) goto fail;
        Value cur = table;
        for (size_t k = 0; k + 1 < count; k++) {
            Value next = tandem_member_get_optional(cur, parts[k], 0, 0);
            if (!is_objmap(next)) {
                next = tandem_objmap_new();
                tandem_objmap_set(cur, parts[k], next);
            }
            cur = next;
        }
        tandem_objmap_set(cur, parts[count - 1], val);
        for (size_t k = 0; k < count; k++) free(parts[k]);
        free(parts);
        free(lens);
        toml_nl(&p);
    }
    for (size_t k = 0; k < path_count; k++) free(path[k]);
    free(path);
    free(path_len);
    return root;
fail:
    return V_UNDEF;
}

Value tandem_toml_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a1;
    (void)a2;
    switch (id) {
    case M_TOML_PARSE:
        return toml_parse(a0);
    default:
        tandem_throw(tandem_error_new("toml: unknown method"));
        return V_UNDEF;
    }
}
