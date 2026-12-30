// Markdown: the block and inline forms a README uses, rendered to HTML.
//
// Blocks are read line by line: an ATX heading (`#` .. `######`), a fenced
// code block (``` or ~~~, closed by the same fence or the end of the text), a
// horizontal rule, a block quote, an unordered or ordered list, and a
// paragraph of the lines between them. Inline, a code span is literal text,
// `**strong**` is strong, `*em*` is emphasis, and `[text](url)` is a link; a
// backslash escapes the character after it.
//
// Everything that is not markup is escaped, so a document that holds `<` or
// `&` renders as the text it is.

#include "tandem.h"

Value tdm_export_rt_md_md_to_html(Value, int, Value, Value, Value, Value, Value, Value);
int64_t tdm_rt_md_load(void);

#include <stdlib.h>
#include <string.h>

typedef struct {
    char *data;
    size_t len, cap;
    bool ok;
} MOut;

static void mo_put(MOut *o, const char *p, size_t n) {
    if (!o->ok) return;
    if (o->len + n > o->cap) {
        size_t cap = o->cap ? o->cap : 256;
        while (cap < o->len + n) cap *= 2;
        char *d = (char *)realloc(o->data, cap);
        if (!d) {
            o->ok = false;
            return;
        }
        o->data = d;
        o->cap = cap;
    }
    if (n) memcpy(o->data + o->len, p, n);
    o->len += n;
}

static void mo_s(MOut *o, const char *s) { mo_put(o, s, strlen(s)); }

static void mo_html(MOut *o, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        switch (s[i]) {
        case '&': mo_s(o, "&amp;"); break;
        case '<': mo_s(o, "&lt;"); break;
        case '>': mo_s(o, "&gt;"); break;
        case '"': mo_s(o, "&quot;"); break;
        default: mo_put(o, &s[i], 1); break;
        }
    }
}

// Inline markup over one run of paragraph text.
static void md_inline(MOut *o, const char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        if (s[i] == '\\' && i + 1 < n) {
            mo_html(o, &s[i + 1], 1);
            i += 2;
            continue;
        }
        if (s[i] == '`') {
            size_t j = i + 1;
            while (j < n && s[j] != '`') j++;
            if (j < n) {
                mo_s(o, "<code>");
                mo_html(o, s + i + 1, j - i - 1);
                mo_s(o, "</code>");
                i = j + 1;
                continue;
            }
        }
        if (s[i] == '*' && i + 1 < n && s[i + 1] == '*') {
            size_t j = i + 2;
            while (j + 1 < n && !(s[j] == '*' && s[j + 1] == '*')) j++;
            if (j + 1 < n) {
                mo_s(o, "<strong>");
                md_inline(o, s + i + 2, j - i - 2);
                mo_s(o, "</strong>");
                i = j + 2;
                continue;
            }
        }
        if (s[i] == '*') {
            size_t j = i + 1;
            while (j < n && s[j] != '*') j++;
            if (j < n && j > i + 1) {
                mo_s(o, "<em>");
                md_inline(o, s + i + 1, j - i - 1);
                mo_s(o, "</em>");
                i = j + 1;
                continue;
            }
        }
        if (s[i] == '[') {
            size_t j = i + 1;
            while (j < n && s[j] != ']') j++;
            if (j < n && j + 1 < n && s[j + 1] == '(') {
                size_t k = j + 2;
                while (k < n && s[k] != ')') k++;
                if (k < n) {
                    mo_s(o, "<a href=\"");
                    mo_html(o, s + j + 2, k - j - 2);
                    mo_s(o, "\">");
                    md_inline(o, s + i + 1, j - i - 1);
                    mo_s(o, "</a>");
                    i = k + 1;
                    continue;
                }
            }
        }
        mo_html(o, &s[i], 1);
        i++;
    }
}

static bool md_is_rule(const char *l, size_t n) {
    int dashes = 0;
    for (size_t i = 0; i < n; i++) {
        if (l[i] == '-' || l[i] == '*' || l[i] == '_') dashes++;
        else if (l[i] != ' ') return false;
    }
    return dashes >= 3;
}

static bool md_is_bullet(const char *l) {
    return (l[0] == '-' || l[0] == '*' || l[0] == '+') && l[1] == ' ';
}

static bool md_is_heading(const char *l, size_t n) {
    size_t level = 0;
    while (level < n && l[level] == '#' && level < 6) level++;
    return level > 0 && level < n && l[level] == ' ';
}

// md.toHtml(text) -> the document rendered as HTML.
static Value md_to_html_c(Value v) {
    if (!is_str(v)) {
        tandem_throw(tandem_error_new("Type error: md.toHtml expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(v);
    const char *p = s->data;
    size_t n = s->len;
    MOut out = {NULL, 0, 0, true};

    // Split into lines once, so the block loop can look ahead.
    size_t cap = 32, count = 0;
    struct { const char *at; size_t len; } *lines = malloc(cap * sizeof *lines);
    size_t i = 0;
    while (i < n) {
        size_t start = i;
        while (i < n && p[i] != '\n') i++;
        size_t len = i - start;
        if (len > 0 && p[start + len - 1] == '\r') len--;
        if (count == cap) {
            cap *= 2;
            lines = realloc(lines, cap * sizeof *lines);
        }
        lines[count].at = p + start;
        lines[count].len = len;
        count++;
        if (i < n) i++;
    }

    size_t at = 0;
    while (at < count) {
        const char *l = lines[at].at;
        size_t ll = lines[at].len;
        if (ll == 0) {
            at++;
            continue;
        }
        // A fenced code block.
        if (ll >= 3 && (ll >= 2 && (l[0] == '`' || l[0] == '~'))) {
            bool fence = (l[0] == '`' && l[1] == '`' && l[2] == '`') ||
                         (l[0] == '~' && l[1] == '~' && l[2] == '~');
            if (fence) {
                char fc = l[0];
                size_t alen = 0;
                while (alen < ll && l[alen] == fc) alen++;
                mo_s(&out, "<pre><code>");
                at++;
                while (at < count) {
                    const char *cl = lines[at].at;
                    size_t cll = lines[at].len;
                    size_t run = 0;
                    while (run < cll && cl[run] == fc) run++;
                    if (run >= alen && run == cll) {
                        at++;
                        break;
                    }
                    mo_html(&out, cl, cll);
                    mo_s(&out, "\n");
                    at++;
                }
                mo_s(&out, "</code></pre>\n");
                continue;
            }
        }
        // An ATX heading.
        if (l[0] == '#') {
            size_t level = 0;
            while (level < ll && l[level] == '#' && level < 6) level++;
            if (level > 0 && level < ll && l[level] == ' ') {
                size_t end = ll;
                while (end > level && l[end - 1] == '#') end--;
                while (end > level && l[end - 1] == ' ') end--;
                char open[16];
                snprintf(open, sizeof open, "<h%zu>", level);
                mo_s(&out, open);
                md_inline(&out, l + level + 1, end - level - 1);
                snprintf(open, sizeof open, "</h%zu>\n", level);
                mo_s(&out, open);
                at++;
                continue;
            }
        }
        if (md_is_rule(l, ll)) {
            mo_s(&out, "<hr>\n");
            at++;
            continue;
        }
        // A block quote: the paragraph made of the quoted lines.
        if (l[0] == '>') {
            mo_s(&out, "<blockquote><p>");
            bool first = true;
            while (at < count && lines[at].len > 0 && lines[at].at[0] == '>') {
                const char *ql = lines[at].at + 1;
                size_t ql_len = lines[at].len - 1;
                while (ql_len > 0 && ql[0] == ' ') {
                    ql++;
                    ql_len--;
                }
                if (!first) mo_s(&out, " ");
                md_inline(&out, ql, ql_len);
                first = false;
                at++;
            }
            mo_s(&out, "</p></blockquote>\n");
            continue;
        }
        // A list: consecutive bullet lines.
        if (md_is_bullet(l)) {
            mo_s(&out, "<ul>\n");
            while (at < count && md_is_bullet(lines[at].at)) {
                mo_s(&out, "<li>");
                md_inline(&out, lines[at].at + 2, lines[at].len - 2);
                mo_s(&out, "</li>\n");
                at++;
            }
            mo_s(&out, "</ul>\n");
            continue;
        }
        // A paragraph: the lines up to the next empty line or block start.
        mo_s(&out, "<p>");
        bool first = true;
        while (at < count) {
            const char *pl = lines[at].at;
            size_t pll = lines[at].len;
            if (pll == 0) break;
            if (md_is_heading(pl, pll) || pl[0] == '>' || md_is_bullet(pl) || md_is_rule(pl, pll)) break;
            if (pll >= 3 && ((pl[0] == '`' && pl[1] == '`' && pl[2] == '`') ||
                             (pl[0] == '~' && pl[1] == '~' && pl[2] == '~')))
                break;
            if (!first) mo_s(&out, " ");
            md_inline(&out, pl, pll);
            first = false;
            at++;
        }
        mo_s(&out, "</p>\n");
    }
    free(lines);
    if (!out.ok) {
        free(out.data);
        tandem_throw(tandem_error_new("md: out of memory rendering"));
        return V_UNDEF;
    }
    Value r = tandem_str_new(out.data ? out.data : "", out.len);
    free(out.data);
    return r;
}

static Value md_to_html(Value v) {
    if (tandem_tdm_c_twin()) return md_to_html_c(v);
    tdm_rt_md_load();
    tandem_tdm_log("md toHtml");
    return tdm_export_rt_md_md_to_html(V_UNDEF, 1, v, V_UNDEF, V_UNDEF, V_UNDEF,
                                       V_UNDEF, V_UNDEF);
}

Value tandem_md_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a1;
    (void)a2;
    switch (id) {
    case M_MD_TOHTML:
        return md_to_html(a0);
    default:
        tandem_throw(tandem_error_new("md: unknown method"));
        return V_UNDEF;
    }
}
