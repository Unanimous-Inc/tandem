// Tandem runtime: the `path` namespace.
//
// Paths are strings and this is POSIX: the separator is '/', the delimiter is
// ':', and a backslash is an ordinary character in a name. Windows paths are
// accepted as *input* where the functions have to look at a separator, because
// a program that reads a path from a config file should not have to know where
// it came from, but everything this module produces uses '/'.
//
// Every function here is pure except resolve(), which reads the working
// directory when its result is relative.

#include "tandem.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

Value tdm_export_rt_path_path_normalize(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_path_path_join_all(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_path_path_resolve_all(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_path_path_basename(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_path_path_dirname(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_path_path_extname(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_path_path_is_absolute(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_path_path_relative(Value, int, Value, Value, Value, Value, Value, Value);
int64_t tdm_rt_path_load(void);

static bool is_sep(char c) { return c == '/'; }

// Splits a path into components, resolving '.' and '..' textually the way
// POSIX normalize does. `absolute` reports a leading separator. The returned
// vector owns its strings.
typedef struct {
    char **part;
    size_t len, cap;
} Parts;

static void parts_push(Parts *p, const char *s, size_t n) {
    if (p->len == p->cap) {
        p->cap = p->cap ? p->cap * 2 : 8;
        p->part = (char **)realloc(p->part, p->cap * sizeof(char *));
        if (!p->part) abort();
    }
    char *copy = (char *)malloc(n + 1);
    if (!copy) abort();
    memcpy(copy, s, n);
    copy[n] = '\0';
    p->part[p->len++] = copy;
}

static void parts_free(Parts *p) {
    for (size_t i = 0; i < p->len; i++) free(p->part[i]);
    free(p->part);
    p->part = NULL;
    p->len = p->cap = 0;
}

static bool parts_is_dotdot(const char *s) { return s[0] == '.' && s[1] == '.' && s[2] == '\0'; }
static bool parts_is_dot(const char *s) { return s[0] == '.' && s[1] == '\0'; }

static bool split_path(const char *path, Parts *out, bool *absolute) {
    *absolute = path[0] != '\0' && is_sep(path[0]);
    const char *p = path;
    while (*p) {
        while (*p && is_sep(*p)) p++;
        if (!*p) break;
        const char *start = p;
        while (*p && !is_sep(*p)) p++;
        size_t n = (size_t)(p - start);
        if (n == 1 && start[0] == '.') continue;
        if (n == 2 && start[0] == '.' && start[1] == '.') {
            // A '..' that has something to pop pops it; above an absolute root
            // it does nothing, and above a relative path it accumulates.
            if (out->len > 0 && !parts_is_dotdot(out->part[out->len - 1])) {
                free(out->part[--out->len]);
                continue;
            }
            if (*absolute) continue;
        }
        parts_push(out, start, n);
    }
    return true;
}

// The string for a components vector: '/' + parts joined, or '.' when empty.
static char *join_parts(Parts *v, bool absolute) {
    size_t total = absolute ? 1 : 0;
    for (size_t i = 0; i < v->len; i++) total += strlen(v->part[i]) + 1;
    if (total == 0) {
        char *dot = (char *)malloc(2);
        if (!dot) abort();
        memcpy(dot, ".", 2);
        return dot;
    }
    char *out = (char *)malloc(total + 1);
    if (!out) abort();
    size_t at = 0;
    if (absolute) out[at++] = '/';
    for (size_t i = 0; i < v->len; i++) {
        if (i) out[at++] = '/';
        size_t n = strlen(v->part[i]);
        memcpy(out + at, v->part[i], n);
        at += n;
    }
    out[at] = '\0';
    return out;
}

// Collapses '.' and '..' and repeated separators. A trailing separator is
// dropped except for the root itself, which is what makes normalize('/a/b/')
// equal to '/a/b'.
char *path_normalize_c(const char *path) {
    if (!path || !*path) return strdup(".");
    Parts v = {0};
    bool absolute = false;
    split_path(path, &v, &absolute);
    char *out = join_parts(&v, absolute);
    parts_free(&v);
    return out;
}

char *path_join_c(int n, const char *const *parts) {
    size_t total = 0;
    for (int i = 0; i < n; i++) total += strlen(parts[i]) + 1;
    char *buf = (char *)malloc(total + 1);
    if (!buf) abort();
    size_t at = 0;
    for (int i = 0; i < n; i++) {
        size_t len = strlen(parts[i]);
        if (len == 0) continue;
        if (at && buf[at - 1] != '/' && parts[i][0] != '/') buf[at++] = '/';
        memcpy(buf + at, parts[i], len);
        at += len;
    }
    buf[at] = '\0';
    if (at == 0) {
        free(buf);
        return strdup(".");
    }
    char *out = path_normalize_c(buf);
    free(buf);
    return out;
}

// An absolute path: the parts of `to` against the working directory when `to`
// is relative, normalized.
char *path_resolve_c(int n, const char *const *parts) {
    char *joined = path_join_c(n, parts);
    if (joined[0] == '/') return joined;
    char cwd[4096];
    if (!getcwd(cwd, sizeof cwd)) {
        free(joined);
        return strdup("/");
    }
    char *out = path_join_c(2, (const char *const[]){cwd, joined});
    free(joined);
    return out;
}

char *path_basename_c(const char *path) {
    if (!path || !*path) return strdup("");
    size_t len = strlen(path);
    while (len > 1 && is_sep(path[len - 1])) len--;
    if (len == 1 && is_sep(path[0])) return strdup("/");
    size_t start = len;
    while (start > 0 && !is_sep(path[start - 1])) start--;
    char *out = (char *)malloc(len - start + 1);
    if (!out) abort();
    memcpy(out, path + start, len - start);
    out[len - start] = '\0';
    return out;
}

char *path_dirname_c(const char *path) {
    if (!path || !*path) return strdup(".");
    size_t len = strlen(path);
    while (len > 1 && is_sep(path[len - 1])) len--;
    if (len == 1 && is_sep(path[0])) return strdup("/");
    size_t cut = len;
    while (cut > 0 && !is_sep(path[cut - 1])) cut--;
    if (cut == 0) return strdup(".");
    while (cut > 1 && is_sep(path[cut - 1])) cut--;
    char *out = (char *)malloc(cut + 1);
    if (!out) abort();
    memcpy(out, path, cut);
    out[cut] = '\0';
    return out;
}

// The extension of the last component: from its final '.' to the end, and
// empty when there is no dot, when the dot is the first character of the name
// (a dotfile), or when the dot is trailing.
char *path_extname_c(const char *path) {
    char *base = path_basename_c(path);
    size_t len = strlen(base);
    char *out = strdup("");
    for (size_t i = len; i-- > 1;) {
        if (base[i] == '.') {
            free(out);
            out = strdup(base + i);
            break;
        }
    }
    free(base);
    return out;
}

bool path_is_absolute_c(const char *path) { return path && is_sep(path[0]); }

// `to` expressed relative to `from`, both resolved against the working
// directory first so the answer is about the two paths and not about where the
// program happens to be.
char *path_relative_c(const char *from, const char *to) {
    char *a = path_resolve_c(1, (const char *const[]){from});
    char *b = path_resolve_c(1, (const char *const[]){to});
    Parts pa = {0}, pb = {0};
    bool abs_a = false, abs_b = false;
    split_path(a, &pa, &abs_a);
    split_path(b, &pb, &abs_b);
    size_t common = 0;
    while (common < pa.len && common < pb.len &&
           strcmp(pa.part[common], pb.part[common]) == 0)
        common++;
    if (common == 0 && (abs_a != abs_b)) {
        parts_free(&pa);
        parts_free(&pb);
        free(a);
        free(b);
        return strdup(b);
    }
    Parts out = {0};
    for (size_t i = common; i < pa.len; i++) parts_push(&out, "..", 2);
    for (size_t i = common; i < pb.len; i++) parts_push(&out, pb.part[i], strlen(pb.part[i]));
    char *rel = join_parts(&out, false);
    parts_free(&pa);
    parts_free(&pb);
    parts_free(&out);
    free(a);
    free(b);
    return rel;
}


// ---- Tandem runtime module -------------------------------------------------
// Every function above is the C twin; the public entry points below run the
// linked Tandem module (runtime/tdm/path.tdm) by default and select the C twin
// under TANDEM_RUNTIME_TDM=none for the differential harness.

static Value path_value(const char *s) {
    return tandem_str_new(s ? s : "", s ? strlen(s) : 0);
}

static char *path_cstr(Value v) {
    if (!is_str(v)) return strdup("");
    Str *s = str_view(v);
    char *out = (char *)malloc(s->len + 1);
    if (!out) abort();
    memcpy(out, s->data, s->len);
    out[s->len] = '\0';
    return out;
}

static Value path_array(int n, const char *const *parts) {
    Value a = tandem_array_new(n > 0 ? n : 1);
    for (int i = 0; i < n; i++) {
        const char *p = parts[i] ? parts[i] : "";
        tandem_array_push(a, tandem_str_new(p, strlen(p)));
    }
    return a;
}

char *tandem_path_normalize(const char *path) {
    if (tandem_tdm_c_twin()) return path_normalize_c(path);
    tdm_rt_path_load();
    tandem_tdm_log("path normalize");
    return path_cstr(tdm_export_rt_path_path_normalize(V_UNDEF, 1, path_value(path),
                                                       V_UNDEF, V_UNDEF, V_UNDEF,
                                                       V_UNDEF, V_UNDEF));
}

char *tandem_path_join(int n, const char *const *parts) {
    if (tandem_tdm_c_twin()) return path_join_c(n, parts);
    tdm_rt_path_load();
    tandem_tdm_log("path join");
    return path_cstr(tdm_export_rt_path_path_join_all(V_UNDEF, 1, path_array(n, parts),
                                                      V_UNDEF, V_UNDEF, V_UNDEF,
                                                      V_UNDEF, V_UNDEF));
}

char *tandem_path_resolve(int n, const char *const *parts) {
    if (tandem_tdm_c_twin()) return path_resolve_c(n, parts);
    tdm_rt_path_load();
    tandem_tdm_log("path resolve");
    return path_cstr(tdm_export_rt_path_path_resolve_all(V_UNDEF, 1, path_array(n, parts),
                                                         V_UNDEF, V_UNDEF, V_UNDEF,
                                                         V_UNDEF, V_UNDEF));
}

char *tandem_path_basename(const char *path) {
    if (tandem_tdm_c_twin()) return path_basename_c(path);
    tdm_rt_path_load();
    tandem_tdm_log("path basename");
    return path_cstr(tdm_export_rt_path_path_basename(V_UNDEF, 1, path_value(path),
                                                      V_UNDEF, V_UNDEF, V_UNDEF,
                                                      V_UNDEF, V_UNDEF));
}

char *tandem_path_dirname(const char *path) {
    if (tandem_tdm_c_twin()) return path_dirname_c(path);
    tdm_rt_path_load();
    tandem_tdm_log("path dirname");
    return path_cstr(tdm_export_rt_path_path_dirname(V_UNDEF, 1, path_value(path),
                                                     V_UNDEF, V_UNDEF, V_UNDEF,
                                                     V_UNDEF, V_UNDEF));
}

char *tandem_path_extname(const char *path) {
    if (tandem_tdm_c_twin()) return path_extname_c(path);
    tdm_rt_path_load();
    tandem_tdm_log("path extname");
    return path_cstr(tdm_export_rt_path_path_extname(V_UNDEF, 1, path_value(path),
                                                     V_UNDEF, V_UNDEF, V_UNDEF,
                                                     V_UNDEF, V_UNDEF));
}

bool tandem_path_is_absolute(const char *path) {
    if (tandem_tdm_c_twin()) return path_is_absolute_c(path);
    tdm_rt_path_load();
    tandem_tdm_log("path isAbsolute");
    return tdm_export_rt_path_path_is_absolute(V_UNDEF, 1, path_value(path), V_UNDEF,
                                               V_UNDEF, V_UNDEF, V_UNDEF,
                                               V_UNDEF) == V_TRUE;
}

char *tandem_path_relative(const char *from, const char *to) {
    if (tandem_tdm_c_twin()) return path_relative_c(from, to);
    tdm_rt_path_load();
    tandem_tdm_log("path relative");
    return path_cstr(tdm_export_rt_path_path_relative(V_UNDEF, 2, path_value(from),
                                                      path_value(to), V_UNDEF, V_UNDEF,
                                                      V_UNDEF, V_UNDEF));
}
