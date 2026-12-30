// Dynamic libraries: a running Tandem program loading a compiled Tandem
// library it did not link. The contract is docs/dynamic-libraries.md; the four
// decisions that shape this file are:
//
//   1. A `--shared` build carries a text manifest, and the loader reads it out
//      of the *file* before dlopen. A library built for another ABI or another
//      runtime generation is refused without a line of its code having run, so
//      a mismatch is a DynError rather than a crash.
//   2. The runtime is not duplicated into the library. A `--shared` build
//      leaves the runtime's symbols undefined and the host exports them
//      (-rdynamic on ELF, the default on Darwin), so both sides share one
//      allocator and one collector. That is why a string, an array, an instance
//      or a closure crosses unchanged: it is the same heap object, and the
//      marker finds it the same way it finds any other.
//   3. Every failure is a DynError with a code from a closed set, so a program
//      handles it with `catch` and a switch on `e.code`.
//   4. There is no unload. See the note above tandem_dyn_open.

#define _GNU_SOURCE
#include "tandem.h"
#include "version.h"
#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __APPLE__
#define TDM_LIB_SUFFIX ".dylib"
#else
#define TDM_LIB_SUFFIX ".so"
#endif

// A bigger manifest than this is not a Tandem surface; the cap is what keeps a
// file that happens to contain the magic line from being read as one.
#define DYN_MANIFEST_MAX (256 * 1024)

// The ABI's calling convention: every exported symbol is a function of this
// shape. The six argument slots are always passed, padded with undefined, so a
// wrapper can read all six without knowing the arity.
typedef Value (*TdmExport)(Value self, int argc, Value a0, Value a1, Value a2, Value a3,
                           Value a4, Value a5);
typedef Value (*TdmLoad)(Value self, int argc, Value *argv);

static char *fmt_rt(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static char *fmt_rt(const char *fmt, ...) {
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

static char *dup_rt(const char *s) {
    size_t n = strlen(s);
    char *out = (char *)malloc(n + 1);
    if (out) memcpy(out, s, n + 1);
    return out;
}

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

// The manifest a compiled library carries. It is a NUL-terminated string
// constant in the image, so finding the magic line and taking everything up to
// the terminator is the whole reader -- no ELF or Mach-O parsing, and no code
// run. malloc'd, or NULL when this file is not a Tandem library.
char *tandem_dyn_manifest_in_file(const char *path) {
    size_t len = 0;
    char *raw = read_bytes(path, &len);
    if (!raw) return NULL;
    size_t magic_len = strlen(TDM_DYN_MAGIC);
    char *found = NULL;
    for (size_t i = 0; i + magic_len <= len; i++) {
        if (raw[i] == TDM_DYN_MAGIC[0] && memcmp(raw + i, TDM_DYN_MAGIC, magic_len) == 0) {
            found = raw + i;
            break;
        }
    }
    char *out = NULL;
    if (found) {
        size_t avail = len - (size_t)(found - raw);
        size_t n = 0;
        while (n < avail && found[n] != '\0' && n < DYN_MANIFEST_MAX) n++;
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

// ---- the parsed manifest -------------------------------------------------

typedef struct {
    const char *name;
    const char *sig;
} DynEntry;

typedef struct {
    char *text;    // the manifest, owned by the parsed struct
    DynEntry *entries;
    int nentries;
    char *name;    // the library's own name
    char *runtime; // the tandem version it was built against
    int abi;
} DynManifest;

static void manifest_free(DynManifest *m) {
    free(m->entries);
    free(m->text);
    m->entries = NULL;
    m->text = NULL;
}

// A line at a time: "key value...". Every key the format defines is one word,
// and the two whose value is free text (the name, an export's signature) take
// the rest of the line verbatim so a signature's spaces survive.
static bool manifest_parse(char *text, DynManifest *m) {
    memset(m, 0, sizeof *m);
    m->text = text;
    char *at = text;
    bool first = true;
    int cap = 0;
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
            if (strcmp(line, TDM_DYN_MAGIC) != 0) return false;
            first = false;
            continue;
        }
        if (!*line) continue;
        char *space = strchr(line, ' ');
        if (!space) return false;
        *space = 0;
        char *value = space + 1;
        if (strcmp(line, "name") == 0) {
            m->name = value;
        } else if (strcmp(line, "abi") == 0) {
            m->abi = atoi(value);
        } else if (strcmp(line, "runtime") == 0) {
            m->runtime = value;
        } else if (strcmp(line, "exports") == 0) {
            int n = atoi(value);
            if (n < 0 || n > 4096) return false;
            m->entries = (DynEntry *)calloc((size_t)(n > 0 ? n : 1), sizeof(DynEntry));
            m->nentries = n;
            cap = n;
            (void)cap;
        } else if (strcmp(line, "fn") == 0 || strcmp(line, "const") == 0) {
            // "fn add (number, number) => number"
            char *sig = strchr(value, ' ');
            if (!sig) return false;
            *sig = 0;
            for (int i = 0; i < m->nentries; i++) {
                if (!m->entries[i].name) {
                    m->entries[i].name = value;
                    m->entries[i].sig = sig + 1;
                    break;
                }
            }
        }
    }
    return m->nentries >= 0 && m->name && m->abi > 0 && m->runtime;
}

// A signature without the names a caller gave its parameters, and without the
// spaces that carry no meaning: "(value: number) => void" and
// "(number) => void" are one type. A record type's keys are part of the type
// and stay, which is why only a parameter list -- the inside of a `(` that has
// not been closed yet -- loses a leading `name:`.
static char *sig_normalize(const char *s) {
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
                // A parameter's name: dropped, and what follows is its type.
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

// A signature compared the way a reader would read it: whitespace is not part
// of the meaning of "(number, string) => boolean", a caller that writes
// "(number,string)=>boolean" means the same thing, and the names a caller gives
// its parameters are its own business.
static bool sig_equal(const char *a, const char *b) {
    char *na = sig_normalize(a);
    char *nb = sig_normalize(b);
    bool same = na && nb && strcmp(na, nb) == 0;
    free(na);
    free(nb);
    return same;
}

// Major.minor of a version string, for the compatibility rule: a library built
// against another generation of the runtime is refused, a different patch is
// not (a patch repairs answers, it does not move the surface).
static void version_mm(const char *v, char *out, size_t cap) {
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

// ---- the resolver --------------------------------------------------------

static bool file_exists(const char *path) {
    return access(path, R_OK) == 0;
}

static char *try_candidate(const char *dir, const char *name, const char *mid) {
    char *path = mid ? fmt_rt("%s/%s/%s%s", dir, name, mid, TDM_LIB_SUFFIX)
                     : fmt_rt("%s/%s%s", dir, name, TDM_LIB_SUFFIX);
    if (path && file_exists(path)) return path;
    free(path);
    // A library built on the other platform, or a suffix-less file, is still a
    // library; the manifest decides whether it is one of ours.
    char *other = mid ? fmt_rt("%s/%s/%s.dylib", dir, name, mid)
                      : fmt_rt("%s/%s.dylib", dir, name);
    if (other && file_exists(other)) return other;
    free(other);
    return NULL;
}

// Where the program itself lives, so a plugin directory beside the binary is
// found when the program is started from another directory.
static bool exe_dir(char *buf, size_t cap) {
#ifdef __APPLE__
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

// A path (contains a slash or a library suffix) is taken as written. A name is
// searched in this order, and the list is what the error message prints:
// TANDEM_PLUGIN_PATH, then ./plugins, the working directory, a loki-installed
// package's vendor/<name>/ tree, then the program's own directory.
static void note_dir(char *searched, size_t cap, size_t *used, const char *dir) {
    if (*used + 1 < cap)
        *used += (size_t)snprintf(searched + *used, cap - *used, "%s%s", *used ? ":" : "", dir);
}

static char *resolve_spec(const char *spec, char *searched, size_t cap) {
    searched[0] = 0;
    size_t used = 0;
    if (strchr(spec, '/') || strstr(spec, ".so") || strstr(spec, ".dylib")) {
        if (file_exists(spec)) return dup_rt(spec);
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
            hit = try_candidate(at, spec, NULL);
            note_dir(searched, cap, &used, at);
            at = colon ? colon + 1 : NULL;
        }
        free(copy);
    }
    if (!hit) {
        hit = try_candidate("plugins", spec, NULL);
        note_dir(searched, cap, &used, "plugins");
    }
    if (!hit) {
        hit = try_candidate(".", spec, NULL);
        note_dir(searched, cap, &used, ".");
    }
    // The loki layout: an installed package lives in vendor/<name>/, and a
    // package that ships a library builds it into vendor/<name>/lib/.
    char *vendor = fmt_rt("vendor/%s", spec);
    if (!hit && vendor) {
        char *lib = fmt_rt("%s/lib", vendor);
        if (lib) {
            hit = try_candidate(lib, spec, NULL);
            free(lib);
        }
        if (!hit) hit = try_candidate(vendor, spec, NULL);
        note_dir(searched, cap, &used, vendor);
    }
    free(vendor);
    if (!hit) {
        char exe[4096];
        if (exe_dir(exe, sizeof exe)) {
            char *plugins = fmt_rt("%s/plugins", exe);
            if (plugins) {
                hit = try_candidate(plugins, spec, NULL);
                note_dir(searched, cap, &used, plugins);
                free(plugins);
            }
        }
    }
    return hit;
}

// ---- the loaded set ------------------------------------------------------

#define DYN_MAX_LIBS 64
static DynLib *loaded_libs[DYN_MAX_LIBS];
static int nloaded_libs;

static void register_lib(DynLib *lib) {
    if (nloaded_libs < DYN_MAX_LIBS) loaded_libs[nloaded_libs++] = lib;
}

// ---- the callable a symbol becomes --------------------------------------

// The cells of the Fn below: the target, the library (so the handle cannot be
// collected while a callable for it is alive), the arity, and the export's name
// (the runtime's own name table is keyed by code pointer, and every callable
// here shares one trampoline).
static Value dyn_trampoline(Value self, int argc, Value *argv);

static Value make_callable(Value lib, const char *name, TdmExport target, int min, int max) {
    Value fn = tandem_closure_new((void *)dyn_trampoline, 0, FN_BUILTIN | FN_MEM, 5,
                                  (uint32_t)min, (uint32_t)max);
    Fn *f = as_fn(fn);
    // A pointer is 48 bits in this runtime (see MASK48), so a double holds one
    // exactly; the target is read back in dyn_trampoline.
    f->cells[0] = from_double((double)(uintptr_t)target);
    f->cells[1] = lib;
    f->cells[2] = from_double((double)min);
    f->cells[3] = from_double((double)max);
    f->cells[4] = tandem_str_new(name, strlen(name));
    return fn;
}

static Value dyn_trampoline(Value self, int argc, Value *argv) {
    Fn *f = (is_ptr(self) && ((Obj *)to_ptr(self))->tag == T_FN) ? as_fn(self) : NULL;
    if (!f) {
        tandem_dyn_error("EARITY", "DynError: a library callable was invoked without its own "
                                   "function value (call it as a plain function)");
        return V_UNDEF;
    }
    TdmExport target = (TdmExport)(uintptr_t)to_double(f->cells[0]);
    int min = (int)to_double(f->cells[2]);
    int max = (int)to_double(f->cells[3]);
    if (argc < min || argc > max) {
        char msg[512];
        Str *named = is_str(f->cells[4]) ? str_view(f->cells[4]) : NULL;
        snprintf(msg, sizeof msg, "DynError: %s takes %d argument%s, called with %d",
                 named ? named->data : "an export", min, max == 1 ? "" : "s", argc);
        tandem_dyn_error("EARITY", msg);
        return V_UNDEF;
    }
    // The wrapper loads six slots unconditionally, so every call passes six:
    // the arguments, then undefined. That keeps one calling convention for
    // every arity instead of a dispatch on the number of arguments.
    Value slots[6] = {V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF};
    for (int i = 0; i < argc && i < 6; i++) slots[i] = argv[i];
    return target(V_UNDEF, argc, slots[0], slots[1], slots[2], slots[3], slots[4],
                  slots[5]);
}

// ---- the surface ---------------------------------------------------------

static DynLib *as_lib(Value v, int line, int col) {
    if (is_ptr(v) && ((Obj *)to_ptr(v))->tag == T_LIB) return (DynLib *)to_ptr(v);
    tandem_panic("Type error: dyn needs a library handle from dyn.open", line, col);
    return NULL;
}

// Load a library. `spec` is a path, or a name the resolver searches for.
Value tandem_dyn_open(Value spec, int line, int col) {
    Value specv = tandem_str_from_value(spec);
    const char *wanted = str_view(specv)->data;
    char searched[1024];
    char *path = resolve_spec(wanted, searched, sizeof searched);
    if (!path) {
        char msg[1400];
        snprintf(msg, sizeof msg,
                 "DynError: no library named '%s' was found (searched: %s)", wanted,
                 searched[0] ? searched : "(nothing)");
        tandem_dyn_error("ENOPATH", msg);
        return V_UNDEF;
    }
    if (!file_exists(path)) {
        char msg[1400];
        snprintf(msg, sizeof msg, "DynError: cannot read library '%s': %s", path,
                 strerror(errno));
        tandem_dyn_error("ENOPATH", msg);
        return V_UNDEF;
    }
    char *text = tandem_dyn_manifest_in_file(path);
    if (!text) {
        char msg[1400];
        snprintf(msg, sizeof msg,
                 "DynError: '%s' is not a Tandem library: it carries no %s manifest",
                 path, TDM_DYN_MAGIC);
        tandem_dyn_error("ENOMANIFEST", msg);
        return V_UNDEF;
    }
    DynManifest m;
    if (!manifest_parse(text, &m)) {
        manifest_free(&m);
        char msg[1400];
        snprintf(msg, sizeof msg, "DynError: '%s' carries a manifest this loader cannot read",
                 path);
        tandem_dyn_error("ENOMANIFEST", msg);
        return V_UNDEF;
    }
    if (m.abi != TDM_DYN_ABI) {
        char msg[1400];
        snprintf(msg, sizeof msg,
                 "DynError: '%s' was built for dynamic ABI %d; this program loads ABI %d",
                 path, m.abi, TDM_DYN_ABI);
        tandem_dyn_error("EABI", msg);
        return V_UNDEF;
    }
    char theirs[64], ours[64];
    version_mm(m.runtime, theirs, sizeof theirs);
    version_mm(TANDEM_VERSION, ours, sizeof ours);
    if (strcmp(theirs, ours) != 0) {
        char msg[1400];
        snprintf(msg, sizeof msg,
                 "DynError: '%s' was built against tandem %s and this program is %s; "
                 "dynamic libraries are refused across a runtime generation",
                 path, m.runtime, TANDEM_VERSION);
        tandem_dyn_error("EVERSION", msg);
        return V_UNDEF;
    }
    // Checked, and only now the library's own code can run. RTLD_LOCAL keeps
    // two plugins with the same internal symbol names from seeing each other.
    void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char *why = dlerror();
        char msg[1600];
        snprintf(msg, sizeof msg, "DynError: cannot load '%s': %s", path, why ? why : "dlopen failed");
        manifest_free(&m);
        tandem_dyn_error("ENOLOAD", msg);
        return V_UNDEF;
    }
    TdmLoad load = (TdmLoad)dlsym(handle, "tdm_lib_load");
    if (!load) {
        dlclose(handle);
        char msg[1400];
        snprintf(msg, sizeof msg,
                 "DynError: '%s' does not carry tdm_lib_load; it is not a Tandem library "
                 "built by `tandem build --shared`", path);
        manifest_free(&m);
        tandem_dyn_error("ENOLOAD", msg);
        return V_UNDEF;
    }
    Value nothing[6] = {V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF};
    load(V_UNDEF, 0, nothing);
    // A library whose top-level code threw leaves the exception pending: this
    // call is over, and the program's own frame decides what to do with it.
    if (tandem_exception_flag) {
        manifest_free(&m);
        return V_UNDEF;
    }

    Value exports = tandem_array_new((size_t)(m.nentries > 0 ? m.nentries : 1));
    for (int i = 0; i < m.nentries; i++) {
        if (!m.entries[i].name) continue;
        char *row = fmt_rt("%s\t%s", m.entries[i].name, m.entries[i].sig ? m.entries[i].sig : "");
        tandem_array_push(exports, tandem_str_new(row, strlen(row)));
        free(row);
    }
    DynLib *lib = (DynLib *)tandem_alloc(sizeof(DynLib));
    memset(lib, 0, sizeof *lib);
    lib->h.tag = T_LIB;
    lib->h.size = sizeof(DynLib);
    lib->path = tandem_str_new(path, strlen(path));
    lib->name = tandem_str_new(m.name, strlen(m.name));
    lib->version = tandem_str_new(m.runtime, strlen(m.runtime));
    lib->exports = exports;
    lib->handle = handle;
    lib->abi = m.abi;
    register_lib(lib);
    manifest_free(&m); // owns `text`, the manifest's own copy
    return ptr_value(lib);
}

// The index of the export `name` in the library's surface, or -1. The surface
// rows are "<name>\t<signature>".
static int export_at(Value exports, const char *name) {
    Arr *a = as_arr(exports);
    size_t n = strlen(name);
    for (uint32_t i = 0; i < a->len; i++) {
        Str *row = str_view(a->data[i]);
        if (row->len > n && row->data[n] == '\t' && memcmp(row->data, name, n) == 0)
            return (int)i;
    }
    return -1;
}

static const char *export_sig(Value exports, int at) {
    Str *row = str_view(as_arr(exports)->data[at]);
    char *tab = memchr(row->data, '\t', row->len);
    return tab ? tab + 1 : "";
}

// A callable for one exported function, after the signature check.
Value tandem_dyn_sym(Value libv, Value namev, Value expect, int line, int col) {
    DynLib *lib = as_lib(libv, line, col);
    Value name_s = tandem_str_from_value(namev);
    const char *name = str_view(name_s)->data;
    int at = export_at(lib->exports, name);
    if (at < 0) {
        char msg[1400];
        snprintf(msg, sizeof msg, "DynError: '%s' does not export '%s'", str_view(lib->name)->data,
                 name);
        tandem_dyn_error("ENOSYM", msg);
        return V_UNDEF;
    }
    const char *sig = export_sig(lib->exports, at);
    if (expect != V_UNDEF && expect != V_NULL) {
        Value want_s = tandem_str_from_value(expect);
        const char *want = str_view(want_s)->data;
        if (!sig_equal(want, sig)) {
            char msg[1600];
            snprintf(msg, sizeof msg,
                     "DynError: '%s' exports '%s' as %s, and this program expects %s",
                     str_view(lib->name)->data, name, sig, want);
            tandem_dyn_error("ESIG", msg);
            return V_UNDEF;
        }
    }
    char *symbol = fmt_rt("tdm_export_%s", name);
    TdmExport target = (TdmExport)dlsym(lib->handle, symbol);
    free(symbol);
    if (!target) {
        char msg[1400];
        snprintf(msg, sizeof msg,
                 "DynError: '%s' lists '%s' in its surface but carries no code for it",
                 str_view(lib->name)->data, name);
        tandem_dyn_error("ENOLOAD", msg);
        return V_UNDEF;
    }
    // The arity a signature states is what the callable enforces: count the
    // commas at the top level of the parameter list.
    int min = 0, max = 0;
    if (sig[0] == '(') {
        bool any = false;
        int depth = 0;
        for (const char *p = sig + 1; *p; p++) {
            if (*p == '(' || *p == '[' || *p == '{' || *p == '<') depth++;
            else if (*p == ')' || *p == ']' || *p == '}' || *p == '>') {
                if (depth == 0) break;
                depth--;
            } else if (*p == ',' && depth == 0) max++;
            else if (depth == 0 && *p != ' ') any = true;
        }
        if (any) max++;
        min = max;
    }
    return make_callable(libv, name, target, min, max);
}

// One exported constant: the wrapper takes no arguments and answers the value
// that was in the library's module slot.
Value tandem_dyn_value(Value libv, Value namev, Value expect, int line, int col) {
    Value fn = tandem_dyn_sym(libv, namev, expect, line, col);
    return tandem_call(fn, 0, NULL, line, col);
}

// What is loaded, in the order it was loaded: name, path, version, exports.
Value tandem_dyn_libs(void) {
    Value out = tandem_array_new(nloaded_libs > 0 ? (size_t)nloaded_libs : 1);
    for (int i = 0; i < nloaded_libs; i++) {
        DynLib *lib = loaded_libs[i];
        Value row = tandem_objmap_new();
        tandem_objmap_set(row, "name", lib->name);
        tandem_objmap_set(row, "path", lib->path);
        tandem_objmap_set(row, "version", lib->version);
        tandem_objmap_set(row, "abi", from_double((double)lib->abi));
        tandem_objmap_set(row, "exports", lib->exports);
        tandem_array_push(out, row);
    }
    return out;
}

// ---- Tandem-written runtime modules (docs/without-llvm.md S5/S6) ----------
//
// An interim hook for the runtime-in-Tandem port: when the environment names
// a module (`TANDEM_RUNTIME_TDM=fs,os,process`) and the directory holding its
// compiled `--shared` library (`TANDEM_RUNTIME_TDM_DIR`), a host method
// dispatcher calls the Tandem implementation first. The Tandem side exposes
// one function, `dispatch(args)`, where args is `[id, argc, a0..a5]`; it
// answers `[handled, value]` or `[false, undefined]` when the operation is
// left to the C twin. The C twin still owns the default path until the port
// is clean, and an exception raised in Tandem is left pending for the
// generated code that called the host method.

typedef Value (*TdmModuleFn)(Value self, int argc, Value a0, Value a1, Value a2,
                             Value a3, Value a4, Value a5);

extern Value tdm_export_rt_fs_dispatch(Value self, int argc, Value a0, Value a1, Value a2,
                                       Value a3, Value a4, Value a5);
extern Value tdm_export_rt_os_dispatch(Value self, int argc, Value a0, Value a1, Value a2,
                                       Value a3, Value a4, Value a5);
extern Value tdm_export_rt_process_dispatch(Value self, int argc, Value a0, Value a1,
                                            Value a2, Value a3, Value a4, Value a5);
extern int64_t tdm_rt_fs_load(void);
extern int64_t tdm_rt_os_load(void);
extern int64_t tdm_rt_process_load(void);

typedef struct TdmModule {
    const char *name;
    void *handle;
    TdmModuleFn dispatch;
    TdmModuleFn linked;
    int64_t (*linked_load)(void);
    int state; // 0 not tried, 1 loaded, -1 unavailable
} TdmModule;

static TdmModule tdm_modules[] = {
    {"fs", NULL, NULL, tdm_export_rt_fs_dispatch, tdm_rt_fs_load, 0},
    {"os", NULL, NULL, tdm_export_rt_os_dispatch, tdm_rt_os_load, 0},
    {"process", NULL, NULL, tdm_export_rt_process_dispatch, tdm_rt_process_load, 0}};

// The C twin reference for the differential harness. A produced program has
// TANDEM_RUNTIME_TDM unset and uses the Tandem modules linked into it by
// default; `TANDEM_RUNTIME_TDM=none` puts every ported surface back on its C
// twin.
bool tandem_tdm_c_twin(void) {
    const char *env = getenv("TANDEM_RUNTIME_TDM");
    return env && strcmp(env, "none") == 0;
}

// One trace line per call a linked Tandem runtime module owns, so a test can
// prove the shipped path ran the Tandem implementation rather than the C twin.
void tandem_tdm_log(const char *what) {
    const char *log = getenv("TANDEM_RUNTIME_TDM_LOG");
    if (!log || !*log) return;
    FILE *fp = fopen(log, "a");
    if (fp) {
        fprintf(fp, "%s\n", what);
        fclose(fp);
    }
}

// `TANDEM_RUNTIME_TDM` is a comma-separated module list naming which modules a
// test run wants; a module named without a directory uses the module linked
// into the program, a directory loads its --shared library as before.
static bool tdm_module_enabled(const char *name) {
    const char *env = getenv("TANDEM_RUNTIME_TDM");
    if (!env || !*env) return true;
    if (strcmp(env, "none") == 0) return false;
    size_t n = strlen(name);
    const char *p = env;
    while (*p) {
        while (*p == ',' || *p == ' ') p++;
        const char *start = p;
        while (*p && *p != ',' && *p != ' ') p++;
        if ((size_t)(p - start) == n && memcmp(start, name, n) == 0) return true;
    }
    return false;
}

// Load one module once. A module that cannot be loaded on the machine is left
// unavailable so the C twin answers; the point of the switch is comparison,
// not making a build fail for a missing optional library.
static TdmModule *tdm_module(const char *name) {
    TdmModule *m = NULL;
    for (size_t i = 0; i < sizeof tdm_modules / sizeof tdm_modules[0]; i++)
        if (strcmp(tdm_modules[i].name, name) == 0) m = &tdm_modules[i];
    if (!m || !tdm_module_enabled(name)) return NULL;
    if (m->state != 0) return m->state == 1 ? m : NULL;
    const char *dir = getenv("TANDEM_RUNTIME_TDM_DIR");
    if (!dir || !*dir) {
        // Default path: the module was linked into this program by the
        // compiler from runtime/tdm/<name>.tdm. No environment is needed.
        if (m->linked) {
            if (m->linked_load) m->linked_load();
            m->dispatch = m->linked;
            m->state = 1;
            return m;
        }
        m->state = -1;
        return NULL;
    }
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s.so", dir, name);
    void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        m->state = -1;
        return NULL;
    }
    TdmLoad load = (TdmLoad)dlsym(handle, "tdm_lib_load");
    if (load) {
        Value nothing[6] = {V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF};
        load(V_UNDEF, 0, nothing);
    }
    m->dispatch = (TdmModuleFn)dlsym(handle, "tdm_export_dispatch");
    if (!m->dispatch) {
        dlclose(handle);
        m->state = -1;
        return NULL;
    }
    m->handle = handle;
    m->state = 1;
    return m;
}

bool tandem_tdm_try(const char *module, uint32_t id, int argc, Value a0, Value a1,
                    Value a2, Value a3, Value a4, Value a5, Value *out) {
    TdmModule *m = tdm_module(module);
    if (!m) return false;
    Value args = tandem_array_new(8);
    tandem_array_push(args, from_double((double)id));
    tandem_array_push(args, from_double((double)argc));
    tandem_array_push(args, a0);
    tandem_array_push(args, a1);
    tandem_array_push(args, a2);
    tandem_array_push(args, a3);
    tandem_array_push(args, a4);
    tandem_array_push(args, a5);
    Value r = m->dispatch(V_UNDEF, 1, args, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF,
                          V_UNDEF);
    if (tandem_exception_flag) {
        *out = V_UNDEF;
        return true;
    }
    if (!is_arr(r)) return false;
    Arr *arr = as_arr(r);
    if (arr->len < 2 || arr->data[0] != V_TRUE) return false;
    *out = arr->data[1];
    // A trace line for the differential suite: one `module id` per call the
    // Tandem module owned, so a matching output proves the ported path ran.
    const char *log = getenv("TANDEM_RUNTIME_TDM_LOG");
    if (log && *log) {
        FILE *fp = fopen(log, "a");
        if (fp) {
            fprintf(fp, "%s %u\n", module, (unsigned)id);
            fclose(fp);
        }
    }
    return true;
}

// The errno value after a libc call, so a ported operation can build the same
// message the C twin does. This is a bridge, not a Tandem API: the port reads
// it through an `extern "c"` declaration.
int tandem_tdm_errno(void) { return errno; }

// Null-address tests for the Tandem runtime port: an `extern` pointer value is
// a Foreign wrapper whatever C returned, so a Tandem `=== null` never sees a
// C NULL. The port asks through these.
int tandem_tdm_ptr_null(void *p) { return p ? 0 : 1; }
int tandem_tdm_cstr_null(const char *p) { return p ? 0 : 1; }
