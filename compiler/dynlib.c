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
    size_t magic_len = strlen(TDM_DYN_MAGIC);
    char *found = NULL;
    for (size_t i = 0; i + magic_len <= got; i++) {
        if (raw[i] == TDM_DYN_MAGIC[0] && memcmp(raw + i, TDM_DYN_MAGIC, magic_len) == 0) {
            found = raw + i;
            break;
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
int exports_command(const char *path) {
    char *text = dyn_manifest_in_file(path);
    if (!text) {
        fprintf(stderr, "tandem: %s is not a Tandem library\n", path);
        fprintf(stderr, "tandem: it carries no %s manifest (build it with --shared)\n",
                TDM_DYN_MAGIC);
        return 1;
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
