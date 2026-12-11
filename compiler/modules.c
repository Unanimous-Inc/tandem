// Module loading: reads a file, tokenises and parses it, and follows its
// imports. Every module is loaded once, keyed by its canonical path, so
// import cycles resolve to the same module object.

#include "ast.h"

static char *read_file(const char *path) {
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
    char *buf = (char *)arena_alloc((size_t)size + 1);
    size_t got = fread(buf, 1, (size_t)size, f);
    buf[got] = 0;
    fclose(f);
    return buf;
}

static bool has_extension(const char *path) {
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    return strchr(base, '.') != NULL;
}

// A specifier is resolved against the directory of the importing file. A
// missing ".tdm" is added. The result is the canonical path, or NULL when
// `required` is false and the file does not exist.
static char *resolve_spec(const char *from, const char *spec, int line, int col,
                          bool required) {
    char *candidate;
    if (spec[0] == '/') {
        candidate = arena_strdup(spec);
    } else if (from) {
        const char *slash = strrchr(from, '/');
        if (slash)
            candidate = str_fmt("%.*s/%s", (int)(slash - from), from, spec);
        else
            candidate = arena_strdup(spec);
    } else {
        candidate = arena_strdup(spec);
    }
    if (!has_extension(candidate)) candidate = str_fmt("%s.tdm", candidate);
    char *canon = realpath(candidate, NULL);
    if (!canon) {
        if (!required) return NULL;
        if (from)
            compile_error(line, col, "Cannot find module '%s' imported from %s",
                          spec, from);
        compile_error(line, col, "Cannot find module '%s'", spec);
    }
    char *out = arena_strdup(canon);
    free(canon);
    return out;
}

Module *module_find(Program *prog, const char *canonical_path) {
    for (int i = 0; i < prog->modules.len; i++) {
        if (strcmp(prog->modules.data[i]->path, canonical_path) == 0)
            return prog->modules.data[i];
    }
    return NULL;
}

Module *module_load(Program *prog, const char *spec, const char *from, int line,
                    int col) {
    char *canon = resolve_spec(from, spec, line, col, true);
    Module *m = module_find(prog, canon);
    if (m) return m;

    m = (Module *)arena_alloc(sizeof(Module));
    memset(m, 0, sizeof *m);
    m->path = canon;
    m->prog = prog;
    m->id = prog->modules.len;
    m->loading = true;
    vec_push(prog->modules, m);

    m->source = read_file(canon);
    if (!m->source) {
        if (from)
            compile_error(line, col, "Cannot read module '%s' imported from %s",
                          spec, from);
        compile_error(line, col, "Cannot read '%s'", spec);
    }
    TokenVec tokens = {NULL, 0, 0};
    lex(m->source, canon, &tokens);
    parse_module(m, &tokens);
    m->loading = false;
    return m;
}

// `import(expr)` with a literal specifier: load the module if it exists, but
// leave the expression to reject at run time when it does not, the way a
// dynamic import does.
Module *module_load_optional(Program *prog, const char *spec, const char *from,
                             int line, int col) {
    char *canon = resolve_spec(from, spec, line, col, false);
    if (!canon) return NULL;
    Module *m = module_find(prog, canon);
    if (m) return m;
    // It exists, so the ordinary loader can report a read error properly.
    return module_load(prog, spec, from, line, col);
}

const char *module_basename(const Module *m) {
    const char *slash = strrchr(m->path, '/');
    return slash ? slash + 1 : m->path;
}

static void visit_module(Module *m, ModuleVec *order) {
    if (m->visited) return;
    m->visited = true;
    for (int i = 0; i < m->imports.len; i++) {
        Module *target = m->imports.data[i]->target;
        if (target) visit_module(target, order);
    }
    vec_push(*order, m);
}

// Dependency order, deepest first; the entry module runs last.
void module_init_order(Program *prog) {
    for (int i = 0; i < prog->modules.len; i++) prog->modules.data[i]->visited = false;
    prog->initOrder.len = 0;
    visit_module(prog->mainModule, &prog->initOrder);
}
