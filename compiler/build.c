// Build driver: Tandem source to a native binary.
//
//   source -> tokens -> AST -> analysis -> LLVM IR -> clang -> executable
//
// The C runtime is compiled once and cached by a hash of its sources.

#include "ast.h"
#include "irlower.h"
#include "opt.h"
#include "ownobj.h"
#include "link.h"
#include "version.h"
#include "x64.h"
#include "ir_verify.h"
#include "tiny.h"
#include "macho_exec.h"
#include "cabi_own.h"
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

static const char *const RUNTIME_SOURCES[] = {
    "core.c", "builtins.c", "coro.c", "pool.c", "objects.c", "crypto.c",
    "net.c", "gzip.c", "fs.c", "regex.c", "os.c", "path.c", "url.c", "process.c",
    "stream.c", "tar.c", "zip.c", "dyn.c", "lz4.c", "snappy.c", "zstd.c", "xz.c", "crush.c", "csv.c", "toml.c", "cbor.c", "msgpack.c", "yaml.c", "proto.c", "md.c", "toon.c", "jsonstream.c", "jsonwrite.c",
    "image.c", "png.c", "jpeg.c", "gif.c", "resize.c", "canvas.c", "font.c",
    "guard.c", "unicode.c", "sqlite.c", "tui.c", "ffi.c", "builder.c", "cabi.c", NULL,
};
static const char *const RUNTIME_TDM_MODULES[] = {
    "fs", "os", "process", "csv", "md", "lz4", "jsonwrite", "path", "cbor", "jsonstream", NULL};

// One slot per runtime file: the source list, object paths, IR paths, and
// the linker argv built from them all live in arrays of this length.
#define RUNTIME_MAX_FILES 96

// The alloc tier links only the part of the runtime a program without the
// standard library may use: the collector, strings, arrays, objects, classes,
// closures, exceptions and the string regex engine. The std host surfaces
// (files, sockets, crypto, formats, processes, timers) are compiled out with
// TANDEM_ALLOC_TIER and the unreferenced sections are dropped at link time.
static const char *const ALLOC_RUNTIME_SOURCES[] = {
    "core.c", "builtins.c", "coro.c", "pool.c", "objects.c", "guard.c",
    "unicode.c", "builder.c", "regex.c", NULL,
};
// `version.h` is generated from VERSION by the Makefile and carries the version
// string os.c reports, so it belongs in the content hash: a version bump has to
// recompile the runtime rather than reuse objects that answer the old one.
static const char *const RUNTIME_HEADERS[] = {"tandem.h", "layout.h", "gcmap.h", "hostmethods.h", "crypto.h",
                                              "version.h",
                                               "numfmt.h",
                                               "unicode_tables.h",
                                               "unicode_norm_tables.h",
                                               "hpack_tables.h", "img.h", "font.h", "canvas.h", NULL};

// Runtime tier requested on the command line (-1: not given). The file's own
// attribute can only make the tier stricter, never bring std back in.
static int g_tier_override = -1;
static int g_last_compile_tier = TIER_STD;
void build_set_tier(int tier) { g_tier_override = tier; }
// Code generator selection: 0 = LLVM IR + clang, 1 = own IR + x86-64.
// -1: not chosen yet (the environment decides), 0 LLVM, 1 own. --backend
// sets it through build_set_backend(); TANDEM_BACKEND is read on first use
// when no flag was given. An unknown name is refused rather than falling back
// to LLVM, so a suite run under TANDEM_BACKEND=own cannot measure clang.
static int g_backend = -1;
void build_set_backend(int backend) { g_backend = backend; }
static bool g_tiny = false;
void build_set_tiny(bool tiny) { g_tiny = tiny; }
int build_backend(void) {
    if (g_backend < 0) {
        const char *env = getenv("TANDEM_BACKEND");
        if (env && *env) {
            if (strcmp(env, "own") == 0) g_backend = 1;
            else if (strcmp(env, "llvm") == 0) g_backend = 0;
            else fatal_error("unknown TANDEM_BACKEND '%s': use llvm (default) or own", env);
        } else {
            g_backend = 0;
        }
    }
    return g_backend;
}

static int effective_tier(const Module *m) {
    int t = m && m->tierAttr >= 0 ? m->tierAttr : TIER_STD;
    if (g_tier_override >= 0 && g_tier_override < t) t = g_tier_override;
    return t;
}

static char *g_runtime_dir = NULL;

// Absolute path of the running executable, or false when it cannot be read.
// Linux exposes it through /proc; Darwin through _NSGetExecutablePath.
bool tandem_exe_path(char *buf, size_t cap) {
#ifdef __APPLE__
    uint32_t size = (uint32_t)cap;
    if (_NSGetExecutablePath(buf, &size) != 0) return false;
    buf[cap - 1] = 0;
    return true;
#else
    ssize_t n = readlink("/proc/self/exe", buf, cap - 1);
    if (n <= 0) return false;
    buf[n] = 0;
    return true;
#endif
}

const char *runtime_dir(void) {
    if (g_runtime_dir) return g_runtime_dir;
    const char *env = getenv("TANDEM_RUNTIME");
    if (env && access(env, R_OK) == 0) return g_runtime_dir = arena_strdup(env);
#ifdef TANDEM_RUNTIME_DIR
    if (access(TANDEM_RUNTIME_DIR, R_OK) == 0)
        return g_runtime_dir = arena_strdup(TANDEM_RUNTIME_DIR);
#endif
    char exe[PATH_MAX];
    if (tandem_exe_path(exe, sizeof exe)) {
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

// The directory holding the clang, lld and LLVM libraries the release ships,
// or NULL when this build has none beside it. TANDEM_TOOLCHAIN names it;
// otherwise it is looked for relative to the running compiler: its own
// directory (the install.sh tree), its parent (the release tarball's
// bin/tandem, the .deb and the AUR package), and ../lib/tandem (the AppImage).
static const char *g_toolchain_dir = NULL;
static bool g_toolchain_tried = false;

static const char *toolchain_dir(void) {
    if (g_toolchain_tried) return g_toolchain_dir;
    g_toolchain_tried = true;
    const char *env = getenv("TANDEM_TOOLCHAIN");
    if (env && *env) {
        char *clang = str_fmt("%s/bin/clang", env);
        if (access(clang, X_OK) == 0) return g_toolchain_dir = arena_strdup(env);
    }
    char exe[PATH_MAX];
    if (!tandem_exe_path(exe, sizeof exe)) return NULL;
    char *slash = strrchr(exe, '/');
    if (!slash) return NULL;
    *slash = 0;
    const char *rel[] = {"/toolchain", "/../toolchain", "/../lib/tandem/toolchain", NULL};
    for (int i = 0; rel[i]; i++) {
        char *dir = str_fmt("%s%s", exe, rel[i]);
        char *clang = str_fmt("%s/bin/clang", dir);
        if (access(clang, X_OK) == 0) return g_toolchain_dir = dir;
    }
    return NULL;
}

// Absolute path of a bundled tool, or NULL when the toolchain has no such file.
static const char *toolchain_prog(const char *name) {
    const char *dir = toolchain_dir();
    if (!dir) return NULL;
    char *path = str_fmt("%s/bin/%s", dir, name);
    return access(path, X_OK) == 0 ? path : NULL;
}

// clang, lld and llvm-link load the LLVM libraries that travel beside them, so
// a child running from the toolchain directory gets that lib directory on its
// loader path. Anything else keeps the environment it was given.
static void toolchain_child_env(const char *prog) {
    const char *dir = toolchain_dir();
    if (!dir || strncmp(prog, dir, strlen(dir)) != 0) return;
    char *lib = str_fmt("%s/lib", dir);
    const char *old = getenv("LD_LIBRARY_PATH");
    char *val = old && *old ? str_fmt("%s:%s", lib, old) : lib;
    setenv("LD_LIBRARY_PATH", val, 1);
}

static const char *cc_name(void) {
    const char *env = getenv("TANDEM_CC");
    if (env && *env) return env;
    const char *clang = toolchain_prog("clang");
    return clang ? clang : "clang";
}

static void write_file(const char *path, const char *data, size_t len);
static void compile_runtime_tdm_module(const char *name, const char *src, const char *obj,
                                       char *const extra[], int nextra);

// Run a program and wait for it. Returns its exit status.
static int run(char *const argv[]);

// Run a program and wait for it, discarding its output.
static int run_quiet(char *const argv[]);

// The probes this compiler runs against the machine are four small clang
// invocations -- one link per candidate linker, one compile per optional
// system library -- and they share one launcher so they run at once. One
// after another they are most of the cost of compiling a small program.
static int have_sqlite_flag = -1, have_zstd_flag = -1, have_lzma_flag = -1;
static const char *ld_flag_probe = NULL;

static void probe_environment(void);

// The linker clang is told to drive for the final link. LLD links the same
// objects in a fraction of the time GNU ld takes, and its output is
// deterministic, so it is used whenever it is installed. clang maps
// -fuse-ld=lld to ld64.lld on a Darwin host and to ld.lld on ELF, so the one
// flag covers both without the driver knowing which platform it is on. The
// link is tried for real because clang can report a linker with --version
// and still fail against this host's SDK (a stale ld64.lld on macOS does).
//
// TANDEM_LD overrides the choice: "lld", "bfd", "gold" (or any name clang
// knows), a path to a linker executable, or "native" for whatever clang picks
// by itself. Returns NULL when no flag is to be passed.
static const char *ld_flag(void) {
    static const char *flag = NULL;
    static bool tried = false;
    if (tried) return flag;
    tried = true;

    const char *env = getenv("TANDEM_LD");
    if (env && *env) {
        if (!strcmp(env, "native") || !strcmp(env, "system")) return flag = NULL;
        if (env[0] == '/') return flag = str_fmt("--ld-path=%s", env);
        return flag = str_fmt("-fuse-ld=%s", env);
    }
    probe_environment();
    if (toolchain_prog("ld.lld")) {
        if (!ld_flag_probe)
            fatal_error("the bundled linker %s did not link a test program", toolchain_prog("ld.lld"));
        return flag = ld_flag_probe;
    }
    return flag = ld_flag_probe;
}

// Run a program and wait for it, discarding its output. Used for the probes
// below, whose chatter would otherwise land on the terminal.
static int run_quiet(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, 1);
            dup2(devnull, 2);
            close(devnull);
        }
        toolchain_child_env(argv[0]);
        execvp(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

// llvm-link joins the runtime's IR to the program's. It ships with LLVM but
// is not always on the path next to clang, so look beside it too. Returns
// NULL when it cannot be found, and the build then links the runtime's
// objects as before.
static const char *linker_name(void) {
    static char *found = NULL;
    static bool tried = false;
    if (tried) return found;
    tried = true;

    const char *env = getenv("TANDEM_LINKER");
    if (env && *env) {
        char *argv[] = {(char *)env, (char *)"--version", NULL};
        if (run_quiet(argv) == 0) return found = arena_strdup(env);
    }
    // The release's own llvm-link matches the clang that compiles the runtime
    // to IR, so it is preferred over anything on the path.
    const char *bundled = toolchain_prog("llvm-link");
    if (bundled) return found = arena_strdup(bundled);
    const char *candidates[] = {"llvm-link", "llvm-link-21", "llvm-link-20",
                                 "llvm-link-19", "llvm-link-18", "llvm-link-17",
                                 NULL};
    for (int i = 0; candidates[i]; i++) {
        char *argv[] = {(char *)candidates[i], (char *)"--version", NULL};
        if (run_quiet(argv) == 0) return found = arena_strdup(candidates[i]);
    }
    // Next to the compiler: /usr/lib/llvm/21/bin/llvm-link and friends.
    char exe[PATH_MAX];
    if (tandem_exe_path(exe, sizeof exe)) {
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = 0;
            slash = strrchr(exe, '/');
            if (slash) {
                *slash = 0;
                const char *rel[] = {"/bin/llvm-link", "/bin/llvm-link-21",
                                     "/bin/llvm-link-20", "/bin/llvm-link-19",
                                     "/bin/llvm-link-18", NULL};
                for (int i = 0; rel[i]; i++) {
                    char *cand = str_fmt("%s%s", exe, rel[i]);
                    char *argv[] = {cand, (char *)"--version", NULL};
                    if (run_quiet(argv) == 0) return found = cand;
                }
            }
        }
    }
    return NULL;
}

// Run a program and wait for it. Returns its exit status.
static int run(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) fatal_error("cannot fork: %s", strerror(errno));
    if (pid == 0) {
        toolchain_child_env(argv[0]);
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

// Whether this machine can build against the optional system libraries, and
// whether clang can drive lld, each probed by compiling a tiny program and
// the answer kept for the life of the compiler process.
static void probe_environment(void) {
    if (have_sqlite_flag >= 0) return;
    static const char *const probe_src[] = {
        "#include <sqlite3.h>\n"
        "int main(void) { return sqlite3_libversion_number() > 0 ? 0 : 1; }\n",
        "#include <zstd.h>\n"
        "int main(void) { return ZSTD_versionNumber() > 0 ? 0 : 1; }\n",
        "#include <lzma.h>\n"
        "int main(void) { return lzma_version_number() > 0 ? 0 : 1; }\n",
        "int main(void) { return 0; }\n"};
    // The fourth probe is the linker: the same tiny program linked through
    // lld, with no library named -- the bundled ld.lld when the release
    // carries one, at the path it will be named at.
    const char *bundled = toolchain_prog("ld.lld");
    const char *ld_arg = bundled ? str_fmt("--ld-path=%s", bundled) : "-fuse-ld=lld";
    const char *probe_args[4] = {"-lsqlite3", "-lzstd", "-llzma", ld_arg};
    int *flag[3] = {&have_sqlite_flag, &have_zstd_flag, &have_lzma_flag};
    char *root = cache_root();
    mkdir_p(root);
    pid_t pids[4] = {-1, -1, -1, -1};
    char *srcs[4] = {NULL, NULL, NULL, NULL};
    char *bins[4] = {NULL, NULL, NULL, NULL};
    for (int i = 0; i < 4; i++) {
        // Unique per process: the test runner compiles several cases at once,
        // and a shared probe path lets one process unlink the binary another
        // is running, which reads as "the library is missing".
        srcs[i] = str_fmt("%s/probe-%d-%d.c", root, i, (int)getpid());
        bins[i] = str_fmt("%s/probe-%d-%d", root, i, (int)getpid());
        FILE *f = fopen(srcs[i], "wb");
        if (!f) continue;
        fwrite(probe_src[i], 1, strlen(probe_src[i]), f);
        fclose(f);
        pid_t pid = fork();
        if (pid == 0) {
            FILE *devnull = fopen("/dev/null", "w");
            if (devnull) {
                dup2(fileno(devnull), 1);
                dup2(fileno(devnull), 2);
                fclose(devnull);
            }
            char *argv[] = {(char *)cc_name(), srcs[i], (char *)probe_args[i], "-o",
                            bins[i], NULL};
            toolchain_child_env(argv[0]);
            execvp(argv[0], argv);
            _exit(127);
        }
        pids[i] = pid;
    }
    for (int i = 0; i < 4; i++) {
        bool ok = false;
        if (pids[i] >= 0) {
            int status = 0;
            while (waitpid(pids[i], &status, 0) < 0)
                if (errno != EINTR) break;
            ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
        }
        if (i < 3) *flag[i] = ok;
        else if (ok) ld_flag_probe = probe_args[3];
        unlink(srcs[i]);
        unlink(bins[i]);
    }
}

// The own backend never compiles a probe: it looks for the development header
// and the library file instead, so a Tandem program compile starts no C
// compiler at all.
static bool path_readable(const char *path) { return access(path, R_OK) == 0; }

static bool header_present(const char *header) {
    static const char *const dirs[] = {
        "/usr/include", "/usr/local/include", "/usr/include/x86_64-linux-gnu",
        "/usr/local/include/x86_64-linux-gnu", NULL};
    for (int i = 0; dirs[i]; i++)
        if (path_readable(str_fmt("%s/%s", dirs[i], header))) return true;
    return false;
}

static bool library_present(const char *name) {
    static const char *const dirs[] = {
        "/usr/lib/x86_64-linux-gnu", "/usr/lib64", "/usr/lib", "/lib/x86_64-linux-gnu",
        "/lib64", NULL};
    static const char *const suffixes[] = {".so", ".a", ".so.0", NULL};
    for (int i = 0; dirs[i]; i++)
        for (int j = 0; suffixes[j]; j++)
            if (path_readable(str_fmt("%s/lib%s%s", dirs[i], name, suffixes[j]))) return true;
    return false;
}

static bool have_sqlite(void) {
    if (build_backend() == 1)
        return header_present("sqlite3.h") && library_present("sqlite3");
    probe_environment();
    return have_sqlite_flag == 1;
}

static bool have_zstd(void) {
    if (build_backend() == 1) return header_present("zstd.h") && library_present("zstd");
    probe_environment();
    return have_zstd_flag == 1;
}

static bool have_lzma(void) {
    if (build_backend() == 1) return header_present("lzma.h") && library_present("lzma");
    probe_environment();
    return have_lzma_flag == 1;
}

// ---- prebuilt runtime objects --------------------------------------------
//
// The release archive ships the runtime's prebuilt objects beside its sources
// in runtime/prebuilt/<key>/, so a machine without a C compiler builds
// programs from those objects instead of compiling the runtime on first use.
// The key covers the runtime's source and header contents and the target
// architecture; it does not cover the program's optimisation level, because
// the archive builds its objects once at -O2. Three sources depend on an
// optional system library, so each of those has two objects beside the rest
// and the compiler picks the one matching what this machine can link.
static const char *const PREBUILT_OPTIONAL_SOURCES[] = {"sqlite.c", "zstd.c", "xz.c", NULL};
static const char *const PREBUILT_OPTIONAL_MACROS[] = {"TANDEM_NO_SQLITE", "TANDEM_NO_ZSTD",
                                                       "TANDEM_NO_LZMA"};
static const char *const PREBUILT_OPTIONAL_HEADERS[] = {"sqlite3.h", "zstd.h", "lzma.h"};
static const char *const PREBUILT_OPTIONAL_LIBS[] = {"sqlite3", "zstd", "lzma"};

static int prebuilt_optional_index(const char *name) {
    for (int i = 0; PREBUILT_OPTIONAL_SOURCES[i]; i++)
        if (strcmp(name, PREBUILT_OPTIONAL_SOURCES[i]) == 0) return i;
    return -1;
}

static bool prebuilt_optional_present(int i) {
    return header_present(PREBUILT_OPTIONAL_HEADERS[i]) &&
           library_present(PREBUILT_OPTIONAL_LIBS[i]);
}

static const char *prebuilt_arch(void) {
    const char *env = getenv("TANDEM_PREBUILT_ARCH");
    if (env && *env) return env;
#if defined(__aarch64__) || defined(__arm64__)
    return "arm64";
#elif defined(__x86_64__)
    return "x86_64";
#else
    return "host";
#endif
}

// The name of one object inside the prebuilt directory, or NULL when the
// object does not exist.
static char *prebuilt_object_path(const char *key_dir, const char *name) {
    int oi = prebuilt_optional_index(name);
    int stem = (int)(strlen(name) - 2);
    if (oi >= 0)
        return str_fmt("%s/%.*s.%s.o", key_dir, stem, name,
                       prebuilt_optional_present(oi) ? "with" : "without");
    return str_fmt("%s/%.*s.o", key_dir, stem, name);
}

static uint64_t prebuilt_key(bool alloc, bool debug) {
    const char *dir = runtime_dir();
    const char *const *sources = alloc ? ALLOC_RUNTIME_SOURCES : RUNTIME_SOURCES;
    uint64_t h = 1469598103934665603ULL;
    const char *files[RUNTIME_MAX_FILES];
    int nfiles = 0;
    for (int i = 0; sources[i]; i++) files[nfiles++] = sources[i];
    for (int i = 0; RUNTIME_HEADERS[i]; i++) files[nfiles++] = RUNTIME_HEADERS[i];
    for (int i = 0; i < nfiles; i++) {
        size_t len = 0;
        char *text = read_whole(str_fmt("%s/%s", dir, files[i]), &len);
        if (!text) fatal_error("cannot read runtime/%s", files[i]);
        hash_bytes(&h, files[i], strlen(files[i]));
        hash_bytes(&h, text, len);
        free(text);
    }
    if (!alloc) {
        for (int i = 0; RUNTIME_TDM_MODULES[i]; i++) {
            const char *name = RUNTIME_TDM_MODULES[i];
            size_t len = 0;
            char *text = read_whole(str_fmt("%s/tdm/%s.tdm", dir, name), &len);
            if (!text) fatal_error("cannot read runtime/tdm/%s.tdm", name);
            hash_bytes(&h, name, strlen(name));
            hash_bytes(&h, text, len);
            free(text);
        }
    }
    const char *tag = alloc ? "alloc-runtime-prebuilt-v1" : "runtime-prebuilt-v1";
    hash_bytes(&h, tag, strlen(tag));
    const char *arch = prebuilt_arch();
    hash_bytes(&h, arch, strlen(arch));
    if (debug) hash_bytes(&h, "-g", 2);
    return h;
}

// The object path list when the runtime's prebuilt set is complete for this
// configuration, else NULL.
static char *prebuilt_runtime_objects(bool alloc, bool debug) {
    const char *dir = runtime_dir();
    uint64_t key = prebuilt_key(alloc, debug);
    char *key_dir = str_fmt("%s/prebuilt/%016" PRIx64, dir, key);
    const char *const *sources = alloc ? ALLOC_RUNTIME_SOURCES : RUNTIME_SOURCES;
    Buf paths;
    buf_init(&paths);
    for (int i = 0; sources[i]; i++) {
        char *obj = prebuilt_object_path(key_dir, sources[i]);
        if (access(obj, R_OK) != 0) {
            free(paths.data);
            return NULL;
        }
        if (i) buf_char(&paths, ' ');
        buf_str(&paths, obj);
    }
    char *joined = arena_strdup(paths.data ? paths.data : "");
    free(paths.data);
    return joined;
}

// Compile the runtime once per source hash; returns the object paths joined
// by spaces, ready to be spliced into a clang command line.
//
// The runtime is also compiled to LLVM IR and cached alongside the objects.
// The IR lets the backend link it into the generated program as one module,
// so clang can inline the runtime's hot paths into the user's code instead of
// calling into a separate object. That is worth a lot for the coroutine
// resume path, which is a call and a stack switch per iteration.
// The level the runtime's fallback objects are compiled at. It is the level
// the program itself is asked for, and it is part of the cache key: without it
// a build at one level finds the objects an earlier build at another level
// left behind and silently uses them.
static const char *runtime_level = "-O2";

void build_set_level(const char *opt) {
    if (opt && *opt) runtime_level = opt;
}

static char *runtime_objects(bool debug) {
    static char *joined[2] = {NULL, NULL};
    // A -g build on Darwin takes its runtime debug info from the objects
    // themselves, because the merged IR cannot carry it there.
    bool want_debug = false;
#ifdef __APPLE__
    want_debug = debug;
#endif
    if (build_backend() == 1) want_debug = debug;
    int slot = want_debug ? 1 : 0;
    if (joined[slot]) return joined[slot];
    // Prebuilt objects stand in for the C compiler on the own backend, which
    // does not compile C. The LLVM backend compiles the runtime itself so its
    // IR is merged and its debug info survives.
    char *pre = build_backend() == 1 ? prebuilt_runtime_objects(false, want_debug) : NULL;
    if (pre) { joined[slot] = pre; return joined[slot]; }

    const char *dir = runtime_dir();
    uint64_t h = 1469598103934665603ULL;
    const char *files[RUNTIME_MAX_FILES];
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
    hash_bytes(&h, "runtime-v4", 10);
    if (want_debug) hash_bytes(&h, "-g", 2);
    hash_bytes(&h, runtime_level, strlen(runtime_level));
    const char *sqlite_key = have_sqlite() ? "sqlite=1" : "sqlite=0";
    hash_bytes(&h, sqlite_key, strlen(sqlite_key));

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
        char *argv[16];
        int n = 0;
        argv[n++] = (char *)cc_name();
        argv[n++] = (char *)runtime_level;
        if (want_debug) argv[n++] = (char *)"-g";
        argv[n++] = (char *)"-c";
        argv[n++] = (char *)"-fno-strict-aliasing";
        // The collector walks the rbp chain to read the stack maps, so every
        // runtime frame must keep a frame pointer.
        argv[n++] = (char *)"-fno-omit-frame-pointer";
        argv[n++] = (char *)"-pthread";
        if (!have_sqlite()) argv[n++] = (char *)"-DTANDEM_NO_SQLITE";
        if (!have_zstd()) argv[n++] = (char *)"-DTANDEM_NO_ZSTD";
        if (!have_lzma()) argv[n++] = (char *)"-DTANDEM_NO_LZMA";
        argv[n++] = (char *)"-I";
        argv[n++] = (char *)dir;
        argv[n++] = src;
        argv[n++] = (char *)"-o";
        argv[n++] = tmp;
        argv[n] = NULL;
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
    joined[slot] = arena_strdup(paths.data ? paths.data : "");
    free(paths.data);
    return joined[slot];
}

// The full runtime compiled as hidden PIC objects for an own-backend C-ABI
// shared object. The ordinary runtime objects are not position independent and
// keep their symbols visible, which is wrong for a module embedded in another
// process.
static char *runtime_objects_pic(void) {
    const char *dir = runtime_dir();
    uint64_t h = 1469598103934665603ULL;
    const char *files[RUNTIME_MAX_FILES];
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
    hash_bytes(&h, "runtime-pic-hidden-v1", 20);
    hash_bytes(&h, runtime_level, strlen(runtime_level));
    const char *sqlite_key = have_sqlite() ? "sqlite=1" : "sqlite=0";
    hash_bytes(&h, sqlite_key, strlen(sqlite_key));

    char *root = cache_root();
    mkdir_p(root);
    char *out_dir = str_fmt("%s/runtime-pic-%016" PRIx64, root, h);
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
        char *argv[24];
        int n = 0;
        argv[n++] = (char *)cc_name();
        argv[n++] = (char *)runtime_level;
        argv[n++] = (char *)"-c";
        argv[n++] = (char *)"-fPIC";
        argv[n++] = (char *)"-fvisibility=hidden";
        argv[n++] = (char *)"-fno-strict-aliasing";
        argv[n++] = (char *)"-fno-omit-frame-pointer";
        argv[n++] = (char *)"-pthread";
        if (!have_sqlite()) argv[n++] = (char *)"-DTANDEM_NO_SQLITE";
        if (!have_zstd()) argv[n++] = (char *)"-DTANDEM_NO_ZSTD";
        if (!have_lzma()) argv[n++] = (char *)"-DTANDEM_NO_LZMA";
        argv[n++] = (char *)"-I";
        argv[n++] = (char *)dir;
        argv[n++] = src;
        argv[n++] = (char *)"-o";
        argv[n++] = tmp;
        argv[n] = NULL;
        if (run(argv) != 0) {
            unlink(tmp);
            fatal_error("failed to compile PIC runtime/%s", name);
        }
        if (rename(tmp, obj) != 0) {
            unlink(tmp);
            fatal_error("cannot cache PIC runtime/%s: %s", name, strerror(errno));
        }
    }
    char *joined = arena_strdup(paths.data ? paths.data : "");
    free(paths.data);
    return joined;
}

static char *alloc_runtime_objects(bool debug) {
    static char *joined[2] = {NULL, NULL};
    bool want_debug = false;
#ifdef __APPLE__
    want_debug = debug;
#endif
    int slot = want_debug ? 1 : 0;
    if (joined[slot]) return joined[slot];
    char *pre = build_backend() == 1 ? prebuilt_runtime_objects(true, want_debug) : NULL;
    if (pre) { joined[slot] = pre; return joined[slot]; }

    const char *dir = runtime_dir();
    uint64_t h = 1469598103934665603ULL;
    const char *files[RUNTIME_MAX_FILES];
    int nfiles = 0;
    for (int i = 0; ALLOC_RUNTIME_SOURCES[i]; i++) files[nfiles++] = ALLOC_RUNTIME_SOURCES[i];
    for (int i = 0; RUNTIME_HEADERS[i]; i++) files[nfiles++] = RUNTIME_HEADERS[i];
    for (int i = 0; i < nfiles; i++) {
        size_t len = 0;
        char *text = read_whole(str_fmt("%s/%s", dir, files[i]), &len);
        if (!text) fatal_error("cannot read runtime/%s", files[i]);
        hash_bytes(&h, files[i], strlen(files[i]));
        hash_bytes(&h, text, len);
        free(text);
    }
    hash_bytes(&h, "alloc-runtime-v2", 16);
    if (want_debug) hash_bytes(&h, "-g", 2);
    hash_bytes(&h, runtime_level, strlen(runtime_level));

    char *root = cache_root();
    mkdir_p(root);
    char *out_dir = str_fmt("%s/runtime-alloc-%016" PRIx64, root, h);
    mkdir(out_dir, 0755);

    Buf paths;
    buf_init(&paths);
    for (int i = 0; ALLOC_RUNTIME_SOURCES[i]; i++) {
        const char *name = ALLOC_RUNTIME_SOURCES[i];
        char *obj = str_fmt("%s/%.*s.o", out_dir, (int)(strlen(name) - 2), name);
        if (i) buf_char(&paths, ' ');
        buf_str(&paths, obj);
        if (access(obj, F_OK) == 0) continue;
        char *tmp = str_fmt("%s.%d", obj, (int)getpid());
        char *src = str_fmt("%s/%s", dir, name);
        char *argv[20];
        int n = 0;
        argv[n++] = (char *)cc_name();
        argv[n++] = (char *)runtime_level;
        if (want_debug) argv[n++] = (char *)"-g";
        argv[n++] = (char *)"-c";
        argv[n++] = (char *)"-fno-strict-aliasing";
        argv[n++] = (char *)"-fno-omit-frame-pointer";
        argv[n++] = (char *)"-ffunction-sections";
        argv[n++] = (char *)"-fdata-sections";
        argv[n++] = (char *)"-DTANDEM_ALLOC_TIER";
        argv[n++] = (char *)"-pthread";
        argv[n++] = (char *)"-I";
        argv[n++] = (char *)dir;
        argv[n++] = src;
        argv[n++] = (char *)"-o";
        argv[n++] = tmp;
        argv[n] = NULL;
        if (run(argv) != 0) {
            unlink(tmp);
            fatal_error("failed to compile alloc runtime/%s", name);
        }
        if (rename(tmp, obj) != 0) {
            unlink(tmp);
            fatal_error("cannot cache alloc runtime/%s: %s", name, strerror(errno));
        }
    }
    joined[slot] = arena_strdup(paths.data ? paths.data : "");
    free(paths.data);
    return joined[slot];
}

// The runtime in LLVM IR, one file per source, cached next to the objects.
// Returns NULL when the runtime cannot be compiled to IR, in which case the
// build falls back to linking the objects.
static const char *runtime_ir_variant(bool debug, bool hidden) {
    static char *joined[2] = {NULL, NULL};
    static bool tried[2] = {false, false};
    int slot = hidden ? 1 : 0;
    if (tried[slot]) return joined[slot];
    tried[slot] = true;
    const char *dir = runtime_dir();
    uint64_t h = 1469598103934665603ULL;
    const char *files[RUNTIME_MAX_FILES];
    int nfiles = 0;
    for (int i = 0; RUNTIME_SOURCES[i]; i++) files[nfiles++] = RUNTIME_SOURCES[i];
    for (int i = 0; RUNTIME_HEADERS[i]; i++) files[nfiles++] = RUNTIME_HEADERS[i];
    for (int i = 0; i < nfiles; i++) {
        size_t len = 0;
        char *text = read_whole(str_fmt("%s/%s", dir, files[i]), &len);
        if (!text) return NULL;
        hash_bytes(&h, files[i], strlen(files[i]));
        hash_bytes(&h, text, len);
        free(text);
    }
    // A -g build needs IR that still has the runtime's source locations, so
    // the flag is part of the cache key and each variant is built once.
    const char *tag = hidden ? (debug ? "runtime-v5-g-hidden" : "runtime-v5-hidden")
                             : (debug ? "runtime-v4-g" : "runtime-v4");
    hash_bytes(&h, tag, strlen(tag) + 1);
    const char *sqlite_key = have_sqlite() ? "sqlite=1" : "sqlite=0";
    hash_bytes(&h, sqlite_key, strlen(sqlite_key));

    char *root = cache_root();
    mkdir_p(root);
    char *out_dir = str_fmt("%s/runtime-%016" PRIx64, root, h);
    mkdir(out_dir, 0755);

    Buf paths;
    buf_init(&paths);
    for (int i = 0; RUNTIME_SOURCES[i]; i++) {
        const char *name = RUNTIME_SOURCES[i];
        char *ir = str_fmt("%s/%.*s.ll", out_dir, (int)(strlen(name) - 2), name);
        if (i) buf_char(&paths, ' ');
        buf_str(&paths, ir);
        if (access(ir, F_OK) == 0) continue;
        char *tmp = str_fmt("%s.%d", ir, (int)getpid());
        char *src = str_fmt("%s/%s", dir, name);
        // -O1 keeps the IR small enough to link quickly; the backend runs
        // its own optimisation over the merged module anyway. -g belongs
        // here and not only at the object compile: the runtime's source
        // locations have to survive into the IR that is merged into the
        // program, and a merged module cannot regain what was dropped.
        char *argv[24];
        int n = 0;
        argv[n++] = (char *)cc_name();
        argv[n++] = (char *)"-O1";
        argv[n++] = (char *)"-S";
        argv[n++] = (char *)"-emit-llvm";
        if (debug) argv[n++] = (char *)"-g";
        if (hidden) {
            argv[n++] = (char *)"-fvisibility=hidden";
            // The hidden runtime is linked into a C-ABI shared object, so its
            // thread-local state has to use a model a -shared link accepts.
            argv[n++] = (char *)"-fPIC";
        }
        argv[n++] = (char *)"-fno-strict-aliasing";
        if (!have_sqlite()) argv[n++] = (char *)"-DTANDEM_NO_SQLITE";
        if (!have_zstd()) argv[n++] = (char *)"-DTANDEM_NO_ZSTD";
        if (!have_lzma()) argv[n++] = (char *)"-DTANDEM_NO_LZMA";
        argv[n++] = (char *)"-pthread";
        argv[n++] = (char *)"-I";
        argv[n++] = (char *)dir;
        argv[n++] = (char *)src;
        argv[n++] = (char *)"-o";
        argv[n++] = tmp;
        argv[n] = NULL;
        if (run(argv) != 0) {
            unlink(tmp);
            free(paths.data);
            return NULL;
        }
        if (rename(tmp, ir) != 0) {
            unlink(tmp);
            free(paths.data);
            return NULL;
        }
    }
    joined[slot] = arena_strdup(paths.data ? paths.data : "");
    free(paths.data);
    return joined[slot];
}

static const char *runtime_ir(bool debug) { return runtime_ir_variant(debug, false); }

// One object of the prebuilt set. `variant` is "with" or "without" for the
// three optional-library sources, NULL otherwise.
static int prebuilt_compile(const char *key_dir, const char *name, const char *variant,
                            const char *macro, bool alloc, char *const extra[], int nextra) {
    const char *dir = runtime_dir();
    int stem = (int)(strlen(name) - 2);
    char *obj = variant ? str_fmt("%s/%.*s.%s.o", key_dir, stem, name, variant)
                        : str_fmt("%s/%.*s.o", key_dir, stem, name);
    char *argv[64];
    int n = 0;
    argv[n++] = (char *)cc_name();
    argv[n++] = (char *)"-O2";
    argv[n++] = (char *)"-c";
    argv[n++] = (char *)"-fno-strict-aliasing";
    argv[n++] = (char *)"-fno-omit-frame-pointer";
    if (alloc) {
        argv[n++] = (char *)"-ffunction-sections";
        argv[n++] = (char *)"-fdata-sections";
        argv[n++] = (char *)"-DTANDEM_ALLOC_TIER";
    }
    if (macro) argv[n++] = str_fmt("-D%s", macro);
    argv[n++] = (char *)"-pthread";
    argv[n++] = (char *)"-I";
    argv[n++] = (char *)dir;
    argv[n++] = str_fmt("%s/%s", dir, name);
    argv[n++] = (char *)"-o";
    argv[n++] = obj;
    for (int i = 0; i < nextra && n < 62; i++) argv[n++] = extra[i];
    argv[n] = NULL;
    return run(argv);
}

// `tandem runtime-prebuilt <dir> [--no-tdm] [cc flags...]`: write the runtime's
// prebuilt object set under `<dir>`, for this platform. The release workflow
// runs it before packaging so the archive carries the objects and a machine
// without a C compiler never compiles the runtime. Extra arguments go to every
// cc call (on macOS, `-arch arm64` for the cross-compiled slice). `--no-tdm`
// leaves the Tandem runtime module objects out, for a tree whose build lets the
// own backend compile them on demand instead of a C compiler compiling their
// IR.
int runtime_prebuilt_command(int argc, char **argv) {
    if (argc < 1 || !argv[0] || !*argv[0]) {
        fprintf(stderr, "usage: tandem runtime-prebuilt <dir> [--no-tdm] [cc flags...]\n");
        return 2;
    }
    const char *out = argv[0];
    char *extra_buf[64];
    char **extra = extra_buf;
    int nextra = 0;
    bool with_tdm = true;
    for (int i = 1; i < argc && nextra < 63; i++) {
        if (strcmp(argv[i], "--no-tdm") == 0) {
            with_tdm = false;
            continue;
        }
        extra[nextra++] = argv[i];
    }
    uint64_t std_key = prebuilt_key(false, false);
    char *std_dir = str_fmt("%s/%016" PRIx64, out, std_key);
    mkdir_p(std_dir);
    for (int i = 0; RUNTIME_SOURCES[i]; i++) {
        const char *name = RUNTIME_SOURCES[i];
        int oi = prebuilt_optional_index(name);
        int rc;
        if (oi >= 0)
            rc = prebuilt_compile(std_dir, name, "with", NULL, false, extra, nextra) != 0 ||
                 prebuilt_compile(std_dir, name, "without", PREBUILT_OPTIONAL_MACROS[oi], false,
                                  extra, nextra) != 0;
        else
            rc = prebuilt_compile(std_dir, name, NULL, NULL, false, extra, nextra) != 0;
        if (rc) {
            fprintf(stderr, "tandem: runtime-prebuilt: failed to compile runtime/%s\n", name);
            return 1;
        }
    }
    for (int i = 0; with_tdm && RUNTIME_TDM_MODULES[i]; i++) {
        const char *name = RUNTIME_TDM_MODULES[i];
        compile_runtime_tdm_module(name, str_fmt("%s/tdm/%s.tdm", runtime_dir(), name),
                                   str_fmt("%s/tdm_%s.o", std_dir, name), extra, nextra);
    }
    uint64_t alloc_key = prebuilt_key(true, false);
    char *alloc_dir = str_fmt("%s/%016" PRIx64, out, alloc_key);
    mkdir_p(alloc_dir);
    for (int i = 0; ALLOC_RUNTIME_SOURCES[i]; i++) {
        if (prebuilt_compile(alloc_dir, ALLOC_RUNTIME_SOURCES[i], NULL, NULL, true, extra,
                             nextra) != 0) {
            fprintf(stderr, "tandem: runtime-prebuilt: failed to compile runtime/%s\n",
                    ALLOC_RUNTIME_SOURCES[i]);
            return 1;
        }
    }
    printf("%s\n", out);
    return 0;
}

// ---- Tandem runtime port modules -----------------------------------------
//
// runtime/tdm/<name>.tdm is a Tandem source port of the C file with the same
// name. Where the port covers the C file's functions, the program's link uses
// the module object instead: the C twin keeps the host-method wrapper and
// calls the exported Tandem function. Modules are compiled into local-symbol
// objects (see generate_runtime_module_ir) and cached by their source.

static void compile_runtime_tdm_module(const char *name, const char *src, const char *obj,
                                       char *const extra[], int nextra) {
    Program prog;
    memset(&prog, 0, sizeof prog);
    g_err_file = src;
    Module *main_module = module_load(&prog, src, NULL, 0, 0);
    prog.mainModule = main_module;
    if (g_parse_errors > 0) fatal_error("cannot parse runtime/tdm/%s.tdm", name);
    validate_module_tiers(&prog, effective_tier(main_module));
    Analyzed analyzed;
    memset(&analyzed, 0, sizeof analyzed);
    analyze(&prog, &analyzed);
    DynSurface *surface = dyn_surface(&analyzed);
    Buf ir;
    buf_init(&ir);
    if (build_backend() == 1) {
        IrModule *mod = x64_lower_runtime_module(&analyzed, surface, name);
        if (!mod) fatal_error("the own backend could not lower runtime/tdm/%s.tdm", name);
        IrVerifyError verr;
        if (!ir_verify(mod, &verr)) {
            ir_verify_report(stderr, &verr);
            ir_module_free(mod);
            fatal_error("the own backend could not lower runtime/tdm/%s.tdm", name);
        }
        Buf asm_text;
        buf_init(&asm_text);
        bool ok = x64_emit_module_mode(mod, &asm_text, true);
        ir_module_free(mod);
        if (!ok) {
            free(asm_text.data);
            fatal_error("the own backend could not lower runtime/tdm/%s.tdm", name);
        }
        char aerr[256] = "";
        char *own_tmp = str_fmt("%s.%d", obj, (int)getpid());
        if (!own_assemble_object(asm_text.data ? asm_text.data : "", own_tmp, aerr, sizeof aerr)) {
            fprintf(stderr, "tandem: own assembler: %s\n", aerr);
            unlink(own_tmp);
            free(asm_text.data);
            fatal_error("failed to compile runtime/tdm/%s.tdm", name);
        }
        free(asm_text.data);
        // Rename so that concurrent builds never see a half-written object.
        if (rename(own_tmp, obj) != 0) {
            unlink(own_tmp);
            fatal_error("cannot cache runtime/tdm/%s.tdm: %s", name, strerror(errno));
        }
        return;
    }
    generate_runtime_module_ir(&analyzed, surface, name, &ir);
    char *ir_path = str_fmt("%s.%d.ll", obj, (int)getpid());
    write_file(ir_path, ir.data ? ir.data : "", ir.len);
    free(ir.data);
    char *tmp = str_fmt("%s.%d", obj, (int)getpid());
    char *argv[16];
    int n = 0;
    argv[n++] = (char *)cc_name();
    argv[n++] = (char *)runtime_level;
    argv[n++] = (char *)"-c";
    argv[n++] = ir_path;
    argv[n++] = (char *)"-o";
    argv[n++] = tmp;
    for (int i = 0; i < nextra && n < 14; i++) argv[n++] = extra[i];
    argv[n] = NULL;
    if (run(argv) != 0) {
        unlink(ir_path);
        unlink(tmp);
        fatal_error("failed to compile runtime/tdm/%s.tdm", name);
    }
    unlink(ir_path);
    // Rename so that concurrent builds never see a half-written object.
    if (rename(tmp, obj) != 0) {
        unlink(tmp);
        fatal_error("cannot cache runtime/tdm/%s.tdm: %s", name, strerror(errno));
    }
}

// The object paths of the Tandem runtime port modules, joined by spaces.
static char *runtime_tdm_objects(void) {
    const char *dir = runtime_dir();
    // A prebuilt set in the release archive carries the Tandem module objects
    // beside the C runtime objects; use it instead of invoking clang.
    {
        uint64_t pk = prebuilt_key(false, false);
        char *pdir = str_fmt("%s/prebuilt/%016" PRIx64, dir, pk);
        Buf pre;
        buf_init(&pre);
        bool all = true;
        for (int i = 0; RUNTIME_TDM_MODULES[i]; i++) {
            char *obj = str_fmt("%s/tdm_%s.o", pdir, RUNTIME_TDM_MODULES[i]);
            if (access(obj, R_OK) != 0) { all = false; break; }
            if (i) buf_char(&pre, ' ');
            buf_str(&pre, obj);
        }
        if (all) {
            char *joined = arena_strdup(pre.data ? pre.data : "");
            free(pre.data);
            return joined;
        }
        free(pre.data);
    }
    uint64_t h = 1469598103934665603ULL;
    for (int i = 0; RUNTIME_TDM_MODULES[i]; i++) {
        const char *name = RUNTIME_TDM_MODULES[i];
        size_t len = 0;
        char *text = read_whole(str_fmt("%s/tdm/%s.tdm", dir, name), &len);
        if (!text) fatal_error("cannot read runtime/tdm/%s.tdm", name);
        hash_bytes(&h, name, strlen(name));
        hash_bytes(&h, text, len);
        free(text);
    }
    const char *tdm_backend_key = build_backend() == 1 ? "tdm-runtime-own-v1" : "tdm-runtime-v1";
    hash_bytes(&h, tdm_backend_key, strlen(tdm_backend_key));
    char *root = cache_root();
    mkdir_p(root);
    char *out_dir = str_fmt("%s/tdm-runtime-%016" PRIx64, root, h);
    mkdir(out_dir, 0755);
    Buf paths;
    buf_init(&paths);
    for (int i = 0; RUNTIME_TDM_MODULES[i]; i++) {
        const char *name = RUNTIME_TDM_MODULES[i];
        char *obj = str_fmt("%s/%s.o", out_dir, name);
        if (access(obj, F_OK) != 0)
            compile_runtime_tdm_module(name, str_fmt("%s/tdm/%s.tdm", dir, name), obj, NULL,
                                       0);
        if (i) buf_char(&paths, ' ');
        buf_str(&paths, obj);
    }
    char *joined = arena_strdup(paths.data ? paths.data : "");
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

// `tandem check`: parse and analyse, and stop. No code generation, no clang,
// no output file: the point is to answer "would this build?" as cheaply as
// possible. Returns 0, or 1 when a syntax or type error was reported.
int check_source(const char *path) {
    Program prog;
    memset(&prog, 0, sizeof prog);
    g_err_file = path;
    Module *main_module = module_load(&prog, path, NULL, 0, 0);
    prog.mainModule = main_module;
    if (g_parse_errors > 0) return 1;
    validate_module_tiers(&prog, effective_tier(main_module));
    Analyzed analyzed;
    memset(&analyzed, 0, sizeof analyzed);
    analyze(&prog, &analyzed);
    int tier = effective_tier(main_module);
    if (tier == TIER_CORE) {
        Buf check;
        buf_init(&check);
        generate_core_ir(&analyzed, &check, tier);
        free(check.data);
    } else if (tier == TIER_ALLOC) {
        validate_alloc_tier(&analyzed);
    }
    ann_table_free(&analyzed.anns);
    return 0;
}

// Write a canonical IR module as a small arm64 Darwin Mach-O executable.
// This is the first executable path for the own arm64 backend; it accepts the
// canonical IR text directly so the output can be inspected before the arm64
// backend is wired into the normal source pipeline.
int build_macho_exec(const char *path, const char *out_path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "tandem: cannot read %s: %s\n", path, strerror(errno));
        return 1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        fprintf(stderr, "tandem: cannot read %s\n", path);
        return 1;
    }
    long n = ftell(f);
    if (n < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        fprintf(stderr, "tandem: cannot read %s\n", path);
        return 1;
    }
    char *text = malloc((size_t)n + 1);
    if (!text) {
        fclose(f);
        fatal_error("out of memory");
    }
    size_t got = fread(text, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) {
        free(text);
        fprintf(stderr, "tandem: cannot read %s\n", path);
        return 1;
    }
    text[n] = 0;
    IrParseError perr;
    memset(&perr, 0, sizeof perr);
    IrModule *m = ir_parse_module(text, &perr);
    free(text);
    if (!m) {
        fprintf(stderr, "%s:%d:%d: %s\n", path, perr.line, perr.col, perr.msg);
        return 1;
    }
    IrVerifyError verr;
    if (!ir_verify(m, &verr)) {
        ir_verify_report(stderr, &verr);
        ir_module_free(m);
        return 1;
    }
    char err[256] = {0};
    bool ok = arm64_macho_exec_write(m, "main", out_path, err, sizeof err);
    ir_module_free(m);
    if (!ok) {
        fprintf(stderr, "tandem: %s\n", err[0] ? err : "Mach-O executable emission failed");
        return 1;
    }
    return 0;
}

// `tandem ir`: the own IR for a core-tier program, the LLVM text otherwise
// until the own backend replaces the LLVM path (stage S4). The own IR is
// printed after the optimization pipeline for the -O level, so `tandem ir`
// shows the same module the own backend emits code from.
int compile_ir_command(const char *path, const char *opt, Buf *out) {
    Program prog;
    memset(&prog, 0, sizeof prog);
    g_err_file = path;
    Module *main_module = module_load(&prog, path, NULL, 0, 0);
    prog.mainModule = main_module;
    if (g_parse_errors > 0) return 1;
    validate_module_tiers(&prog, effective_tier(main_module));
    Analyzed analyzed;
    memset(&analyzed, 0, sizeof analyzed);
    analyze(&prog, &analyzed);
    int tier = effective_tier(main_module);
    g_last_compile_tier = tier;
    if (tier == TIER_CORE) {
        IrModule *m = ir_lower_core(&analyzed, tier);
        if (!m) return 1;
        IrVerifyError verr;
        if (!ir_verify(m, &verr)) {
            ir_verify_report(stderr, &verr);
            ir_module_free(m);
            return 1;
        }
        opt_optimize(m, opt);
        if (!ir_verify(m, &verr)) {
            ir_verify_report(stderr, &verr);
            ir_module_free(m);
            return 1;
        }
        char *text = ir_module_text(m);
        ir_module_free(m);
        if (!text) return 1;
        buf_str(out, text);
        free(text);
        return 0;
    }
    if (tier == TIER_ALLOC) validate_alloc_tier(&analyzed);
    generate_ir(&analyzed, out);
    return 0;
}

void compile_to_ir(const char *path, Buf *out) {
    Program prog;
    memset(&prog, 0, sizeof prog);
    g_err_file = path;
    Module *main_module = module_load(&prog, path, NULL, 0, 0);
    prog.mainModule = main_module;
    if (g_parse_errors > 0) exit(1); // syntax errors were reported and recovered from
    validate_module_tiers(&prog, effective_tier(main_module));
    Analyzed analyzed;
    memset(&analyzed, 0, sizeof analyzed);
    analyze(&prog, &analyzed);
    int tier = effective_tier(main_module);
    g_last_compile_tier = tier;
    if (tier == TIER_CORE) generate_core_ir(&analyzed, out, tier);
    else {
        if (tier == TIER_ALLOC) validate_alloc_tier(&analyzed);
        generate_ir(&analyzed, out);
    }
}

// Starts `argv` and returns its pid, or -1.
static pid_t spawn(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) fatal_error("cannot fork: %s", strerror(errno));
    if (pid == 0) {
        toolchain_child_env(argv[0]);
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

// Libraries and search directories named on the command line, before the
// program is read. `--lib` takes a library name or the path of an archive;
// `--lib-path` adds a directory and records it in the binary's rpath.
static StrVec cli_libs;
static StrVec cli_lib_dirs;

void build_add_lib(const char *item) { vec_push(cli_libs, arena_strdup(item)); }
void build_add_lib_dir(const char *dir) { vec_push(cli_lib_dirs, arena_strdup(dir)); }

static void write_file(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) fatal_error("cannot write %s: %s", path, strerror(errno));
    if (len && fwrite(data, 1, len, f) != len) {
        fclose(f);
        fatal_error("cannot write %s: %s", path, strerror(errno));
    }
    fclose(f);
}

// Build `path` into the shared object `out_path`: the entry module's exports
// with a manifest, and the runtime left to the host that loads it. Returns the
// clang status.
int build_library(const char *path, const char *out_path, const char *opt, bool keep) {
    if (build_backend() == 1) {
        fprintf(stderr, "tandem: the own backend does not support --shared yet\n");
        return 1;
    }
    build_set_level(opt);
    Program prog;
    memset(&prog, 0, sizeof prog);
    g_err_file = path;
    Module *main_module = module_load(&prog, path, NULL, 0, 0);
    prog.mainModule = main_module;
    if (g_parse_errors > 0) exit(1);
    validate_module_tiers(&prog, effective_tier(main_module));
    Analyzed analyzed;
    memset(&analyzed, 0, sizeof analyzed);
    analyze(&prog, &analyzed);

    DynSurface *surface = dyn_surface(&analyzed);
    Buf ir;
    buf_init(&ir);
    generate_library_ir(&analyzed, surface, &ir);
    char *ir_path = str_fmt("%s.ll", out_path);
    write_file(ir_path, ir.data ? ir.data : "", ir.len);
    free(ir.data);

    char *argv[24];
    int n = 0;
    argv[n++] = (char *)cc_name();
    argv[n++] = (char *)opt;
    // Position independent, because this object is mapped into another
    // program's address space rather than started.
    argv[n++] = (char *)"-fPIC";
    argv[n++] = (char *)"-shared";
    argv[n++] = (char *)ir_path;
    argv[n++] = (char *)"-o";
    argv[n++] = (char *)out_path;
#ifdef __APPLE__
    // The runtime's symbols are not in this image and are expected to come from
    // the host at load time.
    argv[n++] = (char *)"-undefined";
    argv[n++] = (char *)"dynamic_lookup";
#else
    // The loader never unloads a library whose code may still be reachable
    // through a callback or a returned closure; nodelete makes that decision
    // hold even if something else calls dlclose on the handle.
    argv[n++] = (char *)"-Wl,-z,nodelete";
#endif
    argv[n++] = (char *)"-pthread";
    argv[n++] = (char *)"-lm";
#ifndef __APPLE__
    argv[n++] = (char *)"-ldl";
#endif
    argv[n] = NULL;
    int status = run(argv);
    if (!keep) unlink(ir_path);
    return status;
}

// The own-backend C-ABI module: the Tandem code is lowered to own IR and
// assembled by our assembler, while a generated C boundary unit supplies the
// System V entry points (aggregate returns, callbacks) and the runtime's
// hidden PIC objects. The result is linked directly as a shared object.
static int build_c_library_own(Analyzed *analyzed, CAbiSurface *surface,
                               const char *out_path, const char *opt, bool keep) {
    IrModule *mod = x64_lower_program(analyzed, TIER_STD);
    if (!mod) return 1;
    IrVerifyError verr;
    if (!ir_verify(mod, &verr)) {
        ir_verify_report(stderr, &verr);
        ir_module_free(mod);
        return 1;
    }
    opt_optimize(mod, opt);
    if (!ir_verify(mod, &verr)) {
        ir_verify_report(stderr, &verr);
        ir_module_free(mod);
        return 1;
    }
    Buf asm_text;
    buf_init(&asm_text);
    bool ok = x64_emit_module(mod, &asm_text);
    ir_module_free(mod);
    if (!ok) {
        fprintf(stderr, "tandem: the own backend could not lower this C ABI module\n");
        free(asm_text.data);
        return 1;
    }

    char *asm_path = str_fmt("%s.cabi.s", out_path);
    write_file(asm_path, asm_text.data ? asm_text.data : "", asm_text.len);
    char *prog_obj = str_fmt("%s.cabi.o", out_path);
    char aerr[256] = "";
    if (!own_assemble_object(asm_text.data ? asm_text.data : "", prog_obj, aerr, sizeof aerr)) {
        fprintf(stderr, "tandem: own assembler: %s\n", aerr);
        free(asm_text.data);
        if (!keep) unlink(asm_path);
        return 1;
    }
    free(asm_text.data);

    const char *modname = cabi_surface_module(surface);
    char *wrap_header = str_fmt("%s.cabi.wrap.h", out_path);
    if (cabi_write_header(surface, wrap_header) != 0) {
        fprintf(stderr, "tandem: cannot write %s\n", wrap_header);
        if (!keep) { unlink(asm_path); unlink(prog_obj); }
        return 1;
    }
    Buf shim;
    buf_init(&shim);
    cabi_own_generate_shim(surface, wrap_header, &shim);
    char *shim_c = str_fmt("%s.cabi.wrap.c", out_path);
    write_file(shim_c, shim.data ? shim.data : "", shim.len);
    free(shim.data);

    char *shim_obj = str_fmt("%s.cabi.wrap.o", out_path);
    char *cargv[16];
    int cn = 0;
    cargv[cn++] = (char *)cc_name();
    cargv[cn++] = (char *)opt;
    cargv[cn++] = (char *)"-fPIC";
    cargv[cn++] = (char *)"-fvisibility=hidden";
    cargv[cn++] = (char *)"-fno-strict-aliasing";
    cargv[cn++] = (char *)"-c";
    cargv[cn++] = shim_c;
    cargv[cn++] = (char *)"-o";
    cargv[cn++] = shim_obj;
    cargv[cn] = NULL;
    int status = run(cargv);

    char *objects[RUNTIME_MAX_FILES + 20];
    int nobjects = 0;
    if (status == 0) {
        objects[nobjects++] = prog_obj;
        objects[nobjects++] = shim_obj;
        char *joined = runtime_objects_pic();
        char *rt[RUNTIME_MAX_FILES];
        split_paths(joined, rt, RUNTIME_MAX_FILES - 2);
        for (int i = 0; rt[i] && nobjects < RUNTIME_MAX_FILES + 2; i++) objects[nobjects++] = rt[i];
        char *tdm_joined = runtime_tdm_objects();
        char *tdm_objs[RUNTIME_MAX_FILES];
        split_paths(tdm_joined, tdm_objs, RUNTIME_MAX_FILES - 1);
        for (int i = 0; tdm_objs[i] && nobjects < RUNTIME_MAX_FILES + 18; i++)
            objects[nobjects++] = tdm_objs[i];
    }

    char *version_script = str_fmt("%s.cabi.ver", out_path);
    if (status == 0) {
        char *vs = str_fmt("{\n  global: tdm_%s_*; tdm_manifest;\n  local: *;\n};\n", modname);
        write_file(version_script, vs, strlen(vs));
    }

    if (status == 0) {
        const char *libs[16];
        int nlibs = 0;
        libs[nlibs++] = "-lc";
        libs[nlibs++] = "-lm";
        libs[nlibs++] = "-ldl";
        libs[nlibs++] = "-lpthread";
        libs[nlibs++] = "-lgcc";
        if (have_sqlite()) libs[nlibs++] = "-lsqlite3";
        if (have_zstd()) libs[nlibs++] = "-lzstd";
        if (have_lzma()) libs[nlibs++] = "-llzma";
        const char *flags[] = {"-z", "notext", "-z", "nodelete"};
        LldLink spec;
        memset(&spec, 0, sizeof spec);
        spec.out_path = out_path;
        spec.objects = (const char *const *)objects;
        spec.nobjects = nobjects;
        spec.libs = libs;
        spec.nlibs = nlibs;
        spec.flags = flags;
        spec.nflags = 4;
        spec.shared = true;
        spec.version_script = version_script;
        char lerr[256] = "";
        status = lld_link(&spec, lerr, sizeof lerr);
        if (status != 0)
            fprintf(stderr, "tandem: own shared link failed: %s\n",
                    lerr[0] ? lerr : lld_link_tool());
    }
    if (!keep) {
        unlink(asm_path);
        unlink(prog_obj);
        unlink(wrap_header);
        unlink(shim_c);
        unlink(shim_obj);
        unlink(version_script);
    }
    return status;
}

// Build `path` into a C-ABI module: the entry module's exports as plain C
// functions, a TDMCAB1 manifest, the fixed init/free/last_error entries, and
// the runtime itself linked in, hidden, so any process can load the object.
// Returns the clang status.
int build_c_library(const char *path, const char *out_path, const char *opt, bool keep,
                    const char *header_path) {
    build_set_level(opt);
    Program prog;
    memset(&prog, 0, sizeof prog);
    g_err_file = path;
    Module *main_module = module_load(&prog, path, NULL, 0, 0);
    prog.mainModule = main_module;
    if (g_parse_errors > 0) exit(1);
    validate_module_tiers(&prog, effective_tier(main_module));
    Analyzed analyzed;
    memset(&analyzed, 0, sizeof analyzed);
    analyze(&prog, &analyzed);

    CAbiSurface *surface = cabi_surface(&analyzed);
    if (header_path && cabi_write_header(surface, header_path) != 0)
        fatal_error("cannot write %s: %s", header_path, strerror(errno));
    if (build_backend() == 1)
        return build_c_library_own(&analyzed, surface, out_path, opt, keep);
    Buf ir;
    buf_init(&ir);
    generate_cabi_library_ir(&analyzed, surface, &ir);
    char *ir_path = str_fmt("%s.cabi.ll", out_path);
    write_file(ir_path, ir.data ? ir.data : "", ir.len);
    free(ir.data);

    // Merge the runtime's hidden IR into the module, so the object is
    // self-contained and none of its runtime symbols can be interposed on by
    // a host that has its own Tandem runtime.
    int status = 0;
    char *merged = str_fmt("%s.cabi.bc", out_path);
    char *obj_path = str_fmt("%s.cabi.o", out_path);
    const char *rt = runtime_ir_variant(false, true);
    const char *linker = linker_name();
    if (!rt || !linker) {
        fprintf(stderr,
                "tandem: a C ABI module needs llvm-link and the runtime IR; neither was "
                "found\n");
        status = 1;
    } else {
        char *irs[RUNTIME_MAX_FILES];
        split_paths(arena_strdup(rt), irs, RUNTIME_MAX_FILES - 1);
        char *argv[RUNTIME_MAX_FILES + 8];
        int n = 0;
        argv[n++] = (char *)linker;
        argv[n++] = ir_path;
        for (int i = 0; irs[i]; i++) argv[n++] = irs[i];
        argv[n++] = (char *)"-o";
        argv[n++] = merged;
        argv[n] = NULL;
        if (run(argv) != 0) {
            fprintf(stderr, "tandem: llvm-link failed merging the runtime into the module\n");
            status = 1;
        }
    }
    if (status == 0) {
        char *argv[24];
        int n = 0;
        argv[n++] = (char *)cc_name();
        argv[n++] = (char *)opt;
        argv[n++] = (char *)"-fPIC";
        argv[n++] = (char *)"-c";
        argv[n++] = merged;
        argv[n++] = (char *)"-o";
        argv[n++] = obj_path;
        argv[n] = NULL;
        if (run(argv) != 0) status = 1;
    }
    if (status == 0) {
        char *argv[64];
        int n = 0;
        argv[n++] = (char *)cc_name();
        const char *ld = ld_flag();
        if (ld) argv[n++] = (char *)ld;
        argv[n++] = obj_path;
        // The runtime hooks call the Tandem port objects, so a self-contained
        // C ABI module carries them too.
        char *tdm_joined = runtime_tdm_objects();
        char *tdm_objs[RUNTIME_MAX_FILES];
        split_paths(tdm_joined, tdm_objs, RUNTIME_MAX_FILES - 1);
        for (int i = 0; tdm_objs[i] && n < 48; i++) argv[n++] = tdm_objs[i];
        argv[n++] = (char *)"-shared";
        argv[n++] = (char *)"-o";
        argv[n++] = (char *)out_path;
#ifndef __APPLE__
        argv[n++] = (char *)"-Wl,-z,nodelete";
#endif
        argv[n++] = (char *)"-pthread";
        argv[n++] = (char *)"-lm";
#ifndef __APPLE__
        argv[n++] = (char *)"-ldl";
#endif
        if (have_sqlite()) argv[n++] = (char *)"-lsqlite3";
        if (have_zstd()) argv[n++] = (char *)"-lzstd";
        if (have_lzma()) argv[n++] = (char *)"-llzma";
        argv[n] = NULL;
        status = run(argv);
    }
    if (!keep) {
        unlink(ir_path);
        unlink(merged);
        unlink(obj_path);
    }
    return status;
}

// The compile-fast tier, for `tandem run` and each REPL line: the runtime is
// linked as its cached objects, compiled once at the level asked, instead of
// being merged into the program's IR and rewritten by the optimiser alongside
// it. Merging is what lets the backend inline the runtime's hot paths into the
// program and what makes a first compile take seconds; `tandem build` keeps it.
static bool fast_build = false;

// A no-std core build: the program's IR is the whole binary. No runtime object
// is compiled, merged or linked, and the link line carries no runtime library.
static int build_core(const char *out_path, const char *opt, bool keep, bool debug,
                      Analyzed *analyzed, int tier) {
    Buf ir;
    buf_init(&ir);
    generate_core_ir(analyzed, &ir, tier);
    char *ir_path = str_fmt("%s.ll", out_path);
    write_file(ir_path, ir.data ? ir.data : "", ir.len);
    free(ir.data);
    char *argv[12];
    int n = 0;
    argv[n++] = (char *)cc_name();
    argv[n++] = (char *)opt;
    if (debug) argv[n++] = (char *)"-g";
    argv[n++] = ir_path;
    argv[n++] = (char *)"-o";
    argv[n++] = (char *)out_path;
    argv[n] = NULL;
    int status = run(argv);
    if (!keep) unlink(ir_path);
    return status;
}

// An alloc tier build: the ordinary IR generator, linked against only the
// alloc runtime subset with dead section elimination.
static int build_alloc(const char *out_path, const char *opt, bool keep, bool debug,
                       Analyzed *analyzed) {
    Buf ir;
    buf_init(&ir);
    generate_ir(analyzed, &ir);
    char *ir_path = str_fmt("%s.ll", out_path);
    write_file(ir_path, ir.data ? ir.data : "", ir.len);
    free(ir.data);
    char *obj_path = str_fmt("%s.o", out_path);
    char *cargv[12];
    int n = 0;
    cargv[n++] = (char *)cc_name();
    cargv[n++] = (char *)opt;
    if (debug) cargv[n++] = (char *)"-g";
    cargv[n++] = (char *)"-c";
    cargv[n++] = ir_path;
    cargv[n++] = (char *)"-o";
    cargv[n++] = obj_path;
    cargv[n] = NULL;
    int status = run(cargv);
    if (status == 0) {
        char *objects = arena_strdup(alloc_runtime_objects(debug));
        char *objs[RUNTIME_MAX_FILES];
        split_paths(objects, objs, RUNTIME_MAX_FILES - 1);
        char *argv[64];
        n = 0;
        argv[n++] = (char *)cc_name();
        argv[n++] = (char *)opt;
        const char *ld = ld_flag();
        if (ld) argv[n++] = (char *)ld;
        argv[n++] = obj_path;
        for (int i = 0; objs[i] && n < 58; i++) argv[n++] = objs[i];
#ifdef __APPLE__
        argv[n++] = (char *)"-Wl,-dead_strip";
#else
        argv[n++] = (char *)"-Wl,--gc-sections";
#endif
        argv[n++] = (char *)"-o";
        argv[n++] = (char *)out_path;
        if (debug) argv[n++] = (char *)"-g";
        argv[n++] = (char *)"-pthread";
        argv[n++] = (char *)"-lm";
        argv[n] = NULL;
        status = run(argv);
    }
    if (!keep) { unlink(ir_path); unlink(obj_path); }
    return status;
}

// The own backend: lower the analysed program to our IR, emit x86-64 assembly,
// assemble it with the platform assembler and link (the runtime objects join
// the link for the std tier; the core tier is the whole binary).
static int build_own(const char *out_path, const char *opt, bool keep, bool debug,
                     Analyzed *analyzed, int tier) {
    // The core tier uses the S1 lowering; the std slice still uses the
    // temporary lowering until its own path lands.
    IrModule *mod = tier == TIER_CORE ? ir_lower_core(analyzed, tier)
                                      : x64_lower_program(analyzed, tier);
    if (!mod) return 1;
    {
        IrVerifyError verr;
        if (!ir_verify(mod, &verr)) {
            ir_verify_report(stderr, &verr);
            ir_module_free(mod);
            return 1;
        }
    }
    opt_optimize(mod, opt);
    {
        IrVerifyError verr;
        if (!ir_verify(mod, &verr)) {
            ir_verify_report(stderr, &verr);
            ir_module_free(mod);
            return 1;
        }
    }
    Buf asm_text;
    buf_init(&asm_text);
    bool ok = x64_emit_module(mod, &asm_text);
    ir_module_free(mod);
    if (!ok) {
        fprintf(stderr, "tandem: the own backend could not lower this program\n");
        free(asm_text.data);
        return 1;
    }
    char *asm_path = str_fmt("%s.s", out_path);
    write_file(asm_path, asm_text.data ? asm_text.data : "", asm_text.len);
    char *obj_path = str_fmt("%s.o", out_path);
    char aerr[256] = "";
    if (!own_assemble_object(asm_text.data ? asm_text.data : "", obj_path, aerr, sizeof aerr)) {
        fprintf(stderr, "tandem: own assembler: %s\n", aerr);
        free(asm_text.data);
        if (!keep) unlink(asm_path);
        return 1;
    }
    free(asm_text.data);

    char *host_shim_c = NULL, *host_shim_obj = NULL;
    Buf host_shim;
    buf_init(&host_shim);
    if (cabi_own_generate_host_shim(analyzed, &host_shim)) {
        host_shim_c = str_fmt("%s.cabi-host.c", out_path);
        write_file(host_shim_c, host_shim.data ? host_shim.data : "", host_shim.len);
        host_shim_obj = str_fmt("%s.cabi-host.o", out_path);
        char *cargv[16];
        int cn = 0;
        cargv[cn++] = (char *)cc_name();
        cargv[cn++] = (char *)opt;
        cargv[cn++] = (char *)"-fPIC";
        cargv[cn++] = (char *)"-fno-strict-aliasing";
        cargv[cn++] = (char *)"-c";
        cargv[cn++] = host_shim_c;
        cargv[cn++] = (char *)"-o";
        cargv[cn++] = host_shim_obj;
        cargv[cn] = NULL;
        if (run(cargv) != 0) {
            fprintf(stderr, "tandem: the own backend could not compile the extern module shim\n");
            if (!keep) {
                unlink(asm_path);
                unlink(obj_path);
                unlink(host_shim_c);
                unlink(host_shim_obj);
            }
            free(host_shim.data);
            return 1;
        }
    }
    free(host_shim.data);

    // Link directly through compiler/link.c: no clang driver for the program.
    char *objects[RUNTIME_MAX_FILES];
    int nobjects = 0;
    objects[nobjects++] = obj_path;
    if (host_shim_obj) objects[nobjects++] = host_shim_obj;
    if (tier == TIER_ALLOC) {
        char *joined = arena_strdup(alloc_runtime_objects(debug));
        char *rt[RUNTIME_MAX_FILES];
        split_paths(joined, rt, RUNTIME_MAX_FILES - 2);
        for (int i = 0; rt[i] && nobjects < RUNTIME_MAX_FILES - 1; i++) objects[nobjects++] = rt[i];
    } else if (tier != TIER_CORE) {
        char *joined = arena_strdup(runtime_objects(debug));
        char *rt[RUNTIME_MAX_FILES];
        split_paths(joined, rt, RUNTIME_MAX_FILES - 2);
        for (int i = 0; rt[i] && nobjects < RUNTIME_MAX_FILES - 1; i++) objects[nobjects++] = rt[i];
        char *tdm_joined = runtime_tdm_objects();
        char *tdm_objs[RUNTIME_MAX_FILES];
        split_paths(tdm_joined, tdm_objs, RUNTIME_MAX_FILES - 1);
        for (int i = 0; tdm_objs[i] && nobjects < RUNTIME_MAX_FILES - 1; i++)
            objects[nobjects++] = tdm_objs[i];
    }
    const char *libs[160];
    int nlibs = 0;
    libs[nlibs++] = "-lc";
    libs[nlibs++] = "-lm";
    libs[nlibs++] = "-lgcc";
    if (have_sqlite()) libs[nlibs++] = "-lsqlite3";
    if (have_zstd()) libs[nlibs++] = "-lzstd";
    if (have_lzma()) libs[nlibs++] = "-llzma";
    const Program *prog = analyzed->prog;
    for (int i = 0; i < cli_libs.len && nlibs < 150; i++) {
        const char *item = cli_libs.data[i];
        libs[nlibs++] = strchr(item, '/') ? item : str_fmt("-l%s", item);
    }
    for (int i = 0; i < prog->externLibs.len && nlibs < 155; i++)
        libs[nlibs++] = str_fmt("-l%s", prog->externLibs.data[i]);
    const char *dirs[64];
    int ndirs = 0;
    for (int i = 0; i < cli_lib_dirs.len && ndirs < 30; i++) dirs[ndirs++] = cli_lib_dirs.data[i];
    for (int i = 0; i < prog->libDirs.len && ndirs < 60; i++) dirs[ndirs++] = prog->libDirs.data[i];
#ifndef __APPLE__
    // The alloc tier drops unused runtime functions through function sections;
    // --export-dynamic would keep every global alive and defeat the drop.
    const char *flags_alloc[] = {"-z", "notext", "--gc-sections"};
    const char *flags_std[] = {"--export-dynamic", "-z", "notext"};
    const char *flags[3];
    const char **src = tier == TIER_ALLOC ? flags_alloc : flags_std;
    for (int i = 0; i < 3; i++) flags[i] = src[i];
    int nflags = 3;
#else
    const char *flags[] = {NULL};
    int nflags = 0;
#endif
    LldLink spec;
    memset(&spec, 0, sizeof spec);
    spec.out_path = out_path;
    spec.objects = (const char *const *)objects;
    spec.nobjects = nobjects;
    spec.lib_dirs = dirs;
    spec.nlib_dirs = ndirs;
    spec.libs = libs;
    spec.nlibs = nlibs;
    spec.flags = flags;
    spec.nflags = nflags;
    char lerr[256] = "";
    int status = lld_link(&spec, lerr, sizeof lerr);
    if (status != 0) fprintf(stderr, "tandem: own link failed: %s\n", lerr[0] ? lerr : lld_link_tool());
    if (!keep) {
        unlink(asm_path);
        unlink(obj_path);
        if (host_shim_c) unlink(host_shim_c);
        if (host_shim_obj) unlink(host_shim_obj);
    }
    return status;
}


// The own backend's v5.1 tiny mode: a freestanding single-segment ELF written
// directly from our assembly, with no linker and no libc. Code, constants and
// data share one PT_LOAD and there are no section headers.
static bool tiny_uses_call(const IrModule *m, const char *name) {
    for (const IrFunc *f = m->funcs; f; f = f->next) {
        if (f->is_decl) continue;
        for (uint32_t bi = 0; bi < f->nblocks; bi++) {
            for (const IrInst *i = f->blocks[bi]->first; i; i = i->next)
                if (i->op == IR_CALL && i->u.call.callee &&
                    strcmp(i->u.call.callee, name) == 0)
                    return true;
        }
    }
    return false;
}

static bool tiny_platform_supported(void) {
#if defined(__linux__) && defined(__x86_64__)
    return true;
#else
    return false;
#endif
}

static int build_own_tiny(const char *out_path, const char *opt, bool keep,
                          Analyzed *analyzed, int tier, bool quiet) {
    (void)quiet;
    if (tier != TIER_CORE) return 1;
    IrModule *mod = ir_lower_core(analyzed, tier);
    if (!mod) return 1;
    {
        IrVerifyError verr;
        if (!ir_verify(mod, &verr)) {
            ir_verify_report(stderr, &verr);
            ir_module_free(mod);
            return 1;
        }
    }
    // A constant exit needs no code at all: the ELF header and program header
    // overlap into the 80-byte floor. Check before the optimisation passes,
    // because inlining turns the entry into a multi-block phi form that the
    // constant-exit evaluator deliberately does not walk.
    int exit_status = 0;
    char terr[256] = "";
    if (tiny_const_exit(mod, &exit_status)) {
        ir_module_free(mod);
        if (!tiny_write_exit_only(out_path, exit_status, terr, sizeof terr)) {
            fprintf(stderr, "tandem: tiny writer: %s\n", terr);
            return 1;
        }
        return 0;
    }
    opt_optimize(mod, opt);
    {
        IrVerifyError verr;
        if (!ir_verify(mod, &verr)) {
            ir_verify_report(stderr, &verr);
            ir_module_free(mod);
            return 1;
        }
    }
    bool uses_w = tiny_uses_call(mod, "t_core_write_byte");
    bool uses_r = tiny_uses_call(mod, "t_core_read_byte");
    Buf asm_text;
    buf_init(&asm_text);
    buf_str(&asm_text,
            "\t.text\n"
            "\t.globl _start\n"
            "\t.type _start, @function\n"
            "_start:\n"
            "\tcall main\n"
            "\tmovl %eax, %edi\n"
            "\tmovl $60, %eax\n"
            "\tsyscall\n");
    bool ok = x64_emit_module(mod, &asm_text);
    if (!ok) {
        fprintf(stderr, "tandem: the own backend could not lower this program\n");
        free(asm_text.data);
        ir_module_free(mod);
        return 1;
    }
    if (uses_w) {
        buf_str(&asm_text,
                "\n\t.text\n"
                "\t.globl t_core_write_byte\n"
                "\t.type t_core_write_byte, @function\n"
                "t_core_write_byte:\n"
                "\tmovb %dil, -8(%rsp)\n"
                "\tmovl $1, %eax\n"
                "\tmovl $1, %edi\n"
                "\tleaq -8(%rsp), %rsi\n"
                "\tmovl $1, %edx\n"
                "\tsyscall\n"
                "\tret\n");
    }
    if (uses_r) {
        buf_str(&asm_text,
                "\n\t.text\n"
                "\t.globl t_core_read_byte\n"
                "\t.type t_core_read_byte, @function\n"
                "t_core_read_byte:\n"
                "\tmovl $0, %eax\n"
                "\txorl %edi, %edi\n"
                "\tleaq -8(%rsp), %rsi\n"
                "\tmovl $1, %edx\n"
                "\tsyscall\n"
                "\tcmpq $1, %rax\n"
                "\tjne .Lcore_eof\n"
                "\tmovzbq -8(%rsp), %rax\n"
                "\tret\n"
                ".Lcore_eof:\n"
                "\tmovq $-1, %rax\n"
                "\tret\n");
    }
    if (keep) {
        char *asm_path = str_fmt("%s.s", out_path);
        write_file(asm_path, asm_text.data ? asm_text.data : "", asm_text.len);
        char *obj_path = str_fmt("%s.o", out_path);
        char oerr[256] = "";
        own_assemble_object(asm_text.data ? asm_text.data : "", obj_path, oerr, sizeof oerr);
    }
    bool wrote = tiny_write_executable(out_path, asm_text.data ? asm_text.data : "", terr,
                                       sizeof terr);
    free(asm_text.data);
    ir_module_free(mod);
    if (!wrote) {
        fprintf(stderr, "tandem: tiny writer: %s\n", terr);
        return 1;
    }
    return 0;
}

// Build `path` into the native binary `out_path`. Returns the clang status.
int build(const char *path, const char *out_path, const char *opt, bool keep, bool debug) {
    build_set_level(opt);
    Program prog;
    memset(&prog, 0, sizeof prog);
    g_err_file = path;
    Module *main_module = module_load(&prog, path, NULL, 0, 0);
    prog.mainModule = main_module;
    if (g_parse_errors > 0) exit(1); // syntax errors were reported and recovered from
    validate_module_tiers(&prog, effective_tier(main_module));
    Analyzed analyzed;
    memset(&analyzed, 0, sizeof analyzed);
    analyze(&prog, &analyzed);
    int tier = effective_tier(main_module);
    // The own backend's default for the core tier is the freestanding single
    // segment ELF; --tiny asks for it even when another backend was selected.
    // Richer tiers fall through to the full build path.
    if (tier == TIER_CORE && tiny_platform_supported() &&
        (g_tiny || build_backend() == 1)) {
        if (build_own_tiny(out_path, opt, keep, &analyzed, tier, true) == 0) return 0;
        fprintf(stderr, "tandem: tiny layout unavailable; building the full binary\n");
    }
    if (build_backend() == 1) {
        if (tier == TIER_ALLOC) validate_alloc_tier(&analyzed);
        return build_own(out_path, opt, keep, debug, &analyzed, tier);
    }
    if (tier == TIER_CORE) return build_core(out_path, opt, keep, debug, &analyzed, tier);
    if (tier == TIER_ALLOC) {
        validate_alloc_tier(&analyzed);
        return build_alloc(out_path, opt, keep, debug, &analyzed);
    }

    int max_parts = backend_jobs();
    Buf *irs = (Buf *)calloc((size_t)max_parts, sizeof(Buf));
    Buf **irs_ptr = (Buf **)malloc((size_t)max_parts * sizeof(Buf *));
    for (int i = 0; i < max_parts; i++) {
        buf_init(&irs[i]);
        irs_ptr[i] = &irs[i];
    }
    int parts = generate_ir_partitions(&analyzed, irs_ptr, max_parts);
    if (parts < 1) parts = 1;

    char *objects = arena_strdup(runtime_objects(debug));
    char *objs[RUNTIME_MAX_FILES];
    split_paths(objects, objs, RUNTIME_MAX_FILES - 1);

    // The runtime's IR is linked into the program as one module when the
    // linker can do it, so clang inlines the runtime's hot paths into the
    // user's code. The runtime objects are then not needed.
    const char *rt_ir = fast_build ? NULL : runtime_ir(debug);
    char *irs_path[RUNTIME_MAX_FILES];
    split_paths(arena_strdup(rt_ir ? rt_ir : ""), irs_path, RUNTIME_MAX_FILES - 1);

    // One object per partition, compiled concurrently.
    char **obj_paths = (char **)calloc((size_t)parts, sizeof(char *));
    pid_t *pids = (pid_t *)calloc((size_t)parts, sizeof(pid_t));
    char **ir_paths = (char **)calloc((size_t)parts, sizeof(char *));
    for (int i = 0; i < parts; i++) {
        ir_paths[i] = str_fmt(parts == 1 ? "%s.ll" : "%s.%d.ll", out_path, i);
        obj_paths[i] = str_fmt(parts == 1 ? "%s.o" : "%s.%d.o", out_path, i);
        write_file(ir_paths[i], irs[i].data ? irs[i].data : "", irs[i].len);
    }

    // Merge the runtime into the first partition. Only one partition can hold
    // it: the runtime has global state, so it must exist once in the program.
    if (rt_ir && irs_path[0]) {
        const char *linker = linker_name();
        if (linker) {
            char *merged = str_fmt("%s.merged.bc", out_path);
            char *argv[RUNTIME_MAX_FILES + 8];
            int n = 0;
            argv[n++] = (char *)linker;
            argv[n++] = ir_paths[0];
            for (int i = 0; irs_path[i]; i++) argv[n++] = irs_path[i];
            argv[n++] = (char *)"-o";
            argv[n++] = merged;
            argv[n] = NULL;
            if (run(argv) == 0) {
                // The merged bitcode replaces the partition's IR.
                unlink(ir_paths[0]);
                ir_paths[0] = merged;
            } else {
                unlink(merged);
                rt_ir = NULL;
            }
        } else {
            rt_ir = NULL;
        }
    }

    for (int i = 0; i < parts; i++) {
        char *argv[20];
        int n = 0;
        argv[n++] = (char *)cc_name();
        argv[n++] = (char *)opt;
        const char *native = getenv("TANDEM_NATIVE");
        if (native && *native && *native != '0') {
            argv[n++] = (char *)"-march=native";
            argv[n++] = (char *)"-ffp-contract=off";
            argv[n++] = (char *)"-funroll-loops";
            argv[n++] = (char *)"-mllvm";
            argv[n++] = (char *)"-unroll-runtime";
            argv[n++] = (char *)"-mllvm";
            argv[n++] = (char *)"-unroll-count=2";
        }
        if (debug) argv[n++] = (char *)"-g";
        argv[n++] = (char *)"-c";
        argv[n++] = ir_paths[i];
        argv[n++] = (char *)"-o";
        argv[n++] = obj_paths[i];
        argv[n] = NULL;
        pids[i] = spawn(argv);
    }
    int status = 0;
    for (int i = 0; i < parts; i++) {
        int rc = reap(pids[i]);
        if (rc != 0 && status == 0) status = rc;
    }

    if (status == 0) {
        // Room for the driver, the objects, the link flag and the libraries.
        char *argv[160];
        int n = 0;
        argv[n++] = (char *)cc_name();
        const char *ld = ld_flag();
        if (ld) argv[n++] = (char *)ld;
        for (int i = 0; i < parts && n < 60; i++) argv[n++] = obj_paths[i];
        // The runtime is already inside the merged module, so its objects
        // are only linked when the merge did not happen.
        if (!rt_ir)
            for (int i = 0; objs[i] && n < 62; i++) argv[n++] = objs[i];
        // The Tandem runtime port objects are linked on every path: some C
        // runtime functions call their exported Tandem implementations.
        char *tdm_joined = runtime_tdm_objects();
        char *tdm_objs[RUNTIME_MAX_FILES];
        split_paths(tdm_joined, tdm_objs, RUNTIME_MAX_FILES - 1);
        for (int i = 0; tdm_objs[i] && n < 72; i++) argv[n++] = tdm_objs[i];
        argv[n++] = (char *)"-o";
        argv[n++] = (char *)out_path;
        // The objects already carry the DWARF; -g is repeated here so the
        // linker keeps it instead of dropping debug sections.
        if (debug) argv[n++] = (char *)"-g";
        argv[n++] = (char *)"-pthread";
        argv[n++] = (char *)"-lm";
#ifndef __APPLE__
        argv[n++] = (char *)"-ldl";
        // A dynamically loaded library takes its allocator, its collector and
        // every runtime call from the program that loaded it (see
        // docs/dynamic-libraries.md), so the program has to export them. On
        // Darwin an executable's symbols are visible to a plugin by default.
        argv[n++] = (char *)"-Wl,--export-dynamic";
#endif
        if (have_sqlite()) argv[n++] = (char *)"-lsqlite3";
        // `extern "name"` declarations become -l<name>, one per library, and
        // every --lib-path a -L plus an rpath entry, so a binary that links
        // against a library outside the default search path still runs where
        // it was built instead of depending on LD_LIBRARY_PATH.
        const Program *prog = analyzed.prog;
        for (int i = 0; i < cli_lib_dirs.len && n < 144; i++) {
            argv[n++] = str_fmt("-L%s", cli_lib_dirs.data[i]);
            argv[n++] = str_fmt("-Wl,-rpath,%s", cli_lib_dirs.data[i]);
        }
        for (int i = 0; i < prog->libDirs.len && n < 148; i++) {
            argv[n++] = str_fmt("-L%s", prog->libDirs.data[i]);
            argv[n++] = str_fmt("-Wl,-rpath,%s", prog->libDirs.data[i]);
        }
        for (int i = 0; i < prog->externLibs.len && n < 152; i++)
            argv[n++] = str_fmt("-l%s", prog->externLibs.data[i]);
        // `--lib`: a bare name is -l<name>, a path is the archive or shared
        // object itself, so a static library is named by its file.
        for (int i = 0; i < cli_libs.len && n < 157; i++) {
            const char *item = cli_libs.data[i];
            argv[n++] = strchr(item, '/') ? (char *)item : str_fmt("-l%s", item);
        }
        if (have_zstd()) argv[n++] = (char *)"-lzstd";
        if (have_lzma()) argv[n++] = (char *)"-llzma";
        argv[n] = NULL;
        status = run(argv);
    }

#ifdef __APPLE__
    // Darwin's linker keeps a debug map in the executable and leaves the
    // DWARF in the object files; dsymutil collects it into <out>.dSYM, which
    // is what lldb reads.
    if (debug && status == 0) {
        char *dsym = str_fmt("%s.dSYM", out_path);
        char *argv[] = {(char *)"dsymutil", out_path, (char *)"-o", dsym, NULL};
        if (run(argv) != 0)
            fprintf(stderr, "tandem: warning: dsymutil could not write %s\n", dsym);
    }
#endif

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

// ---- wasm32-wasip1 target ------------------------------------------------
//
// The playground compiles with `tandem wasm`: the same IR the native build
// emits, retargeted to wasm32-wasip1 and linked against the ported runtime
// subset with clang and the wasi-libc sysroot. The browser only ever sees the
// finished module, so no clang or LLVM needs to run inside it.

static const char *const WASM_RUNTIME_SOURCES[] = {
    "core.c", "builtins.c", "objects.c", "regex.c", "unicode.c",
    "path.c", "guard.c", "toon.c", "jsonstream.c", "jsonwrite.c", "coro.c", "wasm.c", NULL
};

// The alloc tier's wasm runtime leaves out the std host surfaces. wasm.c
// stubs the remaining host hooks and the unreferenced sections are dropped
// when the module is linked.
static const char *const WASM_ALLOC_SOURCES[] = {
    "core.c", "builtins.c", "objects.c", "regex.c", "unicode.c",
    "guard.c", "coro.c", "wasm.c", NULL
};

static uint64_t wasm_fnv(uint64_t h, const void *data, size_t n) {
    const unsigned char *p = (const unsigned char *)data;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void retarget_ir_for_wasm(Buf *ir) {
    const char *needle = "target triple = \"";
    char *s = ir->data;
    if (!s) return;
    char *p = strstr(s, needle);
    if (!p) return;
    char *line_end = strchr(p, '\n');
    if (!line_end) return;
    static const char replacement[] = "target triple = \"wasm32-unknown-wasip1\"";
    Buf out;
    buf_init(&out);
    buf_add(&out, s, (size_t)(p - s));
    buf_str(&out, replacement);
    size_t tail_start = (size_t)(line_end - s);
    buf_add(&out, s + tail_start, ir->len - tail_start);
    free(ir->data);
    *ir = out;
}

static const char *wasm_sysroot(void) {
    const char *env = getenv("TANDEM_WASI_SYSROOT");
    if (env && *env) return env;
    const char *home = getenv("HOME");
    if (home && *home) return str_fmt("%s/.local/opt/wasi/wasi-sysroot-35.0+m", home);
    return "/usr/share/wasi-sysroot";
}

static const char *wasm_resource_dir(void) {
    const char *env = getenv("TANDEM_WASI_RESOURCE_DIR");
    return env && *env ? env : NULL;
}

int build_wasm(const char *path, const char *out_path, const char *opt, bool keep) {
    if (build_backend() == 1) {
        fprintf(stderr, "tandem: the own backend does not support the wasm target yet\n");
        return 1;
    }
    (void)opt;
    const char *sysroot = wasm_sysroot();
    const char *res = wasm_resource_dir();
    const char *dir = runtime_dir();
    if (access(sysroot, R_OK) != 0) {
        fprintf(stderr, "tandem: cannot find the WASI sysroot at %s; set TANDEM_WASI_SYSROOT\n", sysroot);
        return 1;
    }

    extern bool g_wasm_target;
    Buf ir;
    buf_init(&ir);
    g_wasm_target = true;
    compile_to_ir(path, &ir);
    g_wasm_target = false;
    int tier = g_last_compile_tier;
    retarget_ir_for_wasm(&ir);
    if (tier == TIER_CORE) {
        // wasi-libc's crt calls a weak __main_void, which the C driver emits
        // alongside a C main but not when clang compiles hand-written IR.
        buf_str(&ir, "\ndefine weak i32 @__main_void() {\nentry:\n"
                     "  %r = call i32 @main()\n  ret i32 %r\n}\n");
    }
    char *ir_path = str_fmt("%s.ll", out_path);
    write_file(ir_path, ir.data ? ir.data : "", ir.len);
    free(ir.data);
    char *prog_obj = str_fmt("%s.o", out_path);

    int status = 0;
    {
        char *argv[24];
        int n = 0;
        argv[n++] = (char *)cc_name();
        argv[n++] = (char *)"--target=wasm32-wasip1";
        argv[n++] = str_fmt("--sysroot=%s", sysroot);
        if (res) argv[n++] = str_fmt("-resource-dir=%s", res);
        argv[n++] = (char *)"-O0"; // see the runtime -O0 note below
        argv[n++] = (char *)"-c";
        argv[n++] = ir_path;
        argv[n++] = (char *)"-o";
        argv[n++] = prog_obj;
        argv[n] = NULL;
        status = run(argv);
    }

    // A core-tier module is its own IR: no runtime objects, no arena, and no
    // runtime libraries on the link line. The wasi sysroot only supplies the
    // _start shim that runs main and calls proc_exit.
    char *objs[RUNTIME_MAX_FILES];
    int nobjs = 0;
    if (status == 0 && tier != TIER_CORE) {
        bool alloc = tier == TIER_ALLOC;
        const char *const *sources = alloc ? WASM_ALLOC_SOURCES : WASM_RUNTIME_SOURCES;
        char *root = cache_root();
        mkdir_p(root);
        for (int i = 0; sources[i]; i++) {
            const char *name = sources[i];
            size_t len = 0;
            char *text = read_whole(str_fmt("%s/%s", dir, name), &len);
            if (!text) {
                fprintf(stderr, "tandem: cannot read runtime/%s\n", name);
                status = 1;
                break;
            }
            uint64_t h = 1469598103934665603ULL;
            h = wasm_fnv(h, alloc ? "wasm-alloc-v1" : "wasm-runtime-v1",
                         strlen(alloc ? "wasm-alloc-v1" : "wasm-runtime-v1"));
            h = wasm_fnv(h, name, strlen(name));
            h = wasm_fnv(h, text, len);
            h = wasm_fnv(h, sysroot, strlen(sysroot));
            free(text);
            char *obj = str_fmt("%s/wasm-%.*s-%016" PRIx64 ".o", root,
                                (int)(strlen(name) - 2), name, h);
            objs[nobjs++] = obj;
            if (access(obj, F_OK) == 0) continue;
            char *src = str_fmt("%s/%s", dir, name);
            char *tmp = str_fmt("%s.%d", obj, (int)getpid());
            char *argv[28];
            int n = 0;
            argv[n++] = (char *)cc_name();
            argv[n++] = (char *)"--target=wasm32-wasip1";
            argv[n++] = str_fmt("--sysroot=%s", sysroot);
            if (res) argv[n++] = str_fmt("-resource-dir=%s", res);
            // -O0 keeps every live Value in a stack slot in linear memory, where
            // the conservative collector's stack scan can see it. At -O1 the
            // value lives in a wasm local that is not in memory at all.
            argv[n++] = (char *)"-O0";
            argv[n++] = (char *)"-c";
            argv[n++] = (char *)"-fno-strict-aliasing";
            argv[n++] = (char *)"-D_WASI_EMULATED_MMAN";
            if (alloc) {
                argv[n++] = (char *)"-DTANDEM_ALLOC_TIER";
                argv[n++] = (char *)"-ffunction-sections";
                argv[n++] = (char *)"-fdata-sections";
            }
            argv[n++] = (char *)"-I";
            argv[n++] = (char *)dir;
            argv[n++] = src;
            argv[n++] = (char *)"-o";
            argv[n++] = tmp;
            argv[n] = NULL;
            if (run(argv) != 0) {
                unlink(tmp);
                fprintf(stderr, "tandem: failed to compile runtime/%s for wasm32\n", name);
                status = 1;
                break;
            }
            if (rename(tmp, obj) != 0) {
                unlink(tmp);
                fprintf(stderr, "tandem: cannot cache runtime/%s for wasm32\n", name);
                status = 1;
                break;
            }
        }
        objs[nobjs] = NULL;
    }

    if (status == 0) {
        char *argv[64];
        int n = 0;
        argv[n++] = (char *)cc_name();
        argv[n++] = (char *)"--target=wasm32-wasip1";
        argv[n++] = str_fmt("--sysroot=%s", sysroot);
        if (res) argv[n++] = str_fmt("-resource-dir=%s", res);
        argv[n++] = (char *)"-O0";
        argv[n++] = prog_obj;
        for (int i = 0; i < nobjs && n < 56; i++) argv[n++] = objs[i];
        argv[n++] = (char *)"-o";
        argv[n++] = (char *)out_path;
        // The unoptimised runtime uses larger frames; the wasm-ld default
        // stack is 64 KiB, which overflows before a program starts.
        argv[n++] = (char *)"-Wl,-z,stack-size=1048576";
        if (tier == TIER_ALLOC) argv[n++] = (char *)"-Wl,--gc-sections";
        if (tier != TIER_CORE) {
            argv[n++] = (char *)"-lm";
            argv[n++] = (char *)"-lwasi-emulated-mman";
        }
        argv[n] = NULL;
        status = run(argv);
    }
    if (!keep) unlink(ir_path);
    unlink(prog_obj);
    return status;
}

// The fast tier: the same build with the runtime linked from its cached
// objects instead of merged IR, for the REPL and for `tandem run`.
int build_fast(const char *path, const char *out_path, const char *opt) {
    fast_build = true;
    int status = build(path, out_path, opt, false, false);
    fast_build = false;
    return status;
}

// Print the assembly clang would produce for `path`.
int emit_assembly(const char *path, const char *opt, Buf *out) {
    if (build_backend() == 1) {
        fprintf(stderr, "tandem: the own backend does not support this assembly listing yet\n");
        return 1;
    }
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
        const char *llc = toolchain_prog("llc");
        char *argv[] = {(char *)(llc ? llc : "llc"), (char *)opt, (char *)"-o", (char *)"-", ir_path,
                        NULL};
        toolchain_child_env(argv[0]);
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

// The content hash a binary built from `path` is cached under: every source the
// program is made of, the flags that shape the binary, what the compiler says
// it is, and the compiler's own bytes. An entry is only served to the compiler
// that would have produced it, so a rebuilt or upgraded compiler starts cold.
// `fast` marks the runtime-from-objects build `run` uses, which is a different
// binary from the merged-IR one `build` makes. Returns false when the program
// has syntax errors: those have been reported and `build` reports them the way
// it always has.
static bool program_cache_key(const char *path, const char *opt, bool debug, bool fast,
                              uint64_t *out) {
    uint64_t h = 1469598103934665603ULL;
    hash_bytes(&h, "tandem-program-v2", 17);
    hash_bytes(&h, TANDEM_VERSION, strlen(TANDEM_VERSION));
    char exe[PATH_MAX];
    if (tandem_exe_path(exe, sizeof exe)) {
        size_t len = 0;
        char *text = read_whole(exe, &len);
        if (text) {
            hash_bytes(&h, text, len);
            free(text);
        }
    }
    hash_bytes(&h, opt, strlen(opt));
    if (debug) hash_bytes(&h, "-g", 2);
    if (fast) hash_bytes(&h, "fast", 4);
    hash_bytes(&h, cc_name(), strlen(cc_name()));
    hash_bytes(&h, runtime_dir(), strlen(runtime_dir()));
    // The runtime sources are linked into every program, so a runtime edit
    // changes the binary this key names. Hashing the directory alone let a
    // cached program outlive a changed runtime C file.
    for (int i = 0; RUNTIME_SOURCES[i]; i++) {
        size_t len = 0;
        char *text = read_whole(str_fmt("%s/%s", runtime_dir(), RUNTIME_SOURCES[i]), &len);
        if (!text) { free(text); return false; }
        hash_bytes(&h, RUNTIME_SOURCES[i], strlen(RUNTIME_SOURCES[i]));
        hash_bytes(&h, text, len);
        free(text);
    }
    for (int i = 0; RUNTIME_HEADERS[i]; i++) {
        size_t len = 0;
        char *text = read_whole(str_fmt("%s/%s", runtime_dir(), RUNTIME_HEADERS[i]), &len);
        if (!text) { free(text); return false; }
        hash_bytes(&h, RUNTIME_HEADERS[i], strlen(RUNTIME_HEADERS[i]));
        hash_bytes(&h, text, len);
        free(text);
    }
    for (int i = 0; RUNTIME_TDM_MODULES[i]; i++) {
        size_t len = 0;
        char *text = read_whole(
            str_fmt("%s/tdm/%s.tdm", runtime_dir(), RUNTIME_TDM_MODULES[i]), &len);
        if (text) {
            hash_bytes(&h, RUNTIME_TDM_MODULES[i], strlen(RUNTIME_TDM_MODULES[i]));
            hash_bytes(&h, text, len);
            free(text);
        }
    }
    for (int i = 0; i < cli_libs.len; i++) {
        hash_bytes(&h, "lib:", 4);
        hash_bytes(&h, cli_libs.data[i], strlen(cli_libs.data[i]));
    }
    for (int i = 0; i < cli_lib_dirs.len; i++) {
        hash_bytes(&h, "libpath:", 8);
        hash_bytes(&h, cli_lib_dirs.data[i], strlen(cli_lib_dirs.data[i]));
    }
    Program prog;
    memset(&prog, 0, sizeof prog);
    g_err_file = path;
    Module *mm = module_load(&prog, path, NULL, 0, 0);
    if (g_parse_errors > 0) return false;
    int tier = effective_tier(mm);
    hash_bytes(&h, "tier:", 5);
    hash_bytes(&h, &tier, sizeof tier);
    for (int i = 0; i < prog.modules.len; i++) {
        Module *m = prog.modules.data[i];
        hash_bytes(&h, "src:", 4);
        hash_bytes(&h, m->path, strlen(m->path));
        hash_bytes(&h, m->source, strlen(m->source));
    }
    *out = h;
    return true;
}

// Copy a file byte for byte and make the copy executable. Returns 0 when the
// copy was written in full.
static int install_executable(const char *from, const char *to) {
    size_t len = 0;
    char *data = read_whole(from, &len);
    if (!data) return -1;
    char *tmp = str_fmt("%s.%d", to, (int)getpid());
    write_file(tmp, data, len);
    free(data);
    chmod(tmp, 0755);
    if (rename(tmp, to) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

// Compile and run. A binary whose content key is already in the cache is run
// as it is; otherwise the program is built in a temporary directory, the
// directory is published into the cache when the build succeeded, and it is
// removed. The program's exit status is returned.
int run_source(const char *path, const char *opt, bool keep, bool debug, int prog_argc,
               char **prog_argv) {
    // The program's arguments are its own from the first one on, and the
    // binary takes argv[0], exactly as it would when run by hand.
    char **child = calloc((size_t)prog_argc + 2, sizeof(char *));
    if (!child) fatal_error("out of memory");
    for (int i = 0; i < prog_argc; i++) child[i + 1] = prog_argv[i];

    uint64_t key = 0;
    char *pubdir = NULL;
    char *pub_bin = NULL;
    if (build_backend() != 1 && !g_tiny && !keep &&
        program_cache_key(path, opt, debug, true, &key)) {
        char *root = cache_root();
        mkdir_p(root);
        pubdir = str_fmt("%s/run-%016" PRIx64, root, key);
        pub_bin = str_fmt("%s/prog", pubdir);
        if (access(pub_bin, X_OK) == 0) {
            child[0] = pub_bin;
            int status = run(child);
            free(child);
            return status;
        }
        // An existing directory under this key holds nothing runnable yet (a
        // build that failed or a concurrent one in flight): publish over it,
        // and fall back to running from the scratch directory if that fails.
        if (mkdir(pubdir, 0755) != 0 && errno != EEXIST) pubdir = NULL;
    }

    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    char *dir = pubdir ? str_fmt("%s/run-%016" PRIx64 "-XXXXXX", cache_root(), key)
                       : str_fmt("%s/tandem-XXXXXX", tmp);
    // Same filesystem as the cache entry, so publishing is a rename.
    if (!mkdtemp(dir)) {
        pubdir = NULL;
        dir = str_fmt("%s/tandem-XXXXXX", tmp);
        if (!mkdtemp(dir)) fatal_error("cannot create a temporary directory: %s", strerror(errno));
    }
    char *binary = str_fmt("%s/prog", dir);
    fast_build = true;
    int status = build(path, binary, opt, keep, debug);
    fast_build = false;
    if (status == 0 && pubdir && rename(dir, pubdir) == 0) {
        child[0] = pub_bin;
        status = run(child);
        free(child);
        return status;
    }
    if (status == 0) {
        child[0] = binary;
        status = run(child);
    }
    // Remove the binary and anything it left next to it.
    unlink(binary);
    unlink(str_fmt("%s.ll", binary));
    rmdir(dir);
    free(child);
    return status;
}

// Build `path` into `out_path`, from the cache when this exact build is already
// there. The entry holds the finished binary under the same key `run` uses minus
// the fast tier, so a rebuild of the compiler, a changed source, or a changed
// flag set is a different key. A copy of the cached binary goes to `out_path`;
// the caller's path is never a cache entry itself, so writing over or removing
// the output cannot damage the cache. `--keep` asks for the intermediate IR and
// object files beside the output, which a cached build does not have, so it
// always compiles. Returns the clang status.
int build_cached(const char *path, const char *out_path, const char *opt, bool keep, bool debug) {
    uint64_t key = 0;
    if (build_backend() == 1 || g_tiny || keep ||
        !program_cache_key(path, opt, debug, false, &key))
        return build(path, out_path, opt, keep, debug);
    char *root = cache_root();
    mkdir_p(root);
    char *entry = str_fmt("%s/build-%016" PRIx64, root, key);
    char *cached = str_fmt("%s/prog", entry);
    if (access(cached, X_OK) == 0 && install_executable(cached, out_path) == 0) return 0;

    // Built beside its entry so publishing is a rename, and away from the
    // output path so a failed build leaves neither intermediates nor a binary.
    char *dir = str_fmt("%s/build-%016" PRIx64 "-XXXXXX", root, key);
    if (!mkdtemp(dir)) {
        const char *tmp = getenv("TMPDIR");
        if (!tmp || !*tmp) tmp = "/tmp";
        dir = str_fmt("%s/tandem-XXXXXX", tmp);
        if (!mkdtemp(dir)) fatal_error("cannot create a temporary directory: %s", strerror(errno));
    }
    char *binary = str_fmt("%s/prog", dir);
    int status = build(path, binary, opt, keep, debug);
    if (status == 0) {
        unlink(str_fmt("%s.ll", binary));
        unlink(str_fmt("%s.o", binary));
        if (rename(dir, entry) == 0)
            status = install_executable(cached, out_path);
        else
            status = install_executable(binary, out_path);
    }
    unlink(binary);
    unlink(str_fmt("%s.ll", binary));
    unlink(str_fmt("%s.o", binary));
    rmdir(dir);
    return status;
}
