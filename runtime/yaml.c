// YAML: the block subset documents are written in, read into objects and arrays.
//
// A document is lines. A mapping is `key: value` at an indentation; a value
// that is empty starts a nested block at a deeper indentation, which is a
// mapping or a sequence of `- ` items. A sequence item may be a scalar, an
// inline `key: value` that starts a mapping, or an empty dash that starts a
// nested block. Scalars are plain, single-quoted or double-quoted (with the
// JSON escapes), `|` and `>` block scalars, and the plain words null, true and
// false and numbers.
//
// This is the subset that configuration files and front matter use; anchors,
// tags and multi-document streams are refused with a reason rather than
// guessed at.

#include "tandem.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    char *text;   // the line with its trailing spaces cut
    int indent;
    int line_no;
} YLine;

typedef struct {
    YLine *lines;
    int count;
    int at;
    int depth;
} YDoc;

#define YAML_MAX_DEPTH 128

static void yaml_fail(int line_no, const char *msg) {
    char buf[160];
    snprintf(buf, sizeof buf, "yaml: line %d: %s", line_no, msg);
    tandem_throw(tandem_error_new(buf));
}

// A line with leading spaces counted and trailing spaces cut. Tabs in the
// indentation are refused: YAML forbids them and a reader that guessed would
// put fields in the wrong place.
static bool yaml_split(const char *text, size_t len, YLine *out) {
    int i = 0;
    while ((size_t)i < len && text[i] == ' ') i++;
    if ((size_t)i < len && text[i] == '\t') return false;
    out->indent = i;
    size_t end = len;
    while (end > 0 && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r'))
        end--;
    size_t start = (size_t)i;
    // A comment is a # at the start of the content or after a space.
    size_t hash = end;
    for (size_t k = start; k < end; k++) {
        if (text[k] == '#' && (k == start || text[k - 1] == ' ' || text[k - 1] == '\t')) {
            hash = k;
            break;
        }
    }
    end = hash;
    while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t')) end--;
    if (end < start) end = start;
    out->text = (char *)malloc(end - start + 1);
    if (!out->text) return false;
    memcpy(out->text, text + start, end - start);
    out->text[end - start] = 0;
    return true;
}

// The index of the ':' that separates a key from its value, or -1. A colon
// inside quotes does not count, and a key may be quoted.
static int yaml_colon(const char *s) {
    int i = 0;
    if (s[0] == '"' || s[0] == '\'') {
        char q = s[0];
        for (i = 1; s[i]; i++) {
            if (q == '"' && s[i] == '\\' && s[i + 1]) {
                i++;
                continue;
            }
            if (s[i] == q) break;
        }
        if (!s[i]) return -1;
        i++;
        while (s[i] == ' ') i++;
        return s[i] == ':' && (s[i + 1] == ' ' || s[i + 1] == 0) ? i : -1;
    }
    int depth = 0;
    for (i = 0; s[i]; i++) {
        if (s[i] == '[' || s[i] == '{') depth++;
        else if (s[i] == ']' || s[i] == '}') depth--;
        else if (s[i] == ':' && depth == 0 && (s[i + 1] == ' ' || s[i + 1] == 0)) return i;
    }
    return -1;
}

static Value yaml_scalar(const char *s, int line_no);

// A quoted string with YAML's escapes.
static Value yaml_quoted(const char *s, size_t *used, int line_no) {
    char q = s[0];
    size_t cap = 32, len = 0;
    char *buf = (char *)malloc(cap);
    size_t i = 1;
    for (; s[i]; i++) {
        char c = s[i];
        if (c == q) {
            if (q == '\'' && s[i + 1] == '\'') {
                c = '\'';
                i++;
            } else {
                i++;
                break;
            }
        } else if (q == '"' && c == '\\' && s[i + 1]) {
            char e = s[++i];
            switch (e) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case '0': c = 0; break;
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            case '/': c = '/'; break;
            default:
                free(buf);
                yaml_fail(line_no, "an unknown escape in a quoted string");
                return V_UNDEF;
            }
        }
        if (len + 1 >= cap) {
            cap *= 2;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) {
                free(buf);
                yaml_fail(line_no, "out of memory");
                return V_UNDEF;
            }
            buf = nb;
        }
        buf[len++] = c;
    }
    Value v = tandem_str_new(buf, len);
    free(buf);
    if (used) *used = i;
    return v;
}

// [a, b] and {k: v} in a single scalar position (a flow collection).
static Value yaml_flow_inner(const char *s, int line_no);

static Value yaml_flow(const char *s, int line_no) {
    static int flow_depth;
    if (flow_depth >= YAML_MAX_DEPTH) {
        yaml_fail(line_no, "the document nests too deeply");
        return V_UNDEF;
    }
    flow_depth++;
    Value v = yaml_flow_inner(s, line_no);
    flow_depth--;
    return v;
}

static Value yaml_flow_inner(const char *s, int line_no) {
    if (s[0] == '[') {
        Value arr = tandem_array_new(4);
        const char *p = s + 1;
        while (*p) {
            while (*p == ' ' || *p == '\t') p++;
            if (*p == ']') return arr;
            if (*p == '"' || *p == '\'') {
                size_t used = 0;
                Value v = yaml_quoted(p, &used, line_no);
                tandem_array_push(arr, v);
                p += used;
            } else {
                const char *start = p;
                int depth = 0;
                while (*p && !(*p == ',' && depth == 0) && !(*p == ']' && depth == 0)) {
                    if (*p == '[' || *p == '{') depth++;
                    if (*p == ']' || *p == '}') depth--;
                    p++;
                }
                char tmp[512];
                size_t n = (size_t)(p - start);
                if (n >= sizeof tmp) n = sizeof tmp - 1;
                memcpy(tmp, start, n);
                tmp[n] = 0;
                while (n > 0 && tmp[n - 1] == ' ') tmp[--n] = 0;
                tandem_array_push(arr, yaml_scalar(tmp, line_no));
            }
            while (*p == ' ' || *p == '\t') p++;
            if (*p == ',') p++;
        }
        yaml_fail(line_no, "an array is not closed");
        return V_UNDEF;
    }
    if (s[0] == '{') {
        Value obj = tandem_objmap_new();
        const char *p = s + 1;
        while (*p) {
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '}') return obj;
            const char *ks = p;
            while (*p && *p != ':' && *p != '}') p++;
            char key[128];
            size_t kn = (size_t)(p - ks);
            if (kn >= sizeof key) kn = sizeof key - 1;
            memcpy(key, ks, kn);
            key[kn] = 0;
            while (kn > 0 && key[kn - 1] == ' ') key[--kn] = 0;
            if (*p == ':') p++;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '"' || *p == '\'') {
                size_t used = 0;
                Value v = yaml_quoted(p, &used, line_no);
                tandem_objmap_set(obj, key, v);
                p += used;
            } else {
                const char *vs = p;
                while (*p && *p != ',' && *p != '}') p++;
                char tmp[256];
                size_t vn = (size_t)(p - vs);
                if (vn >= sizeof tmp) vn = sizeof tmp - 1;
                memcpy(tmp, vs, vn);
                tmp[vn] = 0;
                while (vn > 0 && tmp[vn - 1] == ' ') tmp[--vn] = 0;
                tandem_objmap_set(obj, key, yaml_scalar(tmp, line_no));
            }
            while (*p == ' ' || *p == '\t') p++;
            if (*p == ',') p++;
        }
        yaml_fail(line_no, "a mapping is not closed");
        return V_UNDEF;
    }
    return yaml_scalar(s, line_no);
}

static Value yaml_scalar(const char *s, int line_no) {
    while (*s == ' ') s++;
    if (s[0] == '"' || s[0] == '\'') return yaml_quoted(s, NULL, line_no);
    if (s[0] == '[' || s[0] == '{') return yaml_flow(s, line_no);
    if (strcmp(s, "null") == 0 || strcmp(s, "~") == 0 || s[0] == 0) return V_NULL;
    if (strcmp(s, "true") == 0 || strcmp(s, "True") == 0 || strcmp(s, "TRUE") == 0) return V_TRUE;
    if (strcmp(s, "false") == 0 || strcmp(s, "False") == 0 || strcmp(s, "FALSE") == 0) return V_FALSE;
    // A number: all digits with an optional sign, or a decimal with an E.
    bool numeric = s[0] != 0;
    bool floaty = false;
    for (const char *p = s; *p && numeric; p++) {
        if (*p == '.' || *p == 'e' || *p == 'E') floaty = true;
        else if (!((*p >= '0' && *p <= '9') || *p == '+' || *p == '-')) numeric = false;
    }
    if (numeric) {
        char *end = NULL;
        double d = strtod(s, &end);
        if (end && *end == 0) {
            if (floaty) return from_double(d);
            return from_double((double)(long long)d);
        }
    }
    return tandem_str_new(s, strlen(s));
}

static Value yaml_block(YDoc *d, int indent);

// A block scalar after `|` (keep) or `>` (fold): the following lines that are
// indented deeper than the key belong to it.
static Value yaml_block_scalar(YDoc *d, int indent, bool fold, int line_no) {
    size_t cap = 128, len = 0;
    char *buf = (char *)malloc(cap);
    int base = -1;
    bool first = true;
    while (d->at < d->count) {
        YLine *l = &d->lines[d->at];
        if (l->indent <= indent && l->text[0] != 0) break;
        if (l->text[0] == 0 && first) {
            // A leading empty line inside a block scalar is an empty line.
        }
        if (base < 0 && l->text[0] != 0) base = l->indent;
        if (l->text[0] != 0 && base >= 0 && l->indent < base) break;
        int skip = base >= 0 ? base : indent + 1;
        size_t n = 0;
        if (fold && !first) buf[len++] = l->text[0] != 0 ? ' ' : '\n';
        if (l->text[0] != 0) {
            int lead = 0;
            while (lead < skip && l->text[lead] == ' ') lead++;
            n = strlen(l->text) - (size_t)lead;
            if (len + n + 2 > cap) {
                while (len + n + 2 > cap) cap *= 2;
                buf = (char *)realloc(buf, cap);
            }
            memcpy(buf + len, l->text + lead, n);
            len += n;
        }
        if (!fold) buf[len++] = '\n';
        first = false;
        d->at++;
    }
    (void)line_no;
    if (!fold && len > 0 && buf[len - 1] == '\n') len--;
    Value v = tandem_str_new(buf, len);
    free(buf);
    return v;
}

static Value yaml_block_inner(YDoc *d, int indent);

static Value yaml_block(YDoc *d, int indent) {
    if (d->depth >= YAML_MAX_DEPTH) {
        int line = d->at < d->count ? d->lines[d->at].line_no : 0;
        yaml_fail(line, "the document nests too deeply");
        return V_UNDEF;
    }
    d->depth++;
    Value v = yaml_block_inner(d, indent);
    d->depth--;
    return v;
}

static Value yaml_block_inner(YDoc *d, int indent) {
    if (d->at >= d->count) return V_NULL;
    YLine *first = &d->lines[d->at];
    if (first->indent < indent) return V_NULL;
    if (first->text[0] == '-' && (first->text[1] == ' ' || first->text[1] == 0)) {
        Value arr = tandem_array_new(4);
        while (d->at < d->count) {
            YLine *l = &d->lines[d->at];
            if (l->indent != first->indent || l->text[0] != '-' ||
                (l->text[1] != ' ' && l->text[1] != 0))
                break;
            const char *rest = l->text + 1;
            while (*rest == ' ') rest++;
            int line_no = l->line_no;
            d->at++;
            if (*rest == 0) {
                // An empty dash: the item is the block below it.
                tandem_array_push(arr, yaml_block(d, l->indent + 1));
                continue;
            }
            int colon = yaml_colon(rest);
            if (colon > 0) {
                // `- key: value` starts a mapping whose first key sits at the
                // dash's column plus two.
                char key[256];
                size_t kn = (size_t)colon;
                const char *ks = rest;
                if (ks[0] == '"' || ks[0] == '\'') {
                    ks++;
                    kn -= 2;
                    if (colon > 1 && rest[colon - 1] == '"') kn = (size_t)colon - 2;
                    if (colon > 1 && rest[colon - 1] == '\'') kn = (size_t)colon - 2;
                }
                if (kn >= sizeof key) kn = sizeof key - 1;
                memcpy(key, ks, kn);
                key[kn] = 0;
                while (kn > 0 && key[kn - 1] == ' ') key[--kn] = 0;
                Value obj = tandem_objmap_new();
                const char *vs = rest + colon + 1;
                while (*vs == ' ') vs++;
                if (*vs == 0) {
                    tandem_objmap_set(obj, key, yaml_block(d, l->indent + 2));
                } else if (vs[0] == '|' || vs[0] == '>') {
                    tandem_objmap_set(obj, key, yaml_block_scalar(d, l->indent, vs[0] == '>', line_no));
                } else {
                    tandem_objmap_set(obj, key, yaml_scalar(vs, line_no));
                    // Further keys of the same item are indented at the item's
                    // column and read as the rest of this mapping.
                }
                // Read the rest of the mapping at the item's indentation.
                while (d->at < d->count && d->lines[d->at].indent > l->indent) {
                    YLine *k = &d->lines[d->at];
                    int c2 = yaml_colon(k->text);
                    if (c2 <= 0) break;
                    char key2[256];
                    size_t n2 = (size_t)c2;
                    if (n2 >= sizeof key2) {
                        yaml_fail(k->line_no, "the key is too long");
                        return V_UNDEF;
                    }
                    memcpy(key2, k->text, n2);
                    key2[n2] = 0;
                    while (n2 > 0 && key2[n2 - 1] == ' ') key2[--n2] = 0;
                    if (key2[0] == '"' || key2[0] == '\'') {
                        memmove(key2, key2 + 1, n2 - 1);
                        key2[n2 - 2] = 0;
                    }
                    const char *v2 = k->text + c2 + 1;
                    while (*v2 == ' ') v2++;
                    int k_indent = k->indent;
                    int k_line = k->line_no;
                    d->at++;
                    if (*v2 == 0) tandem_objmap_set(obj, key2, yaml_block(d, k_indent + 1));
                    else if (v2[0] == '|' || v2[0] == '>')
                        tandem_objmap_set(obj, key2, yaml_block_scalar(d, k_indent, v2[0] == '>', k_line));
                    else tandem_objmap_set(obj, key2, yaml_scalar(v2, k_line));
                }
                tandem_array_push(arr, obj);
            } else {
                tandem_array_push(arr, yaml_scalar(rest, line_no));
            }
        }
        return arr;
    }
    Value obj = tandem_objmap_new();
    while (d->at < d->count) {
        YLine *l = &d->lines[d->at];
        if (l->indent < first->indent) break;
        if (l->indent > first->indent) {
            yaml_fail(l->line_no, "unexpected indentation");
            return V_UNDEF;
        }
        if (l->text[0] == '-' && (l->text[1] == ' ' || l->text[1] == 0)) break;
        int colon = yaml_colon(l->text);
        if (colon < 0) {
            yaml_fail(l->line_no, "expected a key and a colon");
            return V_UNDEF;
        }
        char key[256];
        size_t kn = (size_t)colon;
        if (kn >= sizeof key) {
            yaml_fail(l->line_no, "the key is too long");
            return V_UNDEF;
        }
        memcpy(key, l->text, kn);
        key[kn] = 0;
        while (kn > 0 && key[kn - 1] == ' ') key[--kn] = 0;
        if (key[0] == '"' || key[0] == '\'') {
            Value kv = yaml_quoted(key, NULL, l->line_no);
            Str *s = str_view(kv);
            kn = s->len < sizeof key - 1 ? s->len : sizeof key - 1;
            memcpy(key, s->data, kn);
            key[kn] = 0;
        }
        const char *vs = l->text + colon + 1;
        while (*vs == ' ') vs++;
        int line_no = l->line_no;
        int indent = l->indent;
        d->at++;
        if (*vs == 0) {
            // The value is the block below, when one is indented deeper.
            if (d->at < d->count && d->lines[d->at].indent > indent)
                tandem_objmap_set(obj, key, yaml_block(d, d->lines[d->at].indent));
            else
                tandem_objmap_set(obj, key, V_NULL);
        } else if (vs[0] == '|' || vs[0] == '>') {
            tandem_objmap_set(obj, key, yaml_block_scalar(d, indent, vs[0] == '>', line_no));
        } else if (vs[0] == '&' || vs[0] == '*') {
            yaml_fail(line_no, "anchors and aliases are not supported");
            return V_UNDEF;
        } else {
            tandem_objmap_set(obj, key, yaml_scalar(vs, line_no));
        }
    }
    return obj;
}

// yaml.parse(text) -> the document as objects, arrays and scalars.
static Value yaml_parse(Value v) {
    if (!is_str(v)) {
        tandem_throw(tandem_error_new("Type error: yaml.parse expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(v);
    YDoc d = {NULL, 0, 0, 0};
    size_t cap = 32;
    d.lines = (YLine *)calloc(cap, sizeof(YLine));
    int line_no = 0;
    size_t i = 0;
    while (i < s->len) {
        size_t start = i;
        while (i < s->len && s->data[i] != '\n') i++;
        size_t end = i;
        if (i < s->len) i++;
        line_no++;
        if (end > start && s->data[end - 1] == '\r') end--;
        YLine l;
        if (!yaml_split(s->data + start, end - start, &l)) {
            tandem_throw(tandem_error_new("yaml: tabs cannot indent a line"));
            return V_UNDEF;
        }
        l.line_no = line_no;
        if (l.text[0] == 0) {
            free(l.text);
            continue;
        }
        if ((size_t)d.count == cap) {
            cap *= 2;
            d.lines = (YLine *)realloc(d.lines, cap * sizeof(YLine));
        }
        d.lines[d.count++] = l;
    }
    if (d.count == 0) {
        free(d.lines);
        return V_NULL;
    }
    if (d.lines[0].text[0] == '-' && d.lines[0].text[1] == '-' && d.lines[0].text[2] == '-')
        d.at = 1;
    if (d.at >= d.count) {
        for (int k = 0; k < d.count; k++) free(d.lines[k].text);
        free(d.lines);
        return V_NULL;
    }
    Value out = yaml_block(&d, d.lines[d.at].indent);
    for (int k = 0; k < d.count; k++) free(d.lines[k].text);
    free(d.lines);
    return out;
}

Value tandem_yaml_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a1;
    (void)a2;
    switch (id) {
    case M_YAML_PARSE:
        return yaml_parse(a0);
    default:
        tandem_throw(tandem_error_new("yaml: unknown method"));
        return V_UNDEF;
    }
}
