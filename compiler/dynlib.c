// The export surface of a compiled Tandem library.
//
// `tandem build --shared entry.tdm -o libfoo.so` turns the entry module's
// `export`s into a shared object whose loadable surface is fixed and
// describable: one wrapper per export under a stable name, and one text
// manifest (`tdm_manifest`) that names the ABI, the runtime the library was
// built against, and every export with its signature. A loader reads that
// manifest out of the file before it runs a line of the library's code, which
// is what turns "wrong library" into a typed error instead of a crash.
//
// This file owns what the surface *is* and the text that describes it. It also
// carries the reader `tandem exports` uses, which is the same reader the
// run-time loader has: the format is one line of header and then one line per
// export, and the magic string lives in runtime/hostmethods.h so the two
// copies cannot disagree about it.

#include "ast.h"
#include "../runtime/hostmethods.h"
#include "version.h"
#include <ctype.h>

struct DynExport {
    const char *name;  // the exported name
    bool is_fn;
    FnNode *fn;        // is_fn: the function, for its id and its calling form
    Sym *sym;          // the module symbol holding the value
    char *sig;         // "(number, string) => boolean", or a constant's type
};

struct DynSurface {
    DynExport *items;
    int len;
    int cap;
    const char *module_name;
};

static void surface_add(DynSurface *s, DynExport e) {
    if (s->len == s->cap) {
        int cap = s->cap ? s->cap * 2 : 8;
        DynExport *grown = realloc(s->items, (size_t)cap * sizeof *grown);
        if (!grown) fatal_error("out of memory");
        s->items = grown;
        s->cap = cap;
    }
    s->items[s->len++] = e;
}

// The signature of an exported function, in the same text a caller writes when
// it states the signature it expects: `(number, string) => boolean`. Both sides
// go through ann_to_string, so there is one spelling of a type in this tree.
static char *fn_signature(FnNode *fn, const char *what, int line, int col) {
    if (fn->isAsync)
        compile_error(line, col,
                      "An async function cannot be exported from a shared build (%s): a "
                      "promise crosses a library boundary as a coroutine the loader cannot "
                      "await; export a synchronous function instead", what);
    if (fn->isGenerator)
        compile_error(line, col,
                      "A generator cannot be exported from a shared build (%s): its "
                      "coroutine would live in the library's image; export a function that builds the iterator instead", what);
    Buf b;
    buf_init(&b);
    buf_char(&b, '(');
    for (int i = 0; i < fn->params.len; i++) {
        Param *p = fn->params.data[i];
        if (p->rest)
            compile_error(p->line, p->col,
                          "A rest parameter cannot be exported from a shared build (%s): the "
                          "callable the loader hands out has a fixed arity; use fixed parameters", what);
        if (!p->ann)
            compile_error(p->line, p->col,
                          "Parameter '%s' of exported %s needs a type annotation: a shared "
                          "build's surface has to be describable, and an unannotated "
                          "parameter is not; write the type after the parameter name, as 'name: type'",
                          param_label(p), what);
        if (i) buf_str(&b, ", ");
        buf_str(&b, ann_to_string(p->ann));
    }
    buf_char(&b, ')');
    if (!fn->ret)
        compile_error(line, col,
                      "Exported %s needs a return type annotation: its signature is part of "
                      "the library's surface; write ': type' after the parameter list", what);
    buf_str(&b, " => ");
    buf_str(&b, ann_to_string(fn->ret));
    return b.data ? b.data : arena_strdup("() => void");
}

// Every name the entry module exports, in source order. Refusals here are the
// type-level half of the boundary: a symbol whose value cannot be described or
// whose code would outlive a safe call is refused at compile time rather than
// documented as a hazard.
DynSurface *dyn_surface(Analyzed *a) {
    DynSurface *s = (DynSurface *)calloc(1, sizeof *s);
    if (!s) fatal_error("out of memory");
    Module *m = a->prog->mainModule;
    const char *base = module_basename(m);
    char *name = arena_strdup(base);
    char *dot = strrchr(name, '.');
    if (dot && dot != name) *dot = 0;
    s->module_name = name;
    for (int i = 0; i < m->nsExports.len; i++) {
        ExportEntry *e = &m->nsExports.data[i];
        Sym *sym = e->sym;
        DynExport item;
        memset(&item, 0, sizeof item);
        item.name = e->name;
        item.sym = sym;
        if (sym->kind == SYM_FN && sym->fn) {
            item.is_fn = true;
            item.fn = sym->fn;
            item.sig = fn_signature(sym->fn, e->name, sym->fn->line, sym->fn->col);
        } else if (sym->kind == SYM_LET || sym->kind == SYM_CONST) {
            // A constant's surface is its type. The annotation is required for
            // the same reason a parameter's is: the manifest describes it, and
            // an inferred type can be narrower than what a caller expects.
            if (!sym->ann)
                compile_error(e->line, e->col,
                              "Exported value '%s' needs a type annotation: it is part of the "
                              "library's surface; write the type after the name, as 'let name: type = ...'",
                              e->name);
            item.sig = ann_to_string(sym->ann);
        } else if (sym->kind == SYM_MODULE) {
            compile_error(e->line, e->col,
                          "Exported '%s' names a module, and a namespace object cannot cross "
                          "a shared build's boundary: export the functions themselves",
                          e->name);
        } else if (sym->kind == SYM_CLASS) {
            compile_error(e->line, e->col,
                          "Exported class '%s' cannot cross a shared build's boundary: a "
                          "class object carries its methods' code, which lives in the "
                          "library. Export the functions that build and use it",
                          e->name);
        } else {
            compile_error(e->line, e->col,
                          "Exported '%s' cannot be part of a shared build's surface; export a function or an annotated 'let'/'const' instead",
                          e->name);
        }
        surface_add(s, item);
    }
    return s;
}

// The manifest: the header the loader insists on, then one line per symbol.
// Free text (the library's name, a signature) is last on its line so it may
// contain spaces.
void dyn_surface_manifest(DynSurface *s, Buf *out) {
    buf_printf(out, "%s\n", TDM_DYN_MAGIC);
    buf_printf(out, "name %s\n", s->module_name);
    buf_printf(out, "abi %d\n", TDM_DYN_ABI);
    buf_printf(out, "runtime %s\n", TANDEM_VERSION);
    buf_printf(out, "exports %d\n", s->len);
    for (int i = 0; i < s->len; i++)
        buf_printf(out, "%s %s %s\n", s->items[i].is_fn ? "fn" : "const", s->items[i].name,
                   s->items[i].sig);
}

// ---- reading a manifest back --------------------------------------------

// The manifest one file carries: the bytes from the magic line to the first NUL.
// malloc'd and NUL-terminated, or NULL when this file has none. No ELF or
// Mach-O parsing and no code run, which is the whole point of a text surface.
char *dyn_manifest_in_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long size = ftell(f);
    if (size < 0 || size > (1 << 28)) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *raw = (char *)malloc((size_t)size + 1);
    if (!raw) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(raw, 1, (size_t)size, f);
    fclose(f);
    raw[got] = 0;
    const char *magics[2] = {TDM_DYN_MAGIC, TDM_CABI_MAGIC};
    char *found = NULL;
    for (int m = 0; m < 2 && !found; m++) {
        size_t magic_len = strlen(magics[m]);
        for (size_t i = 0; i + magic_len < got; i++) {
            if (raw[i] == magics[m][0] && memcmp(raw + i, magics[m], magic_len) == 0 &&
                raw[i + magic_len] == '\n') {
                found = raw + i;
                break;
            }
        }
    }
    char *out = NULL;
    if (found) {
        size_t avail = got - (size_t)(found - raw);
        size_t n = 0;
        while (n < avail && found[n] != '\0' && n < (256 * 1024)) n++;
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

// `tandem exports <library>`: what a compiled library offers, and which runtime
// it belongs with. The answer comes from the file alone, so it works on a
// library built for another machine and cannot run anything.
//
// `--json` prints the same surface as one JSON object for tooling: the magic,
// the kind of library (`c-abi` for TDMCAB1, `tandem-abi` for TDMDBI1), the
// name, ABI number, runtime and every export with its signature. The C ABI's
// fixed entries are listed too, so a host generator needs no second source.

typedef struct {
    const char *kind;
    const char *name;
    const char *symbol;
    const char *sig;
} ExportLine;

static void json_write_str(FILE *out, const char *s) {
    fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)s ? (const unsigned char *)s
                                                            : (const unsigned char *)"";
         *p; p++) {
        switch (*p) {
            case '"': fputs("\\\"", out); break;
            case '\\': fputs("\\\\", out); break;
            case '\n': fputs("\\n", out); break;
            case '\r': fputs("\\r", out); break;
            case '\t': fputs("\\t", out); break;
            default:
                if (*p < 0x20) fprintf(out, "\\u%04x", *p);
                else fputc(*p, out);
        }
    }
    fputc('"', out);
}

// Split the manifest text in place into the header values and export lines.
// The shape is fixed: magic, name, abi, runtime, exports N, then either
// `fn <name> <symbol> <sig>` (C ABI), `fn <name> <sig>` / `const <name> <sig>`
// (Tandem ABI), and for the C ABI the fixed entry lines (init, free, free_str,
// free_array, last_error).
static int exports_parse_json(char *text, bool *cabi) {
    char *name = NULL, *runtime = NULL;
    int abi = 0, declared = 0;
    ExportLine entries[4096];
    int nentries = 0;
    const char *fixed_keys[] = {"init", "free", "free_str", "free_array", "last_error"};
    const char *fixed_vals[5] = {NULL, NULL, NULL, NULL, NULL};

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
            first = false;
            *cabi = strcmp(line, TDM_CABI_MAGIC) == 0;
            continue;
        }
        if (!*line) continue;
        char *space = strchr(line, ' ');
        if (!space) continue;
        *space = 0;
        char *value = space + 1;
        if (strcmp(line, "name") == 0) {
            name = value;
        } else if (strcmp(line, "abi") == 0) {
            abi = atoi(value);
        } else if (strcmp(line, "runtime") == 0) {
            runtime = value;
        } else if (strcmp(line, "exports") == 0) {
            declared = atoi(value);
        } else if (strcmp(line, "fn") == 0 && nentries < 4096) {
            ExportLine e = {0};
            e.kind = "fn";
            if (*cabi) {
                char *sp1 = strchr(value, ' ');
                if (!sp1) continue;
                *sp1 = 0;
                char *sp2 = strchr(sp1 + 1, ' ');
                if (!sp2) continue;
                *sp2 = 0;
                e.name = value;
                e.symbol = sp1 + 1;
                e.sig = sp2 + 1;
            } else {
                char *sp1 = strchr(value, ' ');
                if (!sp1) continue;
                *sp1 = 0;
                e.name = value;
                e.sig = sp1 + 1;
            }
            entries[nentries++] = e;
        } else if (strcmp(line, "const") == 0 && !*cabi && nentries < 4096) {
            char *sp1 = strchr(value, ' ');
            if (!sp1) continue;
            *sp1 = 0;
            ExportLine e = {0};
            e.kind = "const";
            e.name = value;
            e.sig = sp1 + 1;
            entries[nentries++] = e;
        } else if (*cabi) {
            for (int i = 0; i < 5; i++)
                if (strcmp(line, fixed_keys[i]) == 0) fixed_vals[i] = value;
        }
    }

    printf("{\n");
    printf("  \"magic\": \"%s\",\n", *cabi ? TDM_CABI_MAGIC : TDM_DYN_MAGIC);
    printf("  \"platform\": \"%s\",\n", *cabi ? "c-abi" : "tandem-abi");
    printf("  \"name\": ");
    json_write_str(stdout, name ? name : "");
    printf(",\n");
    printf("  \"abi\": %d,\n", abi);
    printf("  \"runtime\": ");
    json_write_str(stdout, runtime ? runtime : "");
    printf(",\n");
    printf("  \"declared\": %d,\n", declared);
    printf("  \"exports\": [");
    for (int i = 0; i < nentries; i++) {
        printf("%s\n    {\"kind\": ", i ? "," : "");
        json_write_str(stdout, entries[i].kind);
        printf(", \"name\": ");
        json_write_str(stdout, entries[i].name ? entries[i].name : "");
        if (entries[i].symbol) {
            printf(", \"symbol\": ");
            json_write_str(stdout, entries[i].symbol);
        }
        printf(", \"signature\": ");
        json_write_str(stdout, entries[i].sig ? entries[i].sig : "");
        printf("}");
    }
    printf("%s],\n", nentries ? "\n  " : "");
    printf("  \"entries\": {");
    int emitted = 0;
    for (int i = 0; i < 5; i++) {
        if (!fixed_vals[i]) continue;
        printf("%s\n    ", emitted ? "," : "");
        json_write_str(stdout, fixed_keys[i]);
        printf(": ");
        json_write_str(stdout, fixed_vals[i]);
        emitted++;
    }
    printf("%s}\n}\n", emitted ? "\n  " : "");
    return 0;
}

int exports_command(const char *path, bool json) {
    char *text = dyn_manifest_in_file(path);
    if (!text) {
        fprintf(stderr, "tandem: %s is not a Tandem library\n", path);
        fprintf(stderr, "tandem: it carries no manifest (build it with --shared or "
                        "--c-shared)\n");
        return 1;
    }
    if (json) {
        bool cabi = false;
        return exports_parse_json(text, &cabi);
    }
    // The header line is the magic, which the reader has already matched; print
    // what follows it as the description.
    const char *at = strchr(text, '\n');
    printf("%s\n", at ? at + 1 : "");
    free(text);
    return 0;
}

// The accessors the code generator and the driver read the surface through: the
// struct stays private to this file so there is one description of it.
int dyn_surface_len(DynSurface *s) { return s->len; }
DynExport *dyn_surface_at(DynSurface *s, int i) {
    return i >= 0 && i < s->len ? &s->items[i] : NULL;
}
const char *dyn_export_name(DynExport *e) { return e->name; }
const char *dyn_export_sig(DynExport *e) { return e->sig; }
FnNode *dyn_export_fn(DynExport *e) { return e->fn; }
Sym *dyn_export_sym(DynExport *e) { return e->sym; }
bool dyn_export_is_fn(DynExport *e) { return e->is_fn; }

// ---- the C-ABI surface (docs/c-abi-modules.md) ---------------------------
//
// `tandem build --c-shared foo.tdm -o libfoo.so` exports the entry module's
// functions under plain C types. This is the same manifest idea as the
// Tandem-ABI surface above, with its own magic (`TDMCAB1`), a C symbol per
// export, and a check that the declared Tandem type has a C spelling at all.

struct CAbiExport {
    char *name;
    char *symbol;
    FnNode *fn;
    char *sig;
    CAbiKind ret;
    CAbiKind retElem;
    CAbiKind *params;
    CAbiKind *paramElems;
    CAbiCallSig **paramCbs;
    int nparams;
};

struct CAbiSurface {
    CAbiExport *items;
    int len;
    int cap;
    const char *module_name;
};

static const char *cabi_kind_type(CAbiKind k, int *ok) {
    *ok = 1;
    switch (k) {
        case CABIK_I8: return "int8_t";
        case CABIK_U8: return "uint8_t";
        case CABIK_I16: return "int16_t";
        case CABIK_U16: return "uint16_t";
        case CABIK_I32: return "int32_t";
        case CABIK_U32: return "uint32_t";
        case CABIK_I64: return "int64_t";
        case CABIK_U64: return "uint64_t";
        case CABIK_F64: return "double";
        case CABIK_BOOL: return "_Bool";
        case CABIK_CHAR: return "uint32_t";
        case CABIK_VOID: return "void";
        case CABIK_STRING: return "tdm_str";
        case CABIK_CSTRING: return "char *";
        case CABIK_PTR: return "void *";
        default: *ok = 0; return "?";
    }
}

static const char *cabi_elem_name(CAbiKind k) {
    switch (k) {
        case CABIK_I8: return "i8";
        case CABIK_U8: return "u8";
        case CABIK_I16: return "i16";
        case CABIK_U16: return "u16";
        case CABIK_I32: return "i32";
        case CABIK_U32: return "u32";
        case CABIK_I64: return "i64";
        case CABIK_U64: return "u64";
        case CABIK_F64: return "f64";
        case CABIK_BOOL: return "bool";
        case CABIK_CHAR: return "char";
        default: return "?";
    }
}

static int cabi_kind_of(TypeAnn *ann, CAbiKind *elem);

// A function type annotation as a C callback signature, or NULL when the
// shape cannot cross: the parameters are scalars, string, cstring or ptr and
// the return is a scalar or void. Strings come back by value, slices do not
// come back from a callback in this cut.
static CAbiCallSig *cabi_call_sig(TypeAnn *ann) {
    if (!ann || ann->kind != ANN_FN) return NULL;
    if (ann->as.fn.nparams > 6) return NULL;
    CAbiCallSig *cs = (CAbiCallSig *)calloc(1, sizeof *cs);
    if (!cs) fatal_error("out of memory");
    cs->nparams = ann->as.fn.nparams;
    cs->params = ann->as.fn.nparams
                     ? (CAbiKind *)calloc((size_t)ann->as.fn.nparams, sizeof(CAbiKind))
                     : NULL;
    for (int i = 0; i < ann->as.fn.nparams; i++) {
        CAbiKind elem;
        int k = cabi_kind_of(ann->as.fn.params[i], &elem);
        if (k < 0 || k == CABIK_VOID || k == CABIK_SLICE || k == CABIK_CALLBACK) {
            free(cs->params);
            free(cs);
            return NULL;
        }
        cs->params[i] = (CAbiKind)k;
    }
    CAbiKind relem;
    int rk = cabi_kind_of(ann->as.fn.ret, &relem);
    if (rk < 0 || rk == CABIK_SLICE || rk == CABIK_CALLBACK || rk == CABIK_STRING ||
        rk == CABIK_CSTRING || rk == CABIK_PTR) {
        free(cs->params);
        free(cs);
        return NULL;
    }
    cs->ret = (CAbiKind)rk;
    return cs;
}

// The C ABI kind of one Tandem annotation, or -1 when it has none.
static int cabi_kind_of(TypeAnn *ann, CAbiKind *elem) {
    CAbiKind dummy;
    if (!elem) elem = &dummy;
    *elem = -1;
    if (!ann || (ann->kind != ANN_PRIM && ann->kind != ANN_ARRAY)) return -1;
    if (ann->kind == ANN_ARRAY) {
        TypeAnn *of = ann->as.array.of;
        if (!of || of->kind != ANN_PRIM) return -1;
        CAbiKind e;
        switch (of->as.prim) {
            case PRIM_I8: e = CABIK_I8; break;
            case PRIM_U8: e = CABIK_U8; break;
            case PRIM_I16: e = CABIK_I16; break;
            case PRIM_U16: e = CABIK_U16; break;
            case PRIM_I32: e = CABIK_I32; break;
            case PRIM_U32: e = CABIK_U32; break;
            case PRIM_I64: e = CABIK_I64; break;
            case PRIM_U64: e = CABIK_U64; break;
            case PRIM_F64: e = CABIK_F64; break;
            case PRIM_BOOLEAN: e = CABIK_BOOL; break;
            case PRIM_CHAR: e = CABIK_CHAR; break;
            default: return -1;
        }
        if (elem) *elem = e;
        return CABIK_SLICE;
    }
    *elem = -1;
    switch (ann->as.prim) {
        case PRIM_I8: return CABIK_I8;
        case PRIM_U8: return CABIK_U8;
        case PRIM_I16: return CABIK_I16;
        case PRIM_U16: return CABIK_U16;
        case PRIM_I32: return CABIK_I32;
        case PRIM_U32: return CABIK_U32;
        case PRIM_I64: return CABIK_I64;
        case PRIM_U64: return CABIK_U64;
        case PRIM_F64: return CABIK_F64;
        case PRIM_BOOLEAN: return CABIK_BOOL;
        case PRIM_CHAR: return CABIK_CHAR;
        case PRIM_STRING: return CABIK_STRING;
        case PRIM_CSTRING: return CABIK_CSTRING;
        case PRIM_PTR: return CABIK_PTR;
        case PRIM_VOID: return CABIK_VOID;
        default: return -1;
    }
}

int cabi_kind_ann(TypeAnn *ann, CAbiKind *elem) {
    return cabi_kind_of(ann, elem);
}

char *cabi_fn_sig(FnNode *fn) {
    Buf b;
    buf_init(&b);
    buf_char(&b, '(');
    for (int i = 0; i < fn->params.len; i++) {
        Param *p = fn->params.data[i];
        if (i) buf_str(&b, ", ");
        buf_str(&b, p->ann ? ann_to_string(p->ann) : "any");
    }
    buf_str(&b, ") => ");
    buf_str(&b, fn->ret ? ann_to_string(fn->ret) : "void");
    return b.data ? b.data : arena_strdup("() => void");
}

static void cabi_surface_add(CAbiSurface *s, CAbiExport e) {
    if (s->len == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 8;
        CAbiExport *grown = realloc(s->items, (size_t)s->cap * sizeof *grown);
        if (!grown) fatal_error("out of memory");
        s->items = grown;
    }
    s->items[s->len++] = e;
}

static char *cabi_sanitize_name(const char *base) {
    size_t n = strlen(base);
    char *out = (char *)arena_alloc(n + 1);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)base[i];
        out[i] = (isalnum(c) || c == '_') ? (char)c : '_';
    }
    out[n] = 0;
    return out;
}

CAbiSurface *cabi_surface(Analyzed *a) {
    CAbiSurface *s = (CAbiSurface *)calloc(1, sizeof *s);
    if (!s) fatal_error("out of memory");
    Module *m = a->prog->mainModule;
    const char *base = module_basename(m);
    char *name = arena_strdup(base);
    char *dot = strrchr(name, '.');
    if (dot && dot != name) *dot = 0;
    char *mod = cabi_sanitize_name(name);
    if (!*mod)
        compile_error(m->body.len ? m->body.data[0]->line : 1, 1,
                      "A C ABI module needs a name that spells a C identifier; this file's "
                      "name has none");
    s->module_name = mod;
    for (int i = 0; i < m->nsExports.len; i++) {
        ExportEntry *e = &m->nsExports.data[i];
        Sym *sym = e->sym;
        if (!(sym->kind == SYM_FN && sym->fn)) {
            compile_error(e->line, e->col,
                          "Exported '%s' cannot be part of a C ABI module's surface: only "
                          "functions cross this boundary",
                          e->name);
            continue;
        }
        FnNode *fn = sym->fn;
        if (fn->isAsync || fn->isGenerator)
            compile_error(fn->line, fn->col,
                          "Exported '%s' cannot be a C ABI export: a coroutine has no C "
                          "calling convention",
                          e->name);
        if (fn->tparams.len)
            compile_error(fn->line, fn->col,
                          "Exported '%s' cannot be a C ABI export: a generic function has "
                          "no C spelling",
                          e->name);
        if (fn->params.len > 6)
            compile_error(fn->line, fn->col,
                          "Exported '%s' has more than six parameters; the first C ABI cut "
                          "passes at most six",
                          e->name);
        if (!fn->ret)
            compile_error(fn->line, fn->col,
                          "Exported '%s' needs a return type annotation: it is part of the "
                          "module's C ABI surface",
                          e->name);
        CAbiExport item;
        memset(&item, 0, sizeof item);
        item.name = e->name;
        item.symbol = str_fmt("tdm_%s_%s", mod, e->name);
        item.fn = fn;
        item.sig = cabi_fn_sig(fn);
        item.nparams = fn->params.len;
        item.params = fn->params.len
                          ? (CAbiKind *)calloc((size_t)fn->params.len, sizeof(CAbiKind))
                          : NULL;
        item.paramElems = fn->params.len
                              ? (CAbiKind *)calloc((size_t)fn->params.len, sizeof(CAbiKind))
                              : NULL;
        item.paramCbs = fn->params.len
                            ? (CAbiCallSig **)calloc((size_t)fn->params.len,
                                                     sizeof(CAbiCallSig *))
                            : NULL;
        for (int p = 0; p < fn->params.len; p++) {
            Param *par = fn->params.data[p];
            if (par->rest)
                compile_error(par->line, par->col,
                              "A rest parameter cannot cross a C ABI boundary: the C "
                              "signature has a fixed arity");
            if (par->ann && par->ann->kind == ANN_FN) {
                CAbiCallSig *cs = cabi_call_sig(par->ann);
                if (!cs)
                    compile_error(par->line, par->col,
                                  "Parameter '%s' of exported '%s' has type %s, which has no "
                                  "C callback spelling here; a callback takes i8..u64, f64, "
                                  "boolean, char, string, cstring or ptr parameters and "
                                  "returns a scalar or void",
                                  par->name, e->name, ann_to_string(par->ann));
                item.params[p] = CABIK_CALLBACK;
                item.paramCbs[p] = cs;
                continue;
            }
            CAbiKind elem = -1;
            int k = par->ann ? cabi_kind_of(par->ann, &elem) : -1;
            if (k < 0 || k == CABIK_VOID)
                compile_error(par->line, par->col,
                              "Parameter '%s' of exported '%s' has type %s, which has no C "
                              "ABI spelling here; the C ABI passes i8..u64, f64, boolean, "
                              "char, string, cstring, ptr and scalar arrays",
                              par->name, e->name,
                              par->ann ? ann_to_string(par->ann) : "unannotated");
            item.params[p] = (CAbiKind)k;
            item.paramElems[p] = elem;
        }
        CAbiKind relem = -1;
        int rk = cabi_kind_of(fn->ret, &relem);
        if (rk < 0)
            compile_error(fn->line, fn->col,
                          "Exported '%s' returns %s, which has no C ABI spelling here; the "
                          "C ABI returns i8..u64, f64, boolean, char, string, cstring, ptr, "
                          "scalar arrays or void",
                          e->name, ann_to_string(fn->ret));
        item.ret = (CAbiKind)rk;
        item.retElem = relem;
        cabi_surface_add(s, item);
    }
    return s;
}

void cabi_surface_manifest(CAbiSurface *s, Buf *out) {
    buf_printf(out, "%s\n", TDM_CABI_MAGIC);
    buf_printf(out, "name %s\n", s->module_name);
    buf_printf(out, "abi %d\n", TDM_CABI);
    buf_printf(out, "runtime %s\n", TANDEM_VERSION);
    buf_printf(out, "exports %d\n", s->len);
    for (int i = 0; i < s->len; i++)
        buf_printf(out, "fn %s %s %s\n", s->items[i].name, s->items[i].symbol,
                   s->items[i].sig);
    buf_printf(out, "init tdm_%s_init\n", s->module_name);
    buf_printf(out, "free tdm_%s_free\n", s->module_name);
    buf_printf(out, "free_str tdm_%s_free_str\n", s->module_name);
    buf_printf(out, "free_array tdm_%s_free_array\n", s->module_name);
    buf_printf(out, "last_error tdm_%s_last_error\n", s->module_name);
}

int cabi_write_header(CAbiSurface *s, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return 1;
    fprintf(f, "/* Generated by tandem from %s's C ABI manifest. */\n", s->module_name);
    fprintf(f, "#ifndef TDM_%s_H\n#define TDM_%s_H\n#include <stddef.h>\n"
               "#include <stdint.h>\n\n",
            s->module_name, s->module_name);
    fprintf(f, "typedef struct { const char *ptr; size_t len; } tdm_str;\n");
    fprintf(f, "typedef struct { const void *ptr; size_t len; } tdm_slice;\n");
    const char *seen[64];
    int nseen = 0;
    for (int i = 0; i < s->len; i++) {
        CAbiExport *e = &s->items[i];
        for (int p = 0; p < e->nparams; p++) {
            if (e->params[p] != CABIK_CALLBACK) continue;
            CAbiCallSig *cs = e->paramCbs[p];
            int rok = 1;
            const char *cret = cabi_kind_type(cs->ret, &rok);
            fprintf(f, "typedef %s (*tdm_%s_cb_%s_%d)(", cret, s->module_name, e->name, p);
            for (int k = 0; k < cs->nparams; k++) {
                if (k) fprintf(f, ", ");
                int pok = 1;
                fprintf(f, "%s", cabi_kind_type(cs->params[k], &pok));
            }
            fprintf(f, ");\n");
        }
        for (int p = 0; p <= e->nparams; p++) {
            bool is_ret = p == e->nparams;
            CAbiKind kind = is_ret ? e->ret : e->params[p];
            if (kind != CABIK_SLICE) continue;
            const char *elem = cabi_elem_name(is_ret ? e->retElem : e->paramElems[p]);
            bool dup = false;
            for (int k = 0; k < nseen; k++)
                if (strcmp(seen[k], elem) == 0) dup = true;
            if (dup) continue;
            if (nseen < 64) seen[nseen++] = elem;
            fprintf(f, "typedef tdm_slice tdm_%s_slice;\n", elem);
        }
    }
    fprintf(f, "\n");
    for (int i = 0; i < s->len; i++) {
        CAbiExport *e = &s->items[i];
        int ok = 1;
        const char *rt = e->ret == CABIK_SLICE
                             ? str_fmt("tdm_%s_slice", cabi_elem_name(e->retElem))
                             : cabi_kind_type(e->ret, &ok);
        fprintf(f, "%s %s(", rt, e->symbol);
        for (int p = 0; p < e->nparams; p++) {
            if (p) fprintf(f, ", ");
            int pok = 1;
            const char *pt;
            if (e->params[p] == CABIK_CALLBACK)
                pt = str_fmt("tdm_%s_cb_%s_%d", s->module_name, e->name, p);
            else if (e->params[p] == CABIK_SLICE)
                pt = str_fmt("tdm_%s_slice", cabi_elem_name(e->paramElems[p]));
            else
                pt = cabi_kind_type(e->params[p], &pok);
            fprintf(f, "%s a%d", pt, p);
        }
        fprintf(f, ");\n");
    }
    fprintf(f,
            "\nint tdm_%s_init(void);\nvoid tdm_%s_free(void *p);\n"
            "void tdm_%s_free_str(tdm_str s);\nvoid tdm_%s_free_array(tdm_slice s);\n"
            "const char *tdm_%s_last_error(void);\n\n#endif\n",
            s->module_name, s->module_name, s->module_name, s->module_name,
            s->module_name);
    fclose(f);
    return 0;
}

int cabi_surface_len(CAbiSurface *s) { return s->len; }
CAbiExport *cabi_surface_at(CAbiSurface *s, int i) {
    return i >= 0 && i < s->len ? &s->items[i] : NULL;
}
const char *cabi_export_name(CAbiExport *e) { return e->name; }
const char *cabi_export_symbol(CAbiExport *e) { return e->symbol; }
const char *cabi_export_sig(CAbiExport *e) { return e->sig; }
FnNode *cabi_export_fn(CAbiExport *e) { return e->fn; }
const char *cabi_surface_module(CAbiSurface *s) { return s->module_name; }
int cabi_export_nparams(CAbiExport *e) { return e->nparams; }
CAbiKind cabi_export_ret(CAbiExport *e) { return e->ret; }
CAbiKind cabi_export_ret_elem(CAbiExport *e) { return e->retElem; }
CAbiKind cabi_export_param(CAbiExport *e, int i) {
    return i >= 0 && i < e->nparams ? e->params[i] : CABIK_VOID;
}
CAbiKind cabi_export_param_elem(CAbiExport *e, int i) {
    return i >= 0 && i < e->nparams ? e->paramElems[i] : CABIK_VOID;
}
CAbiCallSig *cabi_export_param_cb(CAbiExport *e, int i) {
    return e && i >= 0 && i < e->nparams && e->paramCbs ? e->paramCbs[i] : NULL;
}
