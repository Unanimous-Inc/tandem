// Build driver: Tandem source to a native binary.
//
//   source -> tokens -> AST -> analysis -> LLVM IR -> clang -> executable
//
// The C runtime is compiled once and cached by a hash of its sources.

#include "ast.h"

static const char *const RUNTIME_SOURCES[] = {
    "core.c", "builtins.c", "coro.c", "objects.c", "crypto.c", NULL,
};
static const char *const RUNTIME_HEADERS[] = {"tandem.h", "crypto.h", NULL};

static char *g_runtime_dir = NULL;

const char *runtime_dir(void) {
    if (g_runtime_dir) return g_runtime_dir;
    const char *env = getenv("TANDEM_RUNTIME");
    if (env && access(env, R_OK) == 0) return g_runtime_dir = arena_strdup(env);
#ifdef TANDEM_RUNTIME_DIR
    if (access(TANDEM_RUNTIME_DIR, R_OK) == 0)
        return g_runtime_dir = arena_strdup(TANDEM_RUNTIME_DIR);
#endif
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n > 0) {
        exe[n] = 0;
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = 0;
            char *cand = str_fmt("%s/runtime", exe);
            if (access(cand, R_OK) == 0) return g_runtime_dir = cand;
            cand = str_fmt("%s/../runtime", exe);
            if (access(cand, R_OK) == 0) return g_runtime_dir = cand;
        }
    }
    fatal_error("cannot find the Tandem runtime sources; set TANDEM_RUNTIME");
}

static const char *cc_name(void) {
    const char *env = getenv("TANDEM_CC");
    return env && *env ? env : "clang";
}

// Run a program and wait for it. Returns its exit status.
static int run(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) fatal_error("cannot fork: %s", strerror(errno));
    if (pid == 0) {
        execvp(argv[0], argv);
        fprintf(stderr, "tandem: cannot run %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) fatal_error("cannot wait for %s: %s", argv[0], strerror(errno));
    }
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

static char *read_whole(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    if (size < 0) {
        fclose(f);
        return NULL;
    }
    char *buf = (char *)malloc((size_t)size + 1);
    size_t got = fread(buf, 1, (size_t)size, f);
    buf[got] = 0;
    fclose(f);
    if (out_len) *out_len = got;
    return buf;
}

static void hash_bytes(uint64_t *h, const void *data, size_t len) {
    const unsigned char *p = (const unsigned char *)data;
    for (size_t i = 0; i < len; i++) {
        *h ^= p[i];
        *h *= 1099511628211ULL;
    }
}

static void mkdir_p(const char *path) {
    char *copy = arena_strdup(path);
    for (char *p = copy + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(copy, 0755);
        *p = '/';
    }
    mkdir(copy, 0755);
}

static char *cache_root(void) {
    const char *xdg = getenv("XDG_CACHE_HOME");
    if (xdg && *xdg) return str_fmt("%s/tandem", xdg);
    const char *home = getenv("HOME");
    if (home && *home) return str_fmt("%s/.cache/tandem", home);
    return str_fmt("/tmp/tandem-cache-%d", (int)getuid());
}

// Compile the runtime once per source hash; returns the object paths joined
// by spaces, ready to be spliced into a clang command line.
static char *runtime_objects(void) {
    static char *joined = NULL;
    if (joined) return joined;

    const char *dir = runtime_dir();
    uint64_t h = 1469598103934665603ULL;
    const char *files[16];
    int nfiles = 0;
    for (int i = 0; RUNTIME_SOURCES[i]; i++) files[nfiles++] = RUNTIME_SOURCES[i];
    for (int i = 0; RUNTIME_HEADERS[i]; i++) files[nfiles++] = RUNTIME_HEADERS[i];
    for (int i = 0; i < nfiles; i++) {
        size_t len = 0;
        char *text = read_whole(str_fmt("%s/%s", dir, files[i]), &len);
        if (!text) fatal_error("cannot read runtime/%s", files[i]);
        hash_bytes(&h, files[i], strlen(files[i]));
        hash_bytes(&h, text, len);
        free(text);
    }
    hash_bytes(&h, "runtime-v2", 10);

    char *root = cache_root();
    mkdir_p(root);
    char *out_dir = str_fmt("%s/runtime-%016" PRIx64, root, h);
    mkdir(out_dir, 0755);

    Buf paths;
    buf_init(&paths);
    for (int i = 0; RUNTIME_SOURCES[i]; i++) {
        const char *name = RUNTIME_SOURCES[i];
        char *obj = str_fmt("%s/%.*s.o", out_dir, (int)(strlen(name) - 2), name);
        if (i) buf_char(&paths, ' ');
        buf_str(&paths, obj);
        if (access(obj, F_OK) == 0) continue;
        char *tmp = str_fmt("%s.%d", obj, (int)getpid());
        char *src = str_fmt("%s/%s", dir, name);
        char *argv[] = {(char *)cc_name(), (char *)"-O2", (char *)"-c",
                        (char *)"-fno-strict-aliasing", (char *)"-I", (char *)dir,
                        src, (char *)"-o", tmp, NULL};
        if (run(argv) != 0) {
            unlink(tmp);
            fatal_error("failed to compile runtime/%s", name);
        }
        // Rename so that concurrent builds never see a half-written object.
        if (rename(tmp, obj) != 0) {
            unlink(tmp);
            fatal_error("cannot cache runtime/%s: %s", name, strerror(errno));
        }
    }
    joined = arena_strdup(paths.data ? paths.data : "");
    free(paths.data);
    return joined;
}

static void split_paths(char *joined, char **out, int max) {
    int n = 0;
    char *p = joined;
    while (*p && n < max) {
        while (*p == ' ') p++;
        if (!*p) break;
        out[n++] = p;
        while (*p && *p != ' ') p++;
        if (*p) *p++ = 0;
    }
    out[n] = NULL;
}

void compile_to_ir(const char *path, Buf *out) {
    Program prog;
    memset(&prog, 0, sizeof prog);
    g_err_file = path;
    Module *main_module = module_load(&prog, path, NULL, 0, 0);
    prog.mainModule = main_module;
    Analyzed analyzed;
    memset(&analyzed, 0, sizeof analyzed);
    analyze(&prog, &analyzed);
    generate_ir(&analyzed, out);
}

// Starts `argv` and returns its pid, or -1.
static pid_t spawn(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) fatal_error("cannot fork: %s", strerror(errno));
    if (pid == 0) {
        execvp(argv[0], argv);
        fprintf(stderr, "tandem: cannot run %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    return pid;
}

static int reap(pid_t pid) {
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) fatal_error("cannot wait for %s", strerror(errno));
    }
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

// How many backend processes to use. One per core, but a program with a
// handful of functions is not worth splitting: a second clang start-up costs
// more than it saves.
static int backend_jobs(void) {
    const char *env = getenv("TANDEM_JOBS");
    if (env && *env) {
        long n = strtol(env, NULL, 10);
        if (n >= 1 && n <= 64) return (int)n;
    }
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 1) return 1;
    if (n > 16) n = 16;
    return (int)n;
}

static void write_file(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) fatal_error("cannot write %s: %s", path, strerror(errno));
    if (len && fwrite(data, 1, len, f) != len) {
        fclose(f);
        fatal_error("cannot write %s: %s", path, strerror(errno));
    }
    fclose(f);
}

// Build `path` into the native binary `out_path`. Returns the clang status.
int build(const char *path, const char *out_path, const char *opt, bool keep) {
    Program prog;
    memset(&prog, 0, sizeof prog);
    g_err_file = path;
    Module *main_module = module_load(&prog, path, NULL, 0, 0);
    prog.mainModule = main_module;
    Analyzed analyzed;
    memset(&analyzed, 0, sizeof analyzed);
    analyze(&prog, &analyzed);

    int max_parts = backend_jobs();
    Buf *irs = (Buf *)calloc((size_t)max_parts, sizeof(Buf));
    Buf **irs_ptr = (Buf **)malloc((size_t)max_parts * sizeof(Buf *));
    for (int i = 0; i < max_parts; i++) {
        buf_init(&irs[i]);
        irs_ptr[i] = &irs[i];
    }
    int parts = generate_ir_partitions(&analyzed, irs_ptr, max_parts);
    if (parts < 1) parts = 1;

    char *objects = arena_strdup(runtime_objects());
    char *objs[16];
    split_paths(objects, objs, 15);

    // One object per partition, compiled concurrently.
    char **obj_paths = (char **)calloc((size_t)parts, sizeof(char *));
    pid_t *pids = (pid_t *)calloc((size_t)parts, sizeof(pid_t));
    char **ir_paths = (char **)calloc((size_t)parts, sizeof(char *));
    for (int i = 0; i < parts; i++) {
        ir_paths[i] = str_fmt(parts == 1 ? "%s.ll" : "%s.%d.ll", out_path, i);
        obj_paths[i] = str_fmt(parts == 1 ? "%s.o" : "%s.%d.o", out_path, i);
        write_file(ir_paths[i], irs[i].data ? irs[i].data : "", irs[i].len);
        char *argv[] = {(char *)cc_name(), (char *)opt, (char *)"-c",
                        ir_paths[i], (char *)"-o", obj_paths[i], NULL};
        pids[i] = spawn(argv);
    }
    int status = 0;
    for (int i = 0; i < parts; i++) {
        int rc = reap(pids[i]);
        if (rc != 0 && status == 0) status = rc;
    }

    if (status == 0) {
        char *argv[64];
        int n = 0;
        argv[n++] = (char *)cc_name();
        for (int i = 0; i < parts && n < 60; i++) argv[n++] = obj_paths[i];
        for (int i = 0; objs[i] && n < 62; i++) argv[n++] = objs[i];
        argv[n++] = (char *)"-o";
        argv[n++] = (char *)out_path;
        argv[n++] = (char *)"-lm";
        argv[n] = NULL;
        status = run(argv);
    }

    for (int i = 0; i < parts; i++) {
        if (!keep) unlink(ir_paths[i]);
        unlink(obj_paths[i]);
        free(irs[i].data);
    }
    free(irs);
    free(irs_ptr);
    free(obj_paths);
    free(ir_paths);
    free(pids);
    return status;
}

// Print the assembly clang would produce for `path`.
int emit_assembly(const char *path, const char *opt, Buf *out) {
    Buf ir;
    buf_init(&ir);
    compile_to_ir(path, &ir);
    char *ir_path = str_fmt("%s/tandem-asm-%d.ll", cache_root(), (int)getpid());
    mkdir_p(cache_root());
    write_file(ir_path, ir.data ? ir.data : "", ir.len);

    int fds[2];
    if (pipe(fds) != 0) fatal_error("cannot create a pipe: %s", strerror(errno));
    pid_t pid = fork();
    if (pid < 0) fatal_error("cannot fork: %s", strerror(errno));
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        close(fds[1]);
        char *argv[] = {(char *)"llc", (char *)opt, (char *)"-o", (char *)"-", ir_path,
                        NULL};
        execvp(argv[0], argv);
        fprintf(stderr, "tandem: cannot run llc: %s\n", strerror(errno));
        _exit(127);
    }
    close(fds[1]);
    char chunk[8192];
    ssize_t got;
    while ((got = read(fds[0], chunk, sizeof chunk)) > 0) buf_add(out, chunk, (size_t)got);
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    unlink(ir_path);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

// Compile and run. The binary lives in a temporary directory that is removed
// afterwards; the program's exit status is returned.
int run_source(const char *path, const char *opt, bool keep) {
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    char *dir = str_fmt("%s/tandem-XXXXXX", tmp);
    if (!mkdtemp(dir)) fatal_error("cannot create a temporary directory: %s", strerror(errno));
    char *binary = str_fmt("%s/prog", dir);
    int status = build(path, binary, opt, keep);
    if (status == 0) {
        char *argv[] = {binary, NULL};
        status = run(argv);
    }
    // Remove the binary and anything it left next to it.
    unlink(binary);
    char *ir_path = str_fmt("%s.ll", binary);
    unlink(ir_path);
    rmdir(dir);
    return status;
}
