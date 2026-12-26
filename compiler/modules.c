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

// ---- installed packages --------------------------------------------------
//
// A *bare* specifier -- no slash and not starting with "." -- names an
// installed package, not a file: `import { connect } from "redis"`. The package
// is a directory under the loki prefix, and its entry module is whatever its
// own `package.tdm` declares with `entry`. Nothing guesses: a package without
// that key is refused, naming the key, rather than silently taking main.tdm.
//
// The prefix is the one loki installs to: $LOKI_PREFIX, else $HOME/.loki. One
// env var, read here and nowhere else.
//
// Every specifier with a slash -- "./x", "../x", "/abs", and even
// "redis/src/main.tdm" -- stays a path relative to the importing file, as it
// always was, so code that really means a file keeps working.

static char *loki_prefix(void) {
    const char *env = getenv("LOKI_PREFIX");
    if (env && *env) return arena_strdup(env);
    const char *home = getenv("HOME");
    if (home && *home) return str_fmt("%s/.loki", home);
    return arena_strdup(".loki");
}

// The `entry` value of a package.tdm, or NULL when the file does not set one.
// A minimal reader: the manifest is data, not a program, and the module loader
// only needs this one key -- the package manager is free to add others.
static char *package_entry(const char *manifest_path) {
    FILE *f = fopen(manifest_path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long size = ftell(f);
    if (size < 0 || size > (1 << 20)) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *text = (char *)arena_alloc((size_t)size + 1);
    size_t got = fread(text, 1, (size_t)size, f);
    fclose(f);
    text[got] = 0;
    char *out = NULL;
    char *at = text;
    while (*at) {
        char *line = at;
        char *nl = strchr(at, '\n');
        if (nl) {
            *nl = 0;
            at = nl + 1;
        } else {
            at = line + strlen(line);
        }
        while (*line == ' ' || *line == '\t' || *line == '\r') line++;
        if (*line == '#' || *line == 0) continue;
        if (strncmp(line, "entry", 5) != 0) continue;
        char *q = line + 5;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '=') continue;
        q++;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '"') continue;
        q++;
        char *end = strchr(q, '"');
        if (!end) continue;
        out = arena_strndup(q, (size_t)(end - q));
        break;
    }
    return out;
}

// Locates the directory of package `name` -- the one holding its package.tdm.
// It is either what loki installed, <prefix>/lib/<name>, or a package checked
// out beside the consumer: from the file `from` upward, vendor/<name>/ then
// <name>/. `searched`, when given, receives the directories tried, in order.
// NULL when neither holds a package.tdm.
char *package_find_dir(const char *from, const char *name, Buf *searched) {
    // 1. The packages loki installed: <prefix>/lib/<name>/package.tdm.
    char *prefix = loki_prefix();
    char *installed = str_fmt("%s/lib/%s", prefix, name);
    if (searched)
        buf_printf(searched, "%s%s", searched->len ? ", " : "", installed);
    char *cand = str_fmt("%s/package.tdm", installed);
    if (access(cand, R_OK) == 0) return installed;

    // 2. A package checked out beside the consumer: from the importing file's
    // directory upward, vendor/<name>/ then <name>/, so a project with its
    // packages vendored (or a checkout of one next to the program) resolves
    // without installing anything.
    char *dir = from ? arena_strdup(from) : NULL;
    while (dir) {
        char *slash = strrchr(dir, '/');
        if (!slash) break;            // a bare name in the importer's directory
        if (slash == dir)
            dir[1] = 0;               // "/x" -> "/": the root is the last stop
        else
            *slash = 0;
        const char *sep = dir[1] == 0 ? "" : "/";
        char *vendored = str_fmt("%s%svendor/%s", dir, sep, name);
        char *vmanifest = str_fmt("%s/package.tdm", vendored);
        if (access(vmanifest, R_OK) == 0) {
            if (searched) buf_printf(searched, ", %s", vendored);
            return vendored;
        }
        char *beside = str_fmt("%s%s%s", dir, sep, name);
        char *bmanifest = str_fmt("%s/package.tdm", beside);
        if (searched) buf_printf(searched, ", %s", beside);
        if (access(bmanifest, R_OK) == 0) return beside;
        if (dir[1] == 0) break;       // "/" has no parent to walk to
    }
    return NULL;
}

// Resolve a bare package specifier to its entry module. Returns NULL when the
// package is not installed and `required` is false (an optional `import("x")`
// literal is allowed not to exist); otherwise reports why it cannot resolve,
// naming the specifier, the directories searched and the command that installs
// it -- or, when the package is there but its manifest is not described, the key
// that is missing.
static char *resolve_package(const char *from, const char *spec, int line, int col,
                             bool required) {
    // "redis.tdm" and "redis" are the same package.
    char *name = arena_strdup(spec);
    size_t n = strlen(name);
    if (n > 4 && strcmp(name + n - 4, ".tdm") == 0) name[n - 4] = 0;

    Buf searched;
    buf_init(&searched);
    char *found = package_find_dir(from, name, &searched);

    if (!found) {
        if (!required) return NULL;
        compile_error(line, col,
                      "Package '%s' is not installed; searched %s; run `loki add %s` to "
                      "install it",
                      name, searched.data ? searched.data : "(nothing)", name);
    }
    char *manifest = str_fmt("%s/package.tdm", found);
    char *entry = package_entry(manifest);
    if (!entry) {
        if (!required) return NULL;
        compile_error(line, col,
                      "Package '%s' does not declare `entry` in %s; add "
                      "`entry = \"<its entry module>\"` so `import ... from \"%s\"` can "
                      "resolve",
                      name, manifest, name);
    }
    char *candidate = entry[0] == '/' ? arena_strdup(entry) : str_fmt("%s/%s", found, entry);
    if (!has_extension(candidate)) candidate = str_fmt("%s.tdm", candidate);
    char *canon = realpath(candidate, NULL);
    if (!canon) {
        if (!required) return NULL;
        compile_error(line, col,
                      "Package '%s' declares `entry = \"%s\"` in %s, and %s does not exist",
                      name, entry, manifest, candidate);
    }
    char *out = arena_strdup(canon);
    free(canon);
    return out;
}

// A specifier is resolved against the directory of the importing file. A
// missing ".tdm" is added. The result is the canonical path, or NULL when
// `required` is false and the file does not exist.
static char *resolve_spec(const char *from, const char *spec, int line, int col,
                          bool required) {
    // A bare name is a package; anything with a slash or a leading dot is a path.
    // Two bare names are paths anyway: the file a program is started from
    // (`tandem check ok.tdm`), which has no importer, and a `.tdm` that is
    // really there beside the importer -- a file that exists is not a package.
    if (spec[0] != '.' && spec[0] != '/' && !strchr(spec, '/')) {
        size_t n = strlen(spec);
        bool named_file = from && n > 4 && strcmp(spec + n - 4, ".tdm") == 0;
        if (from && named_file) {
            const char *slash = strrchr(from, '/');
            char *beside = slash ? str_fmt("%.*s/%s", (int)(slash - from), from, spec)
                                 : arena_strdup(spec);
            named_file = access(beside, R_OK) == 0;
        }
        if (from && !named_file) return resolve_package(from, spec, line, col, required);
    }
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
            compile_error(line, col,
                          "Cannot find module '%s' imported from %s; check the path "
                          "relative to the importing file, and that the file exists",
                          spec, from);
        compile_error(line, col,
                      "Cannot find module '%s'; check the path and that the file exists",
                      spec);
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
            compile_error(line, col,
                          "Cannot read module '%s' imported from %s; check that the "
                          "file is readable",
                          spec, from);
        compile_error(line, col,
                      "Cannot read module '%s'; check that the file is readable", spec);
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
