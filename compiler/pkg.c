// `tandem pkg`: a local package directory.
//
// A package is a directory with a `package.tdm` in it:
//
//   name  = "geometry"
//   entry = "src/main.tdm"
//   deps  = ["./vendor/units", "../shared"]
//
// Everything here is local and on disk. There is no registry, no network and
// no version solving -- the manifesto is explicit that a package manager is
// not this language's problem. What a program does need is the small honest
// part: find the dependencies, find each one's entry module, and load them in
// one order that is the same on every machine.
//
// The order is a depth-first post-order over the dependency list, taking the
// list in the order the manifest names it: every dependency is initialised
// before the package that names it. A dependency that is missing, or that
// reaches back to a package already on the stack, is an error with the path
// that led there.

#include "ast.h"

typedef struct {
    char *name;
    char *dir;    // canonical package directory
    char *entry;  // canonical entry module
    StrVec deps;  // canonical dependency directories, in manifest order
    int line;     // where the package was named by its parent
} Pkg;

VEC_DECL(PkgVec, Pkg);

// ---- the manifest --------------------------------------------------------

static char *read_all(const char *path) {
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

typedef struct {
    const char *path;
    const char *src;
    size_t len;
    size_t pos;
    int line;
} MLex;

static void skip_space(MLex *lx) {
    for (;;) {
        while (lx->pos < lx->len &&
               (lx->src[lx->pos] == ' ' || lx->src[lx->pos] == '\t' ||
                lx->src[lx->pos] == '\r'))
            lx->pos++;
        if (lx->pos < lx->len && lx->src[lx->pos] == '\n') {
            lx->line++;
            lx->pos++;
            continue;
        }
        if (lx->pos < lx->len && lx->src[lx->pos] == '#') {
            while (lx->pos < lx->len && lx->src[lx->pos] != '\n') lx->pos++;
            continue;
        }
        return;
    }
}

static void manifest_error(MLex *lx, const char *fmt, ...)
    __attribute__((noreturn, format(printf, 2, 3)));

static void manifest_error(MLex *lx, const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s:%d: %s\n", lx->path, lx->line, msg);
    exit(1);
}

static bool at_end(MLex *lx) {
    skip_space(lx);
    return lx->pos >= lx->len;
}

// A bare word: an identifier or a path fragment. Stops at whitespace,
// punctuation that could follow it, or the end.
static char *word(MLex *lx) {
    skip_space(lx);
    size_t start = lx->pos;
    while (lx->pos < lx->len) {
        char c = lx->src[lx->pos];
        if (c == '=' || c == ',' || c == ']' || c == '[' || c == '\n' || c == ' ' ||
            c == '\t' || c == '\r' || c == '#')
            break;
        lx->pos++;
    }
    if (lx->pos == start) manifest_error(lx, "expected a name");
    return arena_strndup(lx->src + start, lx->pos - start);
}

static char *quoted(MLex *lx) {
    skip_space(lx);
    if (lx->pos >= lx->len || lx->src[lx->pos] != '"')
        manifest_error(lx, "expected a quoted string");
    lx->pos++;
    Buf b;
    buf_init(&b);
    while (lx->pos < lx->len && lx->src[lx->pos] != '"') {
        if (lx->src[lx->pos] == '\\' && lx->pos + 1 < lx->len) {
            lx->pos++;
            buf_char(&b, lx->src[lx->pos]);
            lx->pos++;
            continue;
        }
        if (lx->src[lx->pos] == '\n') manifest_error(lx, "unterminated string");
        buf_char(&b, lx->src[lx->pos]);
        lx->pos++;
    }
    if (lx->pos >= lx->len) manifest_error(lx, "unterminated string");
    lx->pos++;
    buf_char(&b, 0);
    char *out = arena_strdup(b.data ? b.data : "");
    free(b.data);
    return out;
}

static void expect(MLex *lx, char c) {
    skip_space(lx);
    if (lx->pos >= lx->len || lx->src[lx->pos] != c) {
        char msg[8];
        snprintf(msg, sizeof msg, "'%c'", c);
        manifest_error(lx, "expected %s", msg);
    }
    lx->pos++;
}

typedef struct {
    char *name;
    char *entry;
    StrVec deps;
    IntVec depLines;
} Manifest;

static Manifest parse_manifest(const char *path) {
    Manifest m;
    memset(&m, 0, sizeof m);
    MLex lx;
    lx.path = path;
    lx.src = read_all(path);
    if (!lx.src) {
        fprintf(stderr, "tandem pkg: cannot read %s: %s\n", path, strerror(errno));
        exit(1);
    }
    lx.len = strlen(lx.src);
    lx.pos = 0;
    lx.line = 1;

    while (!at_end(&lx)) {
        char *key = word(&lx);
        expect(&lx, '=');
        if (strcmp(key, "name") == 0) {
            m.name = quoted(&lx);
        } else if (strcmp(key, "entry") == 0) {
            m.entry = quoted(&lx);
        } else if (strcmp(key, "deps") == 0) {
            expect(&lx, '[');
            skip_space(&lx);
            if (lx.pos < lx.len && lx.src[lx.pos] == ']') {
                lx.pos++;
                continue;
            }
            for (;;) {
                vec_push(m.deps, quoted(&lx));
                vec_push(m.depLines, lx.line);
                skip_space(&lx);
                if (lx.pos < lx.len && lx.src[lx.pos] == ',') {
                    lx.pos++;
                    continue;
                }
                break;
            }
            expect(&lx, ']');
        } else {
            manifest_error(&lx, "unknown key '%s' (name, entry, deps)", key);
        }
    }
    if (!m.name || !m.name[0]) {
        lx.line = 1;
        manifest_error(&lx, "the manifest needs a name");
    }
    if (!m.entry || !m.entry[0]) {
        lx.line = 1;
        manifest_error(&lx, "the manifest needs an entry");
    }
    return m;
}

// ---- resolution ----------------------------------------------------------

static char *canonical_dir(const char *path) {
    char *canon = realpath(path, NULL);
    if (!canon) return NULL;
    char *out = arena_strdup(canon);
    free(canon);
    return out;
}

// Joins a relative dependency path onto the directory that named it.
static char *join_path(const char *dir, const char *rel) {
    if (rel[0] == '/') return arena_strdup(rel);
    return str_fmt("%s/%s", dir, rel);
}

// A dependency is a path relative to the package that names it, or a bare
// package name: the same installed package a bare `import ... from "name"`
// resolves to. `manifest_path` is the naming package's package.tdm, used for
// the upward search and for the diagnostic.
static char *resolve_dep(const char *dir, const char *manifest_path, int line,
                         const char *dep) {
    if (dep[0] == '.' || dep[0] == '/' || strchr(dep, '/')) return join_path(dir, dep);
    char *name = arena_strdup(dep);
    size_t n = strlen(name);
    if (n > 4 && strcmp(name + n - 4, ".tdm") == 0) name[n - 4] = 0;
    Buf searched;
    buf_init(&searched);
    char *found = package_find_dir(manifest_path, name, &searched);
    if (!found) {
        fprintf(stderr,
                "%s:%d: package '%s' is not installed; searched %s; run `loki add %s` "
                "to install it\n",
                manifest_path, line, name, searched.data ? searched.data : "(nothing)",
                name);
        exit(1);
    }
    return found;
}

static bool already_loaded(const PkgVec *order, const char *dir) {
    for (int i = 0; i < order->len; i++)
        if (strcmp(order->data[i].dir, dir) == 0) return true;
    return false;
}

static char *resolve_entry(const char *dir, const char *entry) {
    char *full = join_path(dir, entry);
    char *canon = realpath(full, NULL);
    if (!canon) return NULL;
    char *out = arena_strdup(canon);
    free(canon);
    return out;
}

// Loads `dir` and everything it depends on, deepest first.
static void load(MLex *from, const char *dir, int line, PkgVec *order, StrVec *stack) {
    char *canon = canonical_dir(dir);
    if (!canon) {
        if (from)
            fprintf(stderr, "%s:%d: cannot find package '%s'\n", from->path, line, dir);
        else
            fprintf(stderr, "tandem pkg: cannot find package '%s'\n", dir);
        exit(1);
    }
    for (int i = 0; i < stack->len; i++) {
        if (strcmp(stack->data[i], canon) != 0) continue;
        // The cycle, as a chain the reader can follow.
        Buf chain;
        buf_init(&chain);
        for (int j = i; j < stack->len; j++) {
            buf_str(&chain, stack->data[j]);
            buf_str(&chain, " -> ");
        }
        buf_str(&chain, canon);
        fprintf(stderr, "%s:%d: dependency cycle: %s\n",
                from ? from->path : "tandem pkg", from ? line : 0,
                chain.data ? chain.data : "");
        exit(1);
    }
    if (already_loaded(order, canon)) return;

    char *manifest_path = str_fmt("%s/package.tdm", canon);
    if (access(manifest_path, R_OK) != 0) {
        if (from)
            fprintf(stderr, "%s:%d: package '%s' has no package.tdm\n", from->path, line,
                    dir);
        else
            fprintf(stderr, "tandem pkg: no package.tdm in %s\n", dir);
        exit(1);
    }
    Manifest m = parse_manifest(manifest_path);

    char *entry = resolve_entry(canon, m.entry);
    if (!entry) {
        fprintf(stderr, "%s: entry '%s' does not exist\n", manifest_path, m.entry);
        exit(1);
    }

    vec_push(*stack, canon);
    for (int i = 0; i < m.deps.len; i++) {
        char *child = resolve_dep(canon, manifest_path, m.depLines.data[i], m.deps.data[i]);
        MLex ctx;
        memset(&ctx, 0, sizeof ctx);
        ctx.path = manifest_path;
        load(&ctx, child, m.depLines.data[i], order, stack);
    }
    stack->len--;

    Pkg p;
    memset(&p, 0, sizeof p);
    p.name = m.name;
    p.dir = canon;
    p.entry = entry;
    p.deps = m.deps;
    p.line = line;
    vec_push(*order, p);
}

// Resolves a package directory into its load order: dependencies first, the
// named package last. Returns the number of packages, or exits with a
// diagnostic.
int pkg_load(const char *dir, PkgVec *order) {
    StrVec stack;
    memset(&stack, 0, sizeof stack);
    load(NULL, dir, 0, order, &stack);
    return order->len;
}

// ---- the driver module ---------------------------------------------------

// A generated module that imports every package in order, then the entry.
// Module initialisers run in import order, which is what makes "load order"
// mean something in a language that compiles whole programs.
char *pkg_driver(const char *dir) {
    PkgVec order;
    memset(&order, 0, sizeof order);
    pkg_load(dir, &order);

    Buf src;
    buf_init(&src);
    buf_printf(&src, "// generated by `tandem pkg` for %s\n", order.data[order.len - 1].name);
    for (int i = 0; i < order.len; i++)
        buf_printf(&src, "import \"%s\";\n", order.data[i].entry);
    buf_char(&src, 0);

    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    char *path = str_fmt("%s/tandem-pkg-%d.tdm", tmp, (int)getpid());
    FILE *f = fopen(path, "wb");
    if (!f) fatal_error("tandem pkg: cannot write %s: %s", path, strerror(errno));
    fwrite(src.data, 1, src.len, f);
    fclose(f);
    free(src.data);
    return path;
}

// ---- `tandem pkg` --------------------------------------------------------

static const char *PKG_USAGE =
    "Usage: tandem pkg <package-directory>...\n"
    "\n"
    "Reads package.tdm from each directory, checks that every dependency\n"
    "exists and that none is reached twice in a cycle, and prints the order\n"
    "the packages load in: dependencies first, then the package itself.\n"
    "\n"
    "  name  = \"geometry\"\n"
    "  entry = \"src/main.tdm\"\n"
    "  deps  = [\"./vendor/units\", \"../shared\"]\n"
    "\n"
    "`tandem run <directory>` and `tandem build <directory>` use the entry\n"
    "module of the package in that directory.\n"
    "\n"
    "Options\n"
    "  -h, --help    show this message\n";

int pkg_command(int argc, char **argv) {
    if (argc == 0) {
        fputs(PKG_USAGE, stdout);
        return 2;
    }
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            fputs(PKG_USAGE, stdout);
            return 0;
        }
    }
    for (int i = 0; i < argc; i++) {
        PkgVec order;
        memset(&order, 0, sizeof order);
        pkg_load(argv[i], &order);
        for (int j = 0; j < order.len; j++)
            printf("%s\t%s\n", order.data[j].name, order.data[j].entry);
    }
    return 0;
}
