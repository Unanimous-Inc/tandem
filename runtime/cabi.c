// The C ABI for Tandem modules: the loader a Tandem host uses to open a
// C-ABI shared object, and the value conversions both sides of the boundary
// call. The contract is docs/c-abi-modules.md.
//
// A C-ABI module is a self-contained shared object: it carries its own copy
// of this runtime, every symbol is hidden except its exported stubs and its
// manifest, and the only values that cross are plain C values. That is why the
// conversions here copy: no pointer into either side's heap is ever held by
// the other side across a call.

#define _GNU_SOURCE
#include "tandem.h"
#include "hostmethods.h"
#include "version.h"

#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __APPLE__
#define CABI_LIB_SUFFIX ".dylib"
#else
#define CABI_LIB_SUFFIX ".so"
#endif

#define CABI_MANIFEST_MAX (256 * 1024)

// ---- the two boundary structs ---------------------------------------------

typedef struct {
    const char *ptr;
    uint64_t len;
} TdmStr;

typedef struct {
    const void *ptr;
    uint64_t len;
} TdmSlice;

// The module's own release entries. A returned string or slice is an owned
// buffer: the caller hands the value it got back to the module, and these free
// exactly that buffer with the allocator that made it.
typedef void (*CabiFreeStrFn)(TdmStr);
typedef void (*CabiFreeArrayFn)(TdmSlice);

// The element kinds a scalar slice can carry. The compiler writes the same
// numbers (CABI_KIND_* in compiler/dynlib.c) and they are part of the ABI.
enum {
    CABI_KIND_I8 = 0,
    CABI_KIND_U8 = 1,
    CABI_KIND_I16 = 2,
    CABI_KIND_U16 = 3,
    CABI_KIND_I32 = 4,
    CABI_KIND_U32 = 5,
    CABI_KIND_I64 = 6,
    CABI_KIND_U64 = 7,
    CABI_KIND_F64 = 8,
    CABI_KIND_BOOL = 9,
    CABI_KIND_CHAR = 10,
};

// ---- the init and the per-thread last-error --------------------------------

static int cabi_booted = 0;
static _Thread_local char *cabi_error = NULL;

// Called before any Tandem code runs in this image. The first call initialises
// the runtime the way the runtime's own main does; every call (re)anchors the
// collector's stack top at the frame making the boundary call.
void tandem_cabi_boot(void) {
    if (!cabi_booted) {
        cabi_booted = 1;
        tandem_init();
    }
    char stack_top;
    tandem_gc_start(&stack_top);
}

void tandem_cabi_clear_error(void) {
    free(cabi_error);
    cabi_error = NULL;
}

const char *tandem_cabi_last_error_tls(void) { return cabi_error; }

// Take the Tandem exception in flight and keep its text as the last error of
// this thread, clearing the flag so the module's exception state is ready for
// the next call.
void tandem_cabi_record_error(void) {
    if (!tandem_exception_flag) return;
    Value v = tandem_exception_take();
    char *msg = NULL;
    if (tandem_is_error(v)) {
        // Across the boundary an error is its message, without the class
        // name that String(e) puts in front of it.
        Value text = tandem_str_from_value(as_inst(v)->fields[0]);
        if (str_view(text)->len == 0) text = tandem_error_to_string(v);
        Str *s = str_view(text);
        msg = (char *)malloc(s->len + 1);
        if (msg) {
            memcpy(msg, s->data, s->len);
            msg[s->len] = 0;
        }
    } else {
        size_t len = 0, cap = 0;
        tandem_format(v, &msg, &len, &cap, true);
    }
    if (!msg) msg = (char *)strdup("undefined");
    free(cabi_error);
    cabi_error = msg;
}

void tandem_cabi_free_ptr(void *p) { free(p); }

// ---- scalar conversions ----------------------------------------------------

Value tandem_cabi_value_from_i64(int64_t x) { return from_double((double)x); }
Value tandem_cabi_value_from_u64(uint64_t x) { return from_double((double)x); }
int64_t tandem_cabi_i64_from_value(Value v) { return (int64_t)to_double(v); }
uint64_t tandem_cabi_u64_from_value(Value v) { return (uint64_t)to_double(v); }
Value tandem_cabi_value_from_f64(double d) { return from_double(d); }
double tandem_cabi_f64_from_value(Value v) { return to_double(v); }
Value tandem_cabi_value_from_bool(int b) { return b ? V_TRUE : V_FALSE; }
int tandem_cabi_bool_from_value(Value v) { return v == V_TRUE ? 1 : 0; }

static void cabi_set_error(const char *msg) {
    free(cabi_error);
    cabi_error = (char *)strdup(msg);
}

Value tandem_cabi_value_from_char(uint32_t cp) {
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        char buf[80];
        snprintf(buf, sizeof buf, "argument is not a Unicode scalar: 0x%x", cp);
        cabi_set_error(buf);
        return tandem_str_new("", 0);
    }
    char buf[4];
    size_t n = tandem_utf8_encode(cp, buf);
    return tandem_str_new(buf, n);
}

uint32_t tandem_cabi_char_from_value(Value v) {
    if (!is_str(v)) return 0;
    Str *s = str_view(v);
    size_t i = 0;
    return tandem_utf8_next(s->data, s->len, &i);
}

Value tandem_cabi_value_from_cstring(void *p) { return tandem_ffi_cstring_view(p); }
void *tandem_cabi_cstring_from_value(Value v) { return tandem_ffi_cstring_ptr(v); }
Value tandem_cabi_value_from_ptr(void *p) { return tandem_ffi_ptr_view(p); }
void *tandem_cabi_ptr_from_value(Value v) { return tandem_ffi_ptr_value(v); }

// ---- strings ---------------------------------------------------------------

Value tandem_cabi_str_from_c(const char *p, uint64_t len) {
    if (len > 0 && !p) {
        cabi_set_error("string argument has a length but no pointer");
        return tandem_str_new("", 0);
    }
    return tandem_str_new(p ? p : "", (size_t)len);
}

// The borrowed view of a Tandem string, for an argument the callee copies
// before it returns. Written through out-parameters: the ABI structs are
// declared in the generated module IR, and a scalar signature cannot disagree
// about a named struct type across the two IR files.
void tandem_cabi_str_from_value(Value v, const char **outp, uint64_t *outlen) {
    if (!is_str(v)) {
        *outp = NULL;
        *outlen = 0;
        return;
    }
    Str *s = str_view(v);
    *outp = s->data;
    *outlen = s->len;
}

void tandem_cabi_str_to_c(Value v, const char **outp, uint64_t *outlen) {
    *outp = NULL;
    *outlen = 0;
    if (!is_str(v)) return;
    Str *s = str_view(v);
    char *buf = (char *)malloc(s->len + 1);
    if (!buf) return;
    memcpy(buf, s->data, s->len);
    buf[s->len] = 0;
    *outp = buf;
    *outlen = s->len;
}

// ---- slices ----------------------------------------------------------------

static size_t cabi_elem_width(int kind) {
    switch (kind) {
        case CABI_KIND_I8: case CABI_KIND_U8: case CABI_KIND_BOOL: return 1;
        case CABI_KIND_I16: case CABI_KIND_U16: return 2;
        case CABI_KIND_I32: case CABI_KIND_U32: case CABI_KIND_CHAR: return 4;
        case CABI_KIND_I64: case CABI_KIND_U64: case CABI_KIND_F64: return 8;
        default: return 0;
    }
}

Value tandem_cabi_slice_to_array(const void *p, uint64_t len, int kind) {
    Value arr = tandem_array_new((size_t)(len > 0 ? len : 1));
    if (len > 0 && !p) {
        cabi_set_error("slice argument has a length but no pointer");
        return arr;
    }
    for (uint64_t i = 0; i < len; i++) {
        Value v = V_UNDEF;
        switch (kind) {
            case CABI_KIND_I8: v = from_double((double)((const int8_t *)p)[i]); break;
            case CABI_KIND_U8: v = from_double((double)((const uint8_t *)p)[i]); break;
            case CABI_KIND_I16: v = from_double((double)((const int16_t *)p)[i]); break;
            case CABI_KIND_U16: v = from_double((double)((const uint16_t *)p)[i]); break;
            case CABI_KIND_I32: v = from_double((double)((const int32_t *)p)[i]); break;
            case CABI_KIND_U32: v = from_double((double)((const uint32_t *)p)[i]); break;
            case CABI_KIND_I64: v = from_double((double)((const int64_t *)p)[i]); break;
            case CABI_KIND_U64: v = from_double((double)((const uint64_t *)p)[i]); break;
            case CABI_KIND_F64: v = from_double(((const double *)p)[i]); break;
            case CABI_KIND_BOOL: v = ((const uint8_t *)p)[i] ? V_TRUE : V_FALSE; break;
            case CABI_KIND_CHAR:
                v = tandem_cabi_value_from_char(((const uint32_t *)p)[i]);
                break;
            default: break;
        }
        tandem_array_push(arr, v);
    }
    return arr;
}

void tandem_cabi_array_to_slice(Value arrv, int kind, const void **outp, uint64_t *outlen) {
    *outp = NULL;
    *outlen = 0;
    size_t width = cabi_elem_width(kind);
    if (!width || !is_ptr(arrv)) return;
    uint64_t len = (uint64_t)tandem_array_length(arrv);
    void *buf = len ? malloc((size_t)len * width) : NULL;
    if (!buf) return;
    for (uint64_t i = 0; i < len; i++) {
        Value v = tandem_array_get(arrv, (double)i);
        double d = to_double(v);
        switch (kind) {
            case CABI_KIND_I8: ((int8_t *)buf)[i] = (int8_t)d; break;
            case CABI_KIND_U8: ((uint8_t *)buf)[i] = (uint8_t)d; break;
            case CABI_KIND_I16: ((int16_t *)buf)[i] = (int16_t)d; break;
            case CABI_KIND_U16: ((uint16_t *)buf)[i] = (uint16_t)d; break;
            case CABI_KIND_I32: ((int32_t *)buf)[i] = (int32_t)d; break;
            case CABI_KIND_U32: ((uint32_t *)buf)[i] = (uint32_t)d; break;
            case CABI_KIND_I64: ((int64_t *)buf)[i] = (int64_t)d; break;
            case CABI_KIND_U64: ((uint64_t *)buf)[i] = (uint64_t)d; break;
            case CABI_KIND_F64: ((double *)buf)[i] = d; break;
            case CABI_KIND_BOOL: ((uint8_t *)buf)[i] = (v == V_TRUE) ? 1 : 0; break;
            case CABI_KIND_CHAR:
                ((uint32_t *)buf)[i] = tandem_cabi_char_from_value(v);
                break;
            default: break;
        }
    }
    *outp = buf;
    *outlen = len;
}

// ---- the manifest and the loader -------------------------------------------

static char *read_bytes(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long size = ftell(f);
    if (size < 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *buf = (char *)malloc((size_t)size + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)size, f);
    fclose(f);
    buf[got] = 0;
    if (out_len) *out_len = got;
    return buf;
}

static char *dup_rt(const char *s) {
    size_t n = strlen(s);
    char *out = (char *)malloc(n + 1);
    if (out) memcpy(out, s, n + 1);
    return out;
}

static char *cabi_manifest_in_file(const char *path, bool *saw_tandem_abi) {
    size_t len = 0;
    char *raw = read_bytes(path, &len);
    if (!raw) return NULL;
    size_t magic_len = strlen(TDM_CABI_MAGIC);
    char *found = NULL;
    // The magic is only the start of a manifest when a newline follows it:
    // the same seven bytes can sit in the runtime's own string data.
    for (size_t i = 0; i + magic_len < len; i++) {
        if (raw[i] == TDM_CABI_MAGIC[0] && memcmp(raw + i, TDM_CABI_MAGIC, magic_len) == 0 &&
            raw[i + magic_len] == '\n') {
            found = raw + i;
            break;
        }
    }
    if (!found && saw_tandem_abi) {
        size_t dlen = strlen(TDM_DYN_MAGIC);
        for (size_t i = 0; i + dlen <= len; i++) {
            if (raw[i] == TDM_DYN_MAGIC[0] && memcmp(raw + i, TDM_DYN_MAGIC, dlen) == 0) {
                *saw_tandem_abi = true;
                break;
            }
        }
    }
    char *out = NULL;
    if (found) {
        size_t avail = len - (size_t)(found - raw);
        size_t n = 0;
        while (n < avail && found[n] != '\0' && n < CABI_MANIFEST_MAX) n++;
        if (n > 0 && n < avail) {
            out = (char *)malloc(n + 1);
            if (out) {
                memcpy(out, found, n);
                out[n] = 0;
            }
        }
    }
    free(raw);
    return out;
}

typedef struct {
    char *name;
    char *symbol;
    char *sig;
} CabiEntry;

typedef struct CabiHandle {
    char *path;
    void *dl;
    char *name;
    char *runtime;
    int abi;
    CabiEntry *entries;
    int nentries;
    int (*init_fn)(void);
    void (*free_fn)(void *);
    CabiFreeStrFn free_str_fn;
    CabiFreeArrayFn free_array_fn;
    const char *(*last_error_fn)(void);
    struct CabiHandle *next;
} CabiHandle;

static CabiHandle *cabi_handles = NULL;

static void cabi_manifest_free(CabiHandle *h) {
    if (!h) return;
    free(h->path);
    free(h->name);
    free(h->runtime);
    for (int i = 0; i < h->nentries; i++) {
        free(h->entries[i].name);
        free(h->entries[i].symbol);
        free(h->entries[i].sig);
    }
    free(h->entries);
}

// Parse a TDMCAB1 manifest into a handle's fields. Returns false on a malformed
// or foreign manifest.
static bool cabi_manifest_parse(char *text, CabiHandle *h) {
    memset(h, 0, sizeof *h);
    char *at = text;
    bool first = true;
    while (at && *at) {
        char *line = at;
        char *nl = strchr(at, '\n');
        if (nl) {
            *nl = 0;
            at = nl + 1;
        } else {
            at = NULL;
        }
        if (first) {
            if (strcmp(line, TDM_CABI_MAGIC) != 0) return false;
            first = false;
            continue;
        }
        if (!*line) continue;
        char *space = strchr(line, ' ');
        if (!space) return false;
        *space = 0;
        char *value = space + 1;
        if (strcmp(line, "name") == 0) {
            h->name = dup_rt(value);
        } else if (strcmp(line, "abi") == 0) {
            h->abi = atoi(value);
        } else if (strcmp(line, "runtime") == 0) {
            h->runtime = dup_rt(value);
        } else if (strcmp(line, "exports") == 0) {
            int n = atoi(value);
            if (n < 0 || n > 4096) return false;
            h->entries = (CabiEntry *)calloc((size_t)(n > 0 ? n : 1), sizeof(CabiEntry));
            h->nentries = n;
        } else if (strcmp(line, "fn") == 0) {
            // "fn <name> <symbol> <signature>"
            char *sp1 = strchr(value, ' ');
            if (!sp1) return false;
            *sp1 = 0;
            char *sp2 = strchr(sp1 + 1, ' ');
            if (!sp2) return false;
            *sp2 = 0;
            for (int i = 0; i < h->nentries; i++) {
                if (!h->entries[i].name) {
                    h->entries[i].name = dup_rt(value);
                    h->entries[i].symbol = dup_rt(sp1 + 1);
                    h->entries[i].sig = dup_rt(sp2 + 1);
                    break;
                }
            }
        }
    }
    return h->nentries >= 0 && h->name && h->abi > 0 && h->runtime;
}

// The same normalisation dyn.c uses: whitespace is not part of a signature,
// and a leading parameter name is the caller's business.
static char *cabi_sig_normalize(const char *s) {
    size_t n = strlen(s);
    char *out = (char *)malloc(n + 1);
    if (!out) return NULL;
    size_t k = 0;
    char nest[32];
    int depth = 0;
    bool expect_name = false;
    for (size_t i = 0; i < n;) {
        char c = s[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            i++;
            continue;
        }
        if (expect_name && depth > 0 && nest[depth - 1] == '(' &&
            (isalpha((unsigned char)c) || c == '_')) {
            size_t j = i;
            while (j < n && (isalnum((unsigned char)s[j]) || s[j] == '_')) j++;
            size_t after = j;
            while (after < n && (s[after] == ' ' || s[after] == '\t')) after++;
            if (after < n && s[after] == ':') {
                i = after + 1;
                expect_name = false;
                continue;
            }
        }
        out[k++] = c;
        i++;
        if (c == '(' || c == '{' || c == '[' || c == '<') {
            if (depth < (int)sizeof nest) nest[depth++] = c;
            expect_name = c == '(';
        } else if (c == ')' || c == '}' || c == ']' || c == '>') {
            if (depth > 0) depth--;
            expect_name = false;
        } else if (c == ',' && depth > 0) {
            expect_name = nest[depth - 1] == '(';
        } else {
            expect_name = false;
        }
    }
    out[k] = 0;
    return out;
}

static bool cabi_sig_equal(const char *a, const char *b) {
    char *na = cabi_sig_normalize(a);
    char *nb = cabi_sig_normalize(b);
    bool same = na && nb && strcmp(na, nb) == 0;
    free(na);
    free(nb);
    return same;
}

static void cabi_version_mm(const char *v, char *out, size_t cap) {
    size_t n = 0;
    int dots = 0;
    while (v && *v && n + 1 < cap) {
        if (*v == '.') {
            if (++dots == 2) break;
        }
        out[n++] = *v++;
    }
    out[n] = 0;
}

static char *cabi_fmt(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list again;
    va_copy(again, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *out = n >= 0 ? (char *)malloc((size_t)n + 1) : NULL;
    if (out) vsnprintf(out, (size_t)n + 1, fmt, again);
    va_end(again);
    return out;
}

static bool cabi_file_exists(const char *path) { return access(path, R_OK) == 0; }

static bool cabi_exe_dir(char *buf, size_t cap) {
#ifdef __APPLE__
    extern bool tandem_exe_path(char *buf, size_t cap);
    return tandem_exe_path(buf, cap);
#else
    ssize_t n = readlink("/proc/self/exe", buf, cap - 1);
    if (n <= 0) return false;
    buf[n] = 0;
    char *slash = strrchr(buf, '/');
    if (!slash) return false;
    *slash = 0;
    return true;
#endif
}

static char *cabi_try_candidate(const char *dir, const char *name) {
    char *path = cabi_fmt("%s/%s%s", dir, name, CABI_LIB_SUFFIX);
    if (path && cabi_file_exists(path)) return path;
    free(path);
    char *other = cabi_fmt("%s/%s.dylib", dir, name);
    if (other && cabi_file_exists(other)) return other;
    free(other);
    return NULL;
}

// Resolve the declaration's path: a path (with a slash or a library suffix) is
// taken as written; a name is searched in the same order dyn.open searches.
static char *cabi_resolve(const char *spec, char *searched, size_t cap) {
    searched[0] = 0;
    size_t used = 0;
    if (strchr(spec, '/') || strstr(spec, ".so") || strstr(spec, ".dylib")) {
        if (cabi_file_exists(spec)) return dup_rt(spec);
        snprintf(searched, cap, "%s", spec);
        return NULL;
    }
    const char *env = getenv("TANDEM_PLUGIN_PATH");
    char *hit = NULL;
    if (env && *env) {
        char *copy = dup_rt(env);
        char *at = copy;
        while (at && *at && !hit) {
            char *colon = strchr(at, ':');
            if (colon) *colon = 0;
            hit = cabi_try_candidate(at, spec);
            if (used + 1 < cap)
                used += (size_t)snprintf(searched + used, cap - used, "%s%s",
                                         used ? ":" : "", at);
            at = colon ? colon + 1 : NULL;
        }
        free(copy);
    }
    if (!hit) {
        hit = cabi_try_candidate("plugins", spec);
        if (used + 1 < cap)
            used += (size_t)snprintf(searched + used, cap - used, "%s%s", used ? ":" : "",
                                     "plugins");
    }
    if (!hit) {
        hit = cabi_try_candidate(".", spec);
        if (used + 1 < cap)
            used += (size_t)snprintf(searched + used, cap - used, "%s%s", used ? ":" : "", ".");
    }
    if (!hit) {
        char *vendor = cabi_fmt("vendor/%s", spec);
        if (vendor) {
            char *lib = cabi_fmt("%s/lib", vendor);
            if (lib) {
                hit = cabi_try_candidate(lib, spec);
                free(lib);
            }
            if (!hit) hit = cabi_try_candidate(vendor, spec);
            if (used + 1 < cap)
                used += (size_t)snprintf(searched + used, cap - used, "%s%s",
                                         used ? ":" : "", vendor);
            free(vendor);
        }
    }
    if (!hit) {
        char exe[4096];
        if (cabi_exe_dir(exe, sizeof exe)) {
            char *plugins = cabi_fmt("%s/plugins", exe);
            if (plugins) {
                hit = cabi_try_candidate(plugins, spec);
                free(plugins);
            }
        }
    }
    return hit;
}

static CabiEntry *cabi_find(CabiHandle *h, const char *name) {
    for (int i = 0; i < h->nentries; i++)
        if (h->entries[i].name && strcmp(h->entries[i].name, name) == 0) return &h->entries[i];
    return NULL;
}

// Check the program's declaration against what the manifest states.
static bool cabi_check_decls(CabiHandle *h, const char *path, int n, const char *const *names,
                             const char *const *sigs) {
    for (int i = 0; i < n; i++) {
        CabiEntry *e = cabi_find(h, names[i]);
        if (!e) {
            char *msg = cabi_fmt(
                "DynError: '%s' does not export '%s'; this program declares it, so the "
                "module does not match the declared interface",
                path, names[i]);
            tandem_dyn_error("ESIG", msg ? msg : "DynError: declared function missing");
            free(msg);
            return false;
        }
        if (!cabi_sig_equal(e->sig, sigs[i])) {
            char *msg = cabi_fmt(
                "DynError: '%s' exports '%s' as %s, and this program declares it as %s",
                path, names[i], e->sig, sigs[i]);
            tandem_dyn_error("ESIG", msg ? msg : "DynError: signature mismatch");
            free(msg);
            return false;
        }
    }
    return true;
}

static CabiHandle *cabi_load_handle(const char *path, char *manifest_text) {
    CabiHandle probe;
    if (!cabi_manifest_parse(manifest_text, &probe)) {
        cabi_manifest_free(&probe);
        return NULL;
    }
    if (probe.abi != TDM_CABI) {
        char *msg = cabi_fmt("DynError: '%s' was built for C ABI %d; this program loads C ABI %d",
                             path, probe.abi, TDM_CABI);
        tandem_dyn_error("EABI", msg ? msg : "DynError: C ABI mismatch");
        free(msg);
        cabi_manifest_free(&probe);
        return NULL;
    }
    char theirs[64], ours[64];
    cabi_version_mm(probe.runtime, theirs, sizeof theirs);
    cabi_version_mm(TANDEM_VERSION, ours, sizeof ours);
    if (strcmp(theirs, ours) != 0) {
        char *msg = cabi_fmt(
            "DynError: '%s' was built against tandem %s and this program is %s; C ABI "
            "modules are refused across a runtime generation",
            path, probe.runtime, TANDEM_VERSION);
        tandem_dyn_error("EVERSION", msg ? msg : "DynError: runtime version mismatch");
        free(msg);
        cabi_manifest_free(&probe);
        return NULL;
    }
    void *dl = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!dl) {
        const char *why = dlerror();
        char *msg = cabi_fmt("DynError: cannot load '%s': %s", path, why ? why : "dlopen failed");
        tandem_dyn_error("ENOLOAD", msg ? msg : "DynError: dlopen failed");
        free(msg);
        cabi_manifest_free(&probe);
        return NULL;
    }
    char *init_sym = cabi_fmt("tdm_%s_init", probe.name);
    char *free_sym = cabi_fmt("tdm_%s_free", probe.name);
    char *fstr_sym = cabi_fmt("tdm_%s_free_str", probe.name);
    char *farr_sym = cabi_fmt("tdm_%s_free_array", probe.name);
    char *lerr_sym = cabi_fmt("tdm_%s_last_error", probe.name);
    probe.init_fn = dlsym(dl, init_sym ? init_sym : "");
    probe.free_fn = dlsym(dl, free_sym ? free_sym : "");
    probe.free_str_fn = dlsym(dl, fstr_sym ? fstr_sym : "");
    probe.free_array_fn = dlsym(dl, farr_sym ? farr_sym : "");
    probe.last_error_fn = dlsym(dl, lerr_sym ? lerr_sym : "");
    if (!probe.init_fn) {
        char *msg = cabi_fmt("DynError: '%s' carries no %s; it is not a complete C ABI module",
                             path, init_sym ? init_sym : "");
        tandem_dyn_error("ENOSYM", msg ? msg : "DynError: init symbol missing");
        free(msg);
        free(init_sym);
        free(free_sym);
        free(fstr_sym);
        free(farr_sym);
        free(lerr_sym);
        dlclose(dl);
        cabi_manifest_free(&probe);
        return NULL;
    }
    free(init_sym);
    free(free_sym);
    free(fstr_sym);
    free(farr_sym);
    free(lerr_sym);
    probe.dl = dl;
    probe.path = dup_rt(path);
    CabiHandle *h = (CabiHandle *)malloc(sizeof *h);
    if (!h) {
        dlclose(dl);
        cabi_manifest_free(&probe);
        return NULL;
    }
    *h = probe;
    h->next = cabi_handles;
    cabi_handles = h;
    return h;
}

// Open (or reuse) a C-ABI module, verify every function the declaration names
// against the manifest, and run the module's initialisation once. Runs no
// code of a file whose manifest does not match. Throws a DynError and returns
// NULL on failure.
void *tandem_cabi_open(const char *spec, int n, const char *const *names,
                       const char *const *sigs) {
    char searched[2048];
    char *path = cabi_resolve(spec, searched, sizeof searched);
    if (!path) {
        char *msg = cabi_fmt(
            "DynError: no C ABI module named '%s' was found (searched: %s)", spec, searched);
        tandem_dyn_error("ENOPATH", msg ? msg : "DynError: module not found");
        free(msg);
        return NULL;
    }
    for (CabiHandle *h = cabi_handles; h; h = h->next) {
        if (strcmp(h->path, path) == 0) {
            free(path);
            if (!cabi_check_decls(h, h->path, n, names, sigs)) return NULL;
            return h;
        }
    }
    bool saw_tandem_abi = false;
    char *text = cabi_manifest_in_file(path, &saw_tandem_abi);
    if (!text) {
        char *msg = saw_tandem_abi
                        ? cabi_fmt("DynError: '%s' is a Tandem-ABI plugin (TDMDBI1); load it "
                                   "with dyn, not an extern module",
                                   path)
                        : cabi_fmt("DynError: '%s' is not a C ABI module: it carries no %s "
                                   "manifest (build it with --c-shared)",
                                   path, TDM_CABI_MAGIC);
        tandem_dyn_error("ENOMANIFEST", msg ? msg : "DynError: no C ABI manifest");
        free(msg);
        free(path);
        return NULL;
    }
    CabiHandle *h = cabi_load_handle(path, text);
    free(text);
    if (!h) {
        free(path);
        return NULL;
    }
    if (!cabi_check_decls(h, h->path, n, names, sigs)) {
        free(path);
        return NULL;
    }
    int rc = h->init_fn ? h->init_fn() : 0;
    if (rc != 0) {
        const char *why = h->last_error_fn ? h->last_error_fn() : NULL;
        char *msg = cabi_fmt("DynError: '%s' failed to initialise: %s", path,
                             why && *why ? why : "module init returned nonzero");
        tandem_dyn_error("ENOLOAD", msg ? msg : "DynError: init failed");
        free(msg);
        free(path);
        return NULL;
    }
    free(path);
    return h;
}

void *tandem_cabi_sym(void *handle, const char *name) {
    CabiHandle *h = (CabiHandle *)handle;
    if (!h) return NULL;
    CabiEntry *e = cabi_find(h, name);
    if (!e) {
        char *msg = cabi_fmt("DynError: '%s' does not export '%s'", h->path, name);
        tandem_dyn_error("ENOSYM", msg ? msg : "DynError: symbol not found");
        free(msg);
        return NULL;
    }
    void *p = dlsym(h->dl, e->symbol);
    if (!p) {
        char *msg = cabi_fmt("DynError: '%s' lists '%s' in its manifest but carries no symbol %s",
                             h->path, name, e->symbol);
        tandem_dyn_error("ENOSYM", msg ? msg : "DynError: symbol not found");
        free(msg);
        return NULL;
    }
    return p;
}

void tandem_cabi_raise_if_error(void *handle) {
    CabiHandle *h = (CabiHandle *)handle;
    if (!h || !h->last_error_fn) return;
    const char *msg = h->last_error_fn();
    if (msg && *msg) tandem_throw(tandem_error_new(msg));
}

void tandem_cabi_free_value(void *handle, void *p) {
    if (!p) return;
    CabiHandle *h = (CabiHandle *)handle;
    if (h && h->free_fn) h->free_fn(p);
    else free(p);
}

// The Tandem call glue has already copied the returned bytes/elements into its
// own value; it releases the module's buffer through the module's own entry for
// the type it got, so the allocation and the release always pair.
void tandem_cabi_free_str(void *handle, const char *p, uint64_t len) {
    if (!p) return;
    CabiHandle *h = (CabiHandle *)handle;
    if (h && h->free_str_fn) h->free_str_fn((TdmStr){p, len});
    else tandem_cabi_free_value(handle, (void *)p);
}

void tandem_cabi_free_array(void *handle, const void *p, uint64_t len) {
    if (!p) return;
    CabiHandle *h = (CabiHandle *)handle;
    if (h && h->free_array_fn) h->free_array_fn((TdmSlice){p, len});
    else tandem_cabi_free_value(handle, (void *)p);
}

// ---- callbacks -------------------------------------------------------------
//
// A C function pointer travels into an export as a Tandem closure whose code
// pointer is a generated trampoline and whose first cell holds the address.
// The closure is created at the call's entry and its cell is cleared when the
// call returns, so a Tandem function that stores the callback somewhere cannot
// call it after the boundary call that received it: the trampoline then finds
// no target and raises ECALLBACK.

Value tandem_cabi_callback_new(void *trampoline, int nparams, void *fnptr) {
    Value v = tandem_closure_new(trampoline, (uint32_t)nparams, 0, 1, (uint32_t)nparams,
                                 (uint32_t)nparams);
    Fn *f = as_fn(v);
    if (f) f->cells[0] = from_double((double)(uintptr_t)fnptr);
    return v;
}

void *tandem_cabi_callback_target(Value self) {
    if (!is_ptr(self) || ((Obj *)to_ptr(self))->tag != T_FN) return NULL;
    Fn *f = as_fn(self);
    if (!f || f->ncells < 1 || f->cells[0] == V_UNDEF) return NULL;
    return (void *)(uintptr_t)to_double(f->cells[0]);
}

void tandem_cabi_callback_release(Value self) {
    if (!is_ptr(self) || ((Obj *)to_ptr(self))->tag != T_FN) return;
    Fn *f = as_fn(self);
    if (f && f->ncells >= 1) f->cells[0] = V_UNDEF;
}

void tandem_cabi_callback_expired(void) {
    tandem_dyn_error("ECALLBACK",
                     "DynError: a C callback is only valid during the call that received it");
}

void tandem_cabi_null_callback(const char *name) {
    char buf[160];
    snprintf(buf, sizeof buf, "callback argument '%s' is null", name ? name : "?");
    cabi_set_error(buf);
}
