// `tandem update`: put a release build in place of this install.
//
//   tandem update                  the latest release
//   tandem update --check          installed and latest; exit 1 when they differ
//   tandem update --version 4.13.0 a release other than the latest
//   tandem update --dry-run        print the plan, download nothing, write nothing
//   tandem update --force          reinstall even when the install is current
//
// An install is the compiler and the runtime sources beside it:
//
//   <prefix>/lib/tandem/tandem     the compiler
//   <prefix>/lib/tandem/runtime    the sources it compiles on first use
//   <prefix>/bin/tandem            a launcher that sets TANDEM_RUNTIME
//
// which is the layout install.sh writes. The compiler finds that directory from
// its own path, so an install moved wholesale still updates in place.
//
// Nothing is written over an install until the archive has been hashed against
// the SHA256SUMS of that same release and the staged compiler has answered
// `tandem version` with the version that was asked for. The swap then keeps the
// previous binary at `<binary>.old`, and a journal in the install directory
// makes an update that died half way repairable by the next run rather than a
// half-install that compiles nothing.

#include "tandemc.h"
#include "version.h"

#include <dirent.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

// Where releases come from. A mirror or a test fixture can stand in for GitHub
// by setting TANDEM_UPDATE_SITE; a `file://` site is read with no http client at
// all, and names its latest release in `<site>/latest`.
#define DEFAULT_SITE "https://github.com/Unanimous-Inc/tandem"
#define DEFAULT_API "https://api.github.com/repos/Unanimous-Inc/tandem/releases/latest"

// The release archives are named for the machine they run on, the same three
// the release workflow builds and install.sh names.
#if defined(__linux__) && defined(__x86_64__)
#define TARGET "linux-x86_64"
#elif defined(__APPLE__) && defined(__aarch64__)
#define TARGET "macos-arm64"
#elif defined(__APPLE__) && defined(__x86_64__)
#define TARGET "macos-x86_64"
#else
#define TARGET NULL
#endif

static void fail(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));

static void fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "tandem update: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

// ---- small string and path helpers ---------------------------------------

static bool starts_with(const char *s, const char *prefix) {
    size_t n = strlen(prefix);
    return strncmp(s, prefix, n) == 0;
}

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = 0;
    return s;
}

// The directory part of a path, without a trailing slash. "/a/b" -> "/a",
// "/b" -> "/", "b" -> ".".
static char *dir_of(const char *path) {
    const char *slash = strrchr(path, '/');
    if (!slash) return arena_strdup(".");
    if (slash == path) return arena_strdup("/");
    return arena_strndup(path, (size_t)(slash - path));
}

static char *join(const char *a, const char *b) { return str_fmt("%s/%s", a, b); }

static bool file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static bool is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool path_inside(const char *path, const char *prefix) {
    size_t n = strlen(prefix);
    return n > 0 && strncmp(path, prefix, n) == 0 && (path[n] == '/' || path[n] == 0);
}

static bool same_file(const char *a, const char *b) {
    struct stat sa, sb;
    if (stat(a, &sa) != 0 || stat(b, &sb) != 0) return false;
    return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

// mkdir -p, mode 0755.
static bool mkpath(const char *path) {
    char *copy = arena_strdup(path);
    for (char *p = copy + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(copy, 0755) != 0 && errno != EEXIST) return false;
        *p = '/';
    }
    if (mkdir(copy, 0755) != 0 && errno != EEXIST) return false;
    return is_dir(copy);
}

// Reads a whole file. NULL when it cannot be read.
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

// rm -rf, used on our own staging directories and on a runtime tree we are
// about to replace.
static bool remove_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) return unlink(path) == 0;
    DIR *d = opendir(path);
    if (!d) return false;
    struct dirent *e;
    bool ok = true;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        char *child = join(path, e->d_name);
        if (!remove_tree(child)) ok = false;
    }
    closedir(d);
    return rmdir(path) == 0 && ok;
}

// Returns the path of the running binary. Linux and macOS answer it for us; for
// anything else argv[0] resolved against the working directory is what there is.
static char *self_path(const char *argv0) {
#if defined(__linux__)
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n > 0) {
        buf[n] = 0;
        return arena_strdup(buf);
    }
#elif defined(__APPLE__)
    char buf[PATH_MAX];
    uint32_t size = (uint32_t)sizeof buf;
    if (_NSGetExecutablePath(buf, &size) == 0) {
        char resolved[PATH_MAX];
        if (realpath(buf, resolved)) return arena_strdup(resolved);
        return arena_strdup(buf);
    }
#endif
    char resolved[PATH_MAX];
    if (argv0 && realpath(argv0, resolved)) return arena_strdup(resolved);
    if (argv0 && strchr(argv0, '/')) return arena_strdup(argv0);
    fail("cannot tell where this compiler is installed (argv[0] is '%s'); run it by its full path",
         argv0 ? argv0 : "");
}

// ---- running a child process ---------------------------------------------

// Runs argv to completion with stdout sent to `out` (NULL means inherit) and
// stderr left alone, unless `quiet` asks for it to be dropped: the package
// manager probes are questions, and `pacman -Qo` answering "no package owns
// this" on stderr is not something a person updating tandem should have to read.
// Returns the child's exit status, or -1 when it could not be started.
static int run_full(char *const argv[], const char *out, bool quiet) {
    int saved = -1;
    if (out) {
        saved = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (saved < 0) return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        if (saved >= 0) close(saved);
        return -1;
    }
    if (pid == 0) {
        if (saved >= 0) {
            if (dup2(saved, STDOUT_FILENO) < 0) _exit(127);
            close(saved);
        }
        if (quiet) {
            int dn = open("/dev/null", O_WRONLY);
            if (dn >= 0) {
                dup2(dn, STDERR_FILENO);
                close(dn);
            }
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    if (saved >= 0) close(saved);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

static int run(char *const argv[], const char *out) { return run_full(argv, out, false); }

static int run_quiet(char *const argv[], const char *out) { return run_full(argv, out, true); }

static bool have_on_path(const char *name) {
    const char *path = getenv("PATH");
    if (!path) return false;
    char *copy = arena_strdup(path);
    bool found = false;
    for (char *p = copy; p && *p && !found;) {
        char *colon = strchr(p, ':');
        if (colon) *colon = 0;
        if (*p && file_exists(join(p, name))) found = true;
        p = colon ? colon + 1 : NULL;
    }
    return found;
}

// ---- fetching -------------------------------------------------------------

// Copies a file:// URL, which is how a mirror directory and the tests stand in
// for GitHub. No http client is involved, so this path works with no network.
static bool fetch_file(const char *url, const char *dest) {
    const char *path = url + strlen("file://");
    FILE *in = fopen(path, "rb");
    if (!in) return false;
    FILE *out = fopen(dest, "wb");
    if (!out) {
        fclose(in);
        return false;
    }
    char buf[65536];
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            ok = false;
            break;
        }
    }
    if (ferror(in)) ok = false;
    fclose(in);
    if (fclose(out) != 0) ok = false;
    if (!ok) unlink(dest);
    return ok;
}

// Downloads a URL to a file. curl first, wget second, both with a socket timeout
// so a dead link fails instead of hanging an update forever; `max_time` is the
// whole transfer's budget, a short one for the API and the checksums and a long
// one for the archive.
static bool fetch_to_timeout(const char *url, const char *dest, int max_time) {
    if (starts_with(url, "file://")) return fetch_file(url, dest);
    if (have_on_path("curl")) {
        char *argv[] = {"curl",          "-fsSL",   "--connect-timeout", "15",
                        "--max-time",    str_fmt("%d", max_time), "--retry", "2",
                        "--retry-delay", "1",       "-H",
                        "User-Agent: tandem-update", "-o", (char *)dest,
                        (char *)url,     NULL};
        return run(argv, NULL) == 0;
    }
    if (have_on_path("wget")) {
        char *timeout = str_fmt("--timeout=%d", max_time);
        char *argv[] = {"wget", "-q", "--tries=2", timeout, "-O", (char *)dest, (char *)url,
                        NULL};
        return run(argv, NULL) == 0;
    }
    fail("this needs curl or wget to download a release, and neither is on PATH");
}

static bool fetch_to(const char *url, const char *dest) {
    return fetch_to_timeout(url, dest, 600);
}

// The body of a small URL: the releases API answers JSON, a mirror answers a
// version line.
static char *fetch_text(const char *url) {
    char tmpl[] = "/tmp/tandem-update-text.XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) return NULL;
    close(fd);
    char *body = NULL;
    // The API and a mirror's `latest` line answer in a moment or not at all; a
    // short budget is what keeps an offline box from sitting on a socket.
    if (fetch_to_timeout(url, tmpl, 30)) body = read_file(tmpl);
    unlink(tmpl);
    return body;
}

// ---- sha256 ---------------------------------------------------------------
//
// Implemented here rather than shelled out to: a verifier that depends on which
// of sha256sum/shasum/openssl happens to be installed is a verifier that can
// silently not run, and the one thing this command must never do is install an
// archive it did not hash.

typedef struct {
    uint32_t h[8];
    uint64_t total;
    unsigned char block[64];
    size_t fill;
} Sha256;

static const uint32_t sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u};

static uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(Sha256 *s, const unsigned char *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3];
    uint32_t e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t s1 = ror(e, 6) ^ ror(e, 11) ^ ror(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + s1 + ch + sha256_k[i] + w[i];
        uint32_t s0 = ror(a, 2) ^ ror(a, 13) ^ ror(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    s->h[0] += a;
    s->h[1] += b;
    s->h[2] += c;
    s->h[3] += d;
    s->h[4] += e;
    s->h[5] += f;
    s->h[6] += g;
    s->h[7] += h;
}

static void sha256_init(Sha256 *s) {
    static const uint32_t iv[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                   0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    memcpy(s->h, iv, sizeof iv);
    s->total = 0;
    s->fill = 0;
}

static void sha256_update(Sha256 *s, const unsigned char *data, size_t len) {
    s->total += len;
    while (len > 0) {
        size_t take = 64 - s->fill;
        if (take > len) take = len;
        memcpy(s->block + s->fill, data, take);
        s->fill += take;
        data += take;
        len -= take;
        if (s->fill == 64) {
            sha256_block(s, s->block);
            s->fill = 0;
        }
    }
}

static void sha256_final(Sha256 *s, char out[65]) {
    uint64_t bits = s->total * 8;
    unsigned char pad = 0x80;
    sha256_update(s, &pad, 1);
    unsigned char zero = 0;
    while (s->fill != 56) sha256_update(s, &zero, 1);
    unsigned char len[8];
    for (int i = 0; i < 8; i++) len[i] = (unsigned char)(bits >> (56 - i * 8));
    sha256_update(s, len, 8);
    for (int i = 0; i < 8; i++) sprintf(out + i * 8, "%08x", s->h[i]);
    out[64] = 0;
}

// The sha256 of a file as 64 lowercase hex characters.
static char *sha256_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    Sha256 s;
    sha256_init(&s);
    unsigned char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sha256_update(&s, buf, n);
    bool bad = ferror(f) != 0;
    fclose(f);
    if (bad) return NULL;
    char *hex = (char *)arena_alloc(65);
    sha256_final(&s, hex);
    return hex;
}

// ---- versions -------------------------------------------------------------

static void parse_version(const char *v, int out[3], const char **pre) {
    if (v && (v[0] == 'v' || v[0] == 'V')) v++;
    out[0] = out[1] = out[2] = 0;
    if (pre) *pre = "";
    if (!v) return;
    int part = 0;
    const char *p = v;
    while (*p && part < 3) {
        if (!isdigit((unsigned char)*p)) break;
        long n = 0;
        while (isdigit((unsigned char)*p)) n = n * 10 + (*p++ - '0');
        out[part++] = (int)n;
        if (*p == '.') {
            p++;
            continue;
        }
        break;
    }
    if (pre && *p == '-') *pre = p + 1;
}

// -1, 0 or 1, the way a version triple is ordered. A `-SNAPSHOT` suffix sorts
// below the plain release of the same triple, which is the ordering the release
// workflow gives pre-releases.
static int version_cmp(const char *a, const char *b) {
    int av[3], bv[3];
    const char *ap, *bp;
    parse_version(a, av, &ap);
    parse_version(b, bv, &bp);
    for (int i = 0; i < 3; i++) {
        if (av[i] != bv[i]) return av[i] < bv[i] ? -1 : 1;
    }
    bool apre = *ap != 0, bpre = *bp != 0;
    if (apre != bpre) return apre ? -1 : 1;
    if (apre && bpre) {
        int n = strcmp(ap, bp);
        return n < 0 ? -1 : n > 0 ? 1 : 0;
    }
    return 0;
}

// A version we are willing to build a URL out of: digits and dots, optionally
// with a -SUFFIX. Anything else is refused before it reaches a path.
static bool version_ok(const char *v) {
    if (!v || !*v) return false;
    if (v[0] == 'v' || v[0] == 'V') v++;
    if (!isdigit((unsigned char)v[0])) return false;
    int dots = 0;
    for (const char *p = v; *p; p++) {
        if (*p == '.') {
            dots++;
            continue;
        }
        if (*p == '-' || isalnum((unsigned char)*p)) continue;
        return false;
    }
    return dots == 2;
}

// The version part of ".../tag/v4.12.0", or NULL.
static char *tag_from_url(const char *url) {
    const char *tag = strstr(url, "/tag/v");
    if (!tag) return NULL;
    const char *v = tag + strlen("/tag/v");
    size_t n = strcspn(v, "/?#\r\n");
    if (n == 0) return NULL;
    return arena_strndup(v, n);
}

// The value of "tag_name" in the releases API's JSON.
static char *tag_from_json(const char *json) {
    const char *key = strstr(json, "\"tag_name\"");
    if (!key) return NULL;
    const char *p = strchr(key, ':');
    if (!p) return NULL;
    p = strchr(p, '"');
    if (!p) return NULL;
    const char *start = p + 1;
    const char *end = strchr(start, '"');
    if (!end) return NULL;
    char *raw = arena_strndup(start, (size_t)(end - start));
    if (raw[0] == 'v' || raw[0] == 'V') raw++;
    return raw;
}

static const char *site_url(void) {
    const char *env = getenv("TANDEM_UPDATE_SITE");
    return env && *env ? env : DEFAULT_SITE;
}

static const char *api_url(void) {
    const char *env = getenv("TANDEM_UPDATE_API");
    return env && *env ? env : DEFAULT_API;
}

// The latest version, or NULL when it cannot be worked out. Every attempt prints
// nothing on its own: the caller owns the message, because "offline" and "this
// mirror has no latest" read differently to the person who asked.
static char *latest_version(void) {
    const char *site = site_url();
    // A mirror or the test fixture names its latest release in one file.
    if (starts_with(site, "file://")) {
        char *body = fetch_text(str_fmt("%s/latest", site));
        if (body) {
            char *v = trim(body);
            if (version_ok(v)) return v;
        }
        return NULL;
    }
    // The API is one call and needs no token on a public repository.
    char *body = fetch_text(api_url());
    if (body) {
        char *tag = tag_from_json(body);
        if (tag && version_ok(tag)) return tag;
    }
    // The redirect on /releases/latest names the tag and costs no API quota.
    if (have_on_path("curl")) {
        char tmpl[] = "/tmp/tandem-update-latest.XXXXXX";
        int fd = mkstemp(tmpl);
        if (fd >= 0) {
            close(fd);
            char *from = str_fmt("%s/releases/latest", site);
            char *argv[] = {"curl", "-fsSIL", "-o", "/dev/null", "-w", "%{url_effective}",
                            "--connect-timeout", "15", "--max-time", "60", from, NULL};
            char *tag = NULL;
            if (run(argv, tmpl) == 0) {
                char *effective = read_file(tmpl);
                if (effective) tag = tag_from_url(effective);
            }
            unlink(tmpl);
            if (tag && version_ok(tag)) return tag;
        }
    }
    return NULL;
}

// ---- package managers -----------------------------------------------------

// A compiler that a package manager owns must be updated by that package
// manager: writing over its files leaves the package database describing a
// binary that no longer exists, and the next upgrade silently undoes the update.
// Returns the sentence to refuse with, or NULL when this is an install.sh tree.
static const char *managed_by(const char *self) {
    // An AppImage sets APPDIR to the mount it unpacked itself into, and APPIMAGE
    // to the file the user launched. Both are checked against where this
    // compiler actually is: a shell started from an AppImage passes APPIMAGE on
    // to everything it runs, so the variable alone would refuse to update a
    // perfectly ordinary install.
    const char *appimage = getenv("APPIMAGE");
    const char *appdir = getenv("APPDIR");
    if ((appdir && *appdir && path_inside(self, appdir)) ||
        (appimage && *appimage && same_file(appimage, self)) || strstr(self, "/.mount_"))
        return "this is an AppImage; download the new one from "
               "https://github.com/Unanimous-Inc/tandem/releases and replace the file";
    if (strstr(self, "/Cellar/") || strstr(self, "/homebrew/"))
        return "this tandem was installed by Homebrew; run `brew upgrade tandem`";

    // dpkg records every file it installed under /var/lib/dpkg/info. The file
    // list is checked before running anything, so this stays cheap.
    char *real = arena_strdup(self);
    char *resolved = (char *)arena_alloc(PATH_MAX);
    if (realpath(real, resolved)) real = resolved;
    if (file_exists("/var/lib/dpkg/info/tandem.list")) {
        char *list = read_file("/var/lib/dpkg/info/tandem.list");
        if (list && strstr(list, real))
            return "this tandem was installed by dpkg; run `sudo apt install --only-upgrade tandem`";
    }
    if (have_on_path("pacman")) {
        char *argv[] = {"pacman", "-Qo", real, NULL};
        char tmpl[] = "/tmp/tandem-update-pacman.XXXXXX";
        int fd = mkstemp(tmpl);
        if (fd >= 0) {
            close(fd);
            if (run_quiet(argv, tmpl) == 0) {
                char *out = read_file(tmpl);
                unlink(tmpl);
                if (out && strstr(out, "is owned by")) {
                    if (have_on_path("yay") || have_on_path("paru")) {
                        char *foreign[] = {"pacman", "-Qmq", "tandem", NULL};
                        char ftmpl[] = "/tmp/tandem-update-foreign.XXXXXX";
                        int ffd = mkstemp(ftmpl);
                        bool aur = false;
                        if (ffd >= 0) {
                            close(ffd);
                            aur = run_quiet(foreign, ftmpl) == 0;
                            unlink(ftmpl);
                        }
                        if (aur)
                            return "this tandem is an AUR package; run `yay -Syu tandem` "
                                   "(or `paru -Syu tandem`)";
                        return "this tandem is a pacman package; run `sudo pacman -Syu tandem`";
                    }
                    return "this tandem was installed by pacman; run `sudo pacman -Syu tandem`";
                }
            } else {
                unlink(tmpl);
            }
        }
    }
    return NULL;
}

// ---- the install ----------------------------------------------------------

// What this compiler's own path says about the tree it lives in.
typedef struct {
    char *binary;  // <lib>/tandem
    char *lib;     // <lib>
    char *runtime; // <lib>/runtime
    char *old_bin; // <lib>/tandem.old
    char *old_run; // <lib>/runtime.old
    char *journal; // <lib>/.update-journal
    char *staging; // <lib>/.update-<pid>
} Install;

static Install install_from_self(void) {
    Install in;
    in.binary = self_path(NULL);
    in.lib = dir_of(in.binary);
    in.runtime = join(in.lib, "runtime");
    in.old_bin = str_fmt("%s.old", in.binary);
    in.old_run = join(in.lib, "runtime.old");
    in.journal = join(in.lib, ".update-journal");
    in.staging = str_fmt("%s/.update-%ld", in.lib, (long)getpid());
    return in;
}

// Restores a runtime that an interrupted update moved aside. The compiler is
// never missing: it is replaced by a single rename, so a failed update at worst
// leaves the previous compiler beside a runtime it did not come with.
static void heal(const Install *in) {
    if (!file_exists(in->journal)) return;
    if (is_dir(in->old_run)) {
        if (is_dir(in->runtime)) remove_tree(in->runtime);
        if (rename(in->old_run, in->runtime) == 0)
            say("repaired an interrupted update: restored %s", in->runtime);
        else
            say("note: %s is still present but could not be restored", in->old_run);
    }
    if (file_exists(in->old_bin) && !file_exists(in->binary)) {
        if (rename(in->old_bin, in->binary) == 0)
            say("repaired an interrupted update: restored %s", in->binary);
    }
    unlink(in->journal);
}

static void rollback(const Install *in) {
    if (file_exists(in->old_bin)) {
        // rename over the installed compiler: the file is never absent.
        if (rename(in->old_bin, in->binary) != 0)
            say("note: could not restore %s from %s", in->binary, in->old_bin);
    }
    if (is_dir(in->old_run)) {
        if (is_dir(in->runtime)) remove_tree(in->runtime);
        if (rename(in->old_run, in->runtime) != 0)
            say("note: could not restore %s from %s", in->runtime, in->old_run);
    }
    unlink(in->journal);
}

// Runs `tandem version` on a compiler at `binary` with the runtime sources at
// `runtime`, and reports whether it printed `tandem <version>`. This is the one
// question that distinguishes a working compiler from an archive that merely
// unpacked.
static bool smoke_test(const char *binary, const char *runtime, const char *version) {
    char tmpl[] = "/tmp/tandem-update-smoke.XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) return false;
    close(fd);
    setenv("TANDEM_RUNTIME", runtime, 1);
    char *argv[] = {(char *)binary, "version", NULL};
    int rc = run(argv, tmpl);
    char *text = read_file(tmpl);
    unlink(tmpl);
    if (rc != 0 || !text) {
        fprintf(stderr, "tandem update: %s exited %d when asked for its version\n", binary, rc);
        return false;
    }
    char *line = trim(text);
    char *want = str_fmt("tandem %s", version);
    if (strcmp(line, want) != 0) {
        fprintf(stderr, "tandem update: %s answered '%s', expected '%s'\n", binary, line, want);
        return false;
    }
    return true;
}

// ---- the command ----------------------------------------------------------

static const char *USAGE =
    "Usage: tandem update [options]\n"
    "\n"
    "Installs a release of the compiler over this one, with its runtime sources.\n"
    "The archive is checked against the release's SHA256SUMS first, and the\n"
    "previous compiler is kept as `<binary>.old`.\n"
    "\n"
    "Options\n"
    "  --check           report the installed and latest versions; exit 1 when\n"
    "                    they differ, 2 when the latest cannot be asked for\n"
    "  --version <v>     the release to install, like --version 4.13.0\n"
    "  --dry-run         print the plan; download nothing, write nothing\n"
    "  --force           reinstall even when this install is already current\n"
    "  -h, --help        this message\n"
    "\n"
    "A compiler installed by dpkg, Homebrew, pacman/AUR or an AppImage is\n"
    "refused: those are updated by the package manager that owns them.\n";

// The archive for this machine, or a refusal. The name is a compile-time
// constant, so a build that exists only for Linux cannot be talked into
// downloading a macOS archive.
static const char *target_name(void) {
    if (!TARGET)
        fail("there is no Tandem release for this machine: the releases carry Linux "
             "x86-64, macOS Apple silicon and macOS Intel builds, and nothing else");
    return TARGET;
}

int update_command(int argc, char **argv);

int update_command(int argc, char **argv) {
    bool check = false, dry = false, force = false;
    const char *want = NULL;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            fputs(USAGE, stdout);
            return 0;
        } else if (strcmp(a, "--check") == 0) {
            check = true;
        } else if (strcmp(a, "--dry-run") == 0) {
            dry = true;
        } else if (strcmp(a, "--force") == 0) {
            force = true;
        } else if (strcmp(a, "--version") == 0) {
            if (i + 1 >= argc) fail("--version needs a release name, like --version 4.13.0");
            want = argv[++i];
        } else if (starts_with(a, "--version=")) {
            want = a + strlen("--version=");
        } else if (a[0] == '-') {
            fail("unknown option %s (see `tandem update --help`)", a);
        } else {
            fail("unexpected argument '%s' (see `tandem update --help`)", a);
        }
    }
    if (want && !version_ok(want))
        fail("'%s' is not a release name; it looks like 4.13.0", want);
    if (want && (want[0] == 'v' || want[0] == 'V')) want++;

    // /proc/self/exe and the dyld path answer where this compiler really is, so
    // a launcher, a symlink or a PATH lookup cannot lie about the tree.
    Install in = install_from_self();
    heal(&in);

    const char *current = TANDEM_VERSION;
    const char *refusal = managed_by(in.binary);
    if (refusal) fail("%s", refusal);

    if (!is_dir(in.runtime))
        fail("this compiler has no runtime sources beside it (%s is missing), so it was "
             "built from a source checkout rather than installed from a release; install "
             "with install.sh --prefix <dir> and update from there",
             in.runtime);

    // `--check --version X` compares against the version the caller named, which
    // is the offline form a script uses to ask "is this release different".
    char *latest = NULL;
    if (want) latest = arena_strdup(want);
    if (!latest) {
        latest = latest_version();
        if (!latest) {
            fprintf(stderr,
                    "tandem update: cannot ask %s for the latest release (no network, or the "
                    "host did not answer)\n"
                    "tandem update: the installed tandem %s is unchanged\n",
                    starts_with(site_url(), "file://") ? site_url() : api_url(), current);
            return 2;
        }
    }

    int cmp = version_cmp(latest, current);
    if (check) {
        say("installed     %s", current);
        say("latest        %s", latest);
        if (cmp == 0) {
            say("up to date");
            return 0;
        }
        if (cmp < 0) {
            say("newer than the latest release: nothing to install");
            return 0;
        }
        return 1;
    }
    if (cmp <= 0 && !force) {
        if (cmp == 0)
            say("tandem %s is already the latest release", current);
        else
            say("tandem %s is newer than the latest release %s; nothing to do (--force "
                "reinstalls)",
                current, latest);
        return 0;
    }

    const char *target = target_name();
    char *base = str_fmt("%s/releases/download/v%s", site_url(), latest);
    char *asset = str_fmt("tandem-%s-%s.tar.gz", latest, target);
    char *asset_url = str_fmt("%s/%s", base, asset);
    char *sums_url = str_fmt("%s/SHA256SUMS", base);

    if (dry) {
        say("tandem %s -> %s", current, latest);
        say("  archive:   %s", asset_url);
        say("  checksums: %s", sums_url);
        say("  compiler:  %s", in.binary);
        say("  runtime:   %s", in.runtime);
        say("dry run: nothing downloaded, nothing written");
        return 0;
    }

    // A staging directory inside the install directory: same filesystem, so the
    // swap at the end is a rename rather than a copy that can be cut in half.
    if (!mkpath(in.staging)) fail("cannot create the staging directory %s", in.staging);
    char *archive = join(in.staging, asset);
    char *sums = join(in.staging, "SHA256SUMS");

    say("downloading %s", asset_url);
    if (!fetch_to(asset_url, archive)) {
        remove_tree(in.staging);
        fail("cannot download %s; nothing was changed", asset_url);
    }
    if (!fetch_to(sums_url, sums)) {
        remove_tree(in.staging);
        fail("cannot download %s; a release with no checksums is not installed from here, "
             "and nothing was changed",
             sums_url);
    }

    char *want_hash = NULL;
    char *text = read_file(sums);
    if (!text) {
        remove_tree(in.staging);
        fail("cannot read %s; nothing was changed", sums);
    }
    for (char *line = text; line && *line;) {
        char *next = strchr(line, '\n');
        if (next) *next = 0;
        char *field = trim(line);
        char *space = field;
        while (*space && !isspace((unsigned char)*space)) space++;
        if (*space) {
            *space = 0;
            char *name = trim(space + 1);
            if (*name == '*') name++;
            if (starts_with(name, "./")) name += 2;
            if (strcmp(name, asset) == 0) {
                want_hash = field;
                break;
            }
        }
        line = next ? next + 1 : NULL;
    }
    if (!want_hash || strlen(want_hash) != 64) {
        remove_tree(in.staging);
        fail("SHA256SUMS has no line for %s; refusing to install an archive nothing vouches "
             "for",
             asset);
    }
    char *got_hash = sha256_file(archive);
    if (!got_hash) {
        remove_tree(in.staging);
        fail("cannot read %s back to hash it; nothing was changed", archive);
    }
    if (strcmp(want_hash, got_hash) != 0) {
        remove_tree(in.staging);
        fail("refusing to install %s: it hashes to %s and SHA256SUMS says %s (nothing was "
             "changed)",
             asset, got_hash, want_hash);
    }
    say("verified against SHA256SUMS (%s)", got_hash);

    // Unpack. tar is on every machine this compiler runs on.
    char *unpack = join(in.staging, "unpack");
    if (!mkpath(unpack)) {
        remove_tree(in.staging);
        fail("cannot create %s", unpack);
    }
    char *tar_argv[] = {"tar", "-xzf", archive, "-C", unpack, NULL};
    if (run(tar_argv, NULL) != 0) {
        remove_tree(in.staging);
        fail("cannot unpack %s; the archive is not a usable release and nothing was changed",
             asset);
    }
    // The Linux archive holds bin/tandem, the macOS archives hold tandem.
    char *staged_bin = join(unpack, "bin/tandem");
    if (!file_exists(staged_bin)) staged_bin = join(unpack, "tandem");
    char *staged_run = join(unpack, "runtime");
    if (!file_exists(staged_bin) || !is_dir(staged_run)) {
        remove_tree(in.staging);
        fail("%s holds no compiler and runtime (expected bin/tandem or tandem, and runtime/); "
             "nothing was changed",
             asset);
    }
    if (chmod(staged_bin, 0755) != 0) {
        remove_tree(in.staging);
        fail("cannot make %s executable: %s", staged_bin, strerror(errno));
    }
    // Run it before it is installed: an archive that unpacks but does not answer
    // is not an update, and the installed tree has not been touched yet.
    if (!smoke_test(staged_bin, staged_run, latest)) {
        remove_tree(in.staging);
        fail("the staged compiler did not answer `tandem version` with %s; nothing was "
             "changed",
             latest);
    }

    // Move the staged pieces next to the install so both renames stay inside one
    // filesystem, then swap.
    char *new_bin = join(in.staging, "tandem");
    char *new_run = join(in.staging, "runtime");
    if (rename(staged_bin, new_bin) != 0 || rename(staged_run, new_run) != 0) {
        remove_tree(in.staging);
        fail("cannot move the unpacked release into %s: %s; nothing was changed", in.staging,
             strerror(errno));
    }

    // The journal names what an interrupted run must put back. It is written
    // before anything in the install directory moves.
    FILE *j = fopen(in.journal, "w");
    if (!j) {
        remove_tree(in.staging);
        fail("cannot write %s: %s; nothing was changed", in.journal, strerror(errno));
    }
    fprintf(j, "from %s\nto %s\n", current, latest);
    fflush(j);
    fsync(fileno(j));
    fclose(j);

    // Keep the previous compiler before touching it, so `<binary>.old` is always
    // the compiler that was working a moment ago.
    if (file_exists(in.binary)) {
        char *copy_argv[] = {"cp", "-p", in.binary, in.old_bin, NULL};
        if (run(copy_argv, NULL) != 0) {
            remove_tree(in.staging);
            unlink(in.journal);
            fail("cannot keep the previous compiler at %s; nothing was changed", in.old_bin);
        }
    }

    // Runtime first, compiler second: the compiler's rename is what makes the
    // update real, and the old compiler is never missing from the tree.
    if (is_dir(in.runtime)) {
        if (is_dir(in.old_run)) remove_tree(in.old_run);
        if (rename(in.runtime, in.old_run) != 0) {
            remove_tree(in.staging);
            unlink(in.journal);
            fail("cannot move %s aside: %s; nothing was changed", in.runtime, strerror(errno));
        }
    }
    if (rename(new_run, in.runtime) != 0) {
        if (is_dir(in.old_run)) rename(in.old_run, in.runtime);
        remove_tree(in.staging);
        unlink(in.journal);
        fail("cannot install the new runtime sources: %s; the previous install is unchanged",
             strerror(errno));
    }

    // The fault hook the rollback test drives: the runtime has moved and the
    // compiler has not, which is the one state a crash can leave.
    const char *fault = getenv("TANDEM_UPDATE_FAULT");
    if (fault && strcmp(fault, "mid-swap") == 0) {
        fprintf(stderr, "tandem update: fault injection: stopping between the runtime swap "
                        "and the compiler swap\n");
        _exit(137);
    }

    if (rename(new_bin, in.binary) != 0) {
        rollback(&in);
        remove_tree(in.staging);
        fail("cannot replace %s: %s; rolled back to the previous compiler", in.binary,
             strerror(errno));
    }
    if (chmod(in.binary, 0755) != 0) {
        rollback(&in);
        remove_tree(in.staging);
        fail("cannot make %s executable: %s; rolled back", in.binary, strerror(errno));
    }

    if (!smoke_test(in.binary, in.runtime, latest)) {
        rollback(&in);
        remove_tree(in.staging);
        fail("the installed compiler does not answer `tandem version` with %s; rolled back to "
             "%s",
             latest, current);
    }
    unlink(in.journal);
    remove_tree(in.staging);

    say("tandem %s installed: %s", latest, in.binary);
    if (file_exists(in.old_bin)) say("the previous compiler is at %s", in.old_bin);
    return 0;
}
