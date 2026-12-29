// `tandem new webapp <dir>`: write a working app on std/web/app.
//
// The generated project keeps app.tdm, views/, public/ and README.md. The
// import of std/web/app is a relative path computed from the new project to
// the std tree this compiler found, so the result builds from a checkout (or
// with --std <dir>) and needs no installation step.

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static void new_usage(FILE *out) {
    fprintf(out,
            "Usage: tandem new webapp <dir> [options]\n"
            "\n"
            "Write a working web app (App routes, a template page with a layout, a\n"
            "JSON endpoint, a static directory and a README) into <dir>.\n"
            "\n"
            "Options\n"
            "  --std <dir>   the std directory to import from (default: found beside\n"
            "                the compiler or above the current directory)\n"
            "  -h, --help    show this message\n");
}

static void self_path(char *out, size_t cap) {
    ssize_t n = readlink("/proc/self/exe", out, cap - 1);
    if (n > 0) {
        out[n] = 0;
        return;
    }
    snprintf(out, cap, "tandem");
}

static int is_file(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

// Walk upward from a starting directory (or a file, whose directory is used
// first) looking for a checkout's std/web/app.tdm.
static int find_std_from(const char *start, char *out, size_t cap) {
    char cur[PATH_MAX];
    if (snprintf(cur, sizeof cur, "%s", start) >= (int)sizeof cur) return 0;
    struct stat st;
    if (stat(cur, &st) == 0 && !S_ISDIR(st.st_mode)) {
        char *slash = strrchr(cur, '/');
        if (slash == cur) slash[1] = 0;
        else if (slash) *slash = 0;
    }
    for (;;) {
        char probe[PATH_MAX];
        if (snprintf(probe, sizeof probe, "%s/std/web/app.tdm", cur) < (int)sizeof probe &&
            is_file(probe)) {
            if (snprintf(out, cap, "%s/std", cur) < (int)cap) return 1;
            return 0;
        }
        if (strcmp(cur, "/") == 0 || cur[0] == 0) return 0;
        char *slash = strrchr(cur, '/');
        if (!slash) return 0;
        if (slash == cur) cur[1] = 0;
        else *slash = 0;
    }
}

static int resolve_std(const char *given, char *out, size_t cap) {
    if (given && given[0]) {
        char probe[PATH_MAX];
        if (snprintf(probe, sizeof probe, "%s/web/app.tdm", given) < (int)sizeof probe &&
            is_file(probe)) {
            if (snprintf(out, cap, "%s", given) < (int)cap) return 1;
            return 0;
        }
        if (snprintf(probe, sizeof probe, "%s/std/web/app.tdm", given) < (int)sizeof probe &&
            is_file(probe)) {
            if (snprintf(out, cap, "%s/std", given) < (int)cap) return 1;
            return 0;
        }
        return 0;
    }
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof cwd) && find_std_from(cwd, out, cap)) return 1;
    char exe[PATH_MAX];
    self_path(exe, sizeof exe);
    return find_std_from(exe, out, cap);
}

static int mkdir_p(const char *path) {
    char buf[PATH_MAX];
    if (snprintf(buf, sizeof buf, "%s", path) >= (int)sizeof buf) return -1;
    size_t n = strlen(buf);
    while (n > 1 && buf[n - 1] == '/') buf[--n] = 0;
    for (size_t i = 1; i < n; i++) {
        if (buf[i] != '/') continue;
        buf[i] = 0;
        if (mkdir(buf, 0755) != 0 && errno != EEXIST) return -1;
        buf[i] = '/';
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST) return -1;
    struct stat st;
    return stat(buf, &st) == 0 && S_ISDIR(st.st_mode) ? 0 : -1;
}

static int dir_nonempty(const char *path) {
    DIR *dir = opendir(path);
    if (!dir) return 0;
    struct dirent *ent;
    int found = 0;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        found = 1;
        break;
    }
    closedir(dir);
    return found;
}

// The relative path from one absolute directory to another absolute path.
static char *relative_path(const char *from_dir, const char *to) {
    char fcopy[PATH_MAX], tcopy[PATH_MAX];
    if (snprintf(fcopy, sizeof fcopy, "%s", from_dir) >= (int)sizeof fcopy) return NULL;
    if (snprintf(tcopy, sizeof tcopy, "%s", to) >= (int)sizeof tcopy) return NULL;
    const char *from_parts[512];
    const char *to_parts[512];
    int nf = 0, nt = 0;
    char *save = NULL;
    for (char *p = strtok_r(fcopy, "/", &save); p; p = strtok_r(NULL, "/", &save)) {
        if (nf < 512) from_parts[nf++] = p;
    }
    save = NULL;
    for (char *p = strtok_r(tcopy, "/", &save); p; p = strtok_r(NULL, "/", &save)) {
        if (nt < 512) to_parts[nt++] = p;
    }
    int common = 0;
    while (common < nf && common < nt && strcmp(from_parts[common], to_parts[common]) == 0) {
        common++;
    }
    size_t cap = 16;
    for (int i = common; i < nf; i++) cap += strlen(from_parts[i]) + 4;
    for (int i = common; i < nt; i++) cap += strlen(to_parts[i]) + 2;
    char *out = malloc(cap);
    if (!out) return NULL;
    out[0] = 0;
    for (int i = common; i < nf; i++) strcat(out, "../");
    for (int i = common; i < nt; i++) {
        strcat(out, to_parts[i]);
        if (i + 1 < nt) strcat(out, "/");
    }
    if (out[0] == 0) strcpy(out, ".");
    return out;
}

static int write_file(const char *base, const char *rel, const char *content) {
    char path[PATH_MAX];
    if (snprintf(path, sizeof path, "%s/%s", base, rel) >= (int)sizeof path) {
        fprintf(stderr, "tandem new webapp: path too long: %s/%s\n", base, rel);
        return 0;
    }
    char parent[PATH_MAX];
    if (snprintf(parent, sizeof parent, "%s", path) >= (int)sizeof parent) return 0;
    char *slash = strrchr(parent, '/');
    if (slash) {
        *slash = 0;
        if (mkdir_p(parent) != 0) {
            fprintf(stderr, "tandem new webapp: could not create %s: %s\n", parent,
                    strerror(errno));
            return 0;
        }
    }
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "tandem new webapp: could not write %s: %s\n", path, strerror(errno));
        return 0;
    }
    size_t len = strlen(content);
    int ok = fwrite(content, 1, len, f) == len && fclose(f) == 0;
    if (!ok) {
        fprintf(stderr, "tandem new webapp: could not write %s: %s\n", path, strerror(errno));
        return 0;
    }
    printf("created %s\n", path);
    return 1;
}

static const char *LAYOUT_HTML =
    "<!doctype html>\n"
    "<html lang=\"en\">\n"
    "<head>\n"
    "<meta charset=\"utf-8\">\n"
    "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
    "<title>{{ title }}</title>\n"
    "<link rel=\"stylesheet\" href=\"/static/style.css\">\n"
    "</head>\n"
    "<body>\n"
    "<main>\n"
    "{{{ content }}}\n"
    "</main>\n"
    "</body>\n"
    "</html>\n";

static const char *HOME_HTML =
    "<h1>{{ title }}</h1>\n"
    "<p>Your Tandem app is running.</p>\n"
    "<p><a href=\"/health\">Health check</a></p>\n";

static const char *STYLE_CSS =
    "body {\n"
    "  font-family: system-ui, -apple-system, \"Segoe UI\", sans-serif;\n"
    "  background: #f7f5f0;\n"
    "  color: #1f2328;\n"
    "  margin: 0;\n"
    "}\n"
    "main {\n"
    "  max-width: 40rem;\n"
    "  margin: 3rem auto;\n"
    "  padding: 0 1.25rem;\n"
    "}\n"
    "a {\n"
    "  color: #0b5cad;\n"
    "}\n";

static const char *README_MD =
    "# webapp\n"
    "\n"
    "A Tandem web app written on `std/web/app`: a template page with a layout, a\n"
    "JSON health endpoint and a static directory.\n"
    "\n"
    "From the directory holding this project:\n"
    "\n"
    "```sh\n"
    "tandem run app.tdm\n"
    "```\n"
    "\n"
    "Open http://127.0.0.1:3000/: `/` is the template page, `/health` answers\n"
    "`{ \"ok\": true }`, and `/static/style.css` is served from `public/`.\n"
    "\n"
    "The routes live in `app.tdm`, the templates in `views/` (loaded by file stem\n"
    "and wrapped in `layout.html`), and the static file in `public/`. The\n"
    "default app registers `std/web/middleware` layers in this order: a request\n"
    "logger, a CORS allowlist for `http://127.0.0.1:3000` and\n"
    "`http://localhost:3000`, and a 64 KiB request body limit that answers JSON\n"
    "413.\n";

int new_command(int argc, char **argv) {
    if (argc >= 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        new_usage(stdout);
        return 0;
    }
    if (argc < 2 || strcmp(argv[1], "webapp") != 0) {
        if (argc >= 2) fprintf(stderr, "tandem new: unknown template '%s'\n\n", argv[1]);
        new_usage(stderr);
        return 2;
    }
    const char *target = NULL;
    const char *std_arg = NULL;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            new_usage(stdout);
            return 0;
        } else if (strcmp(argv[i], "--std") == 0 && i + 1 < argc) {
            std_arg = argv[++i];
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "tandem new webapp: unknown option '%s'\n\n", argv[i]);
            new_usage(stderr);
            return 2;
        } else if (!target) {
            target = argv[i];
        } else {
            fprintf(stderr, "tandem new webapp: unexpected argument '%s'\n\n", argv[i]);
            new_usage(stderr);
            return 2;
        }
    }
    if (!target) {
        new_usage(stderr);
        return 2;
    }
    struct stat st;
    if (stat(target, &st) == 0) {
        if (!S_ISDIR(st.st_mode)) {
            fprintf(stderr, "tandem new webapp: %s exists and is not a directory\n", target);
            return 1;
        }
        if (dir_nonempty(target)) {
            fprintf(stderr, "tandem new webapp: %s is not empty; choose an empty or new directory\n",
                    target);
            return 1;
        }
    }
    char std_dir[PATH_MAX];
    if (!resolve_std(std_arg, std_dir, sizeof std_dir)) {
        if (std_arg) {
            fprintf(stderr, "tandem new webapp: %s does not hold web/app.tdm\n", std_arg);
        } else {
            fprintf(stderr,
                    "tandem new webapp: could not find the std tree; run from a Tandem checkout or pass --std <dir>\n");
        }
        return 1;
    }
    char std_real[PATH_MAX];
    if (!realpath(std_dir, std_real)) {
        fprintf(stderr, "tandem new webapp: could not resolve %s: %s\n", std_dir, strerror(errno));
        return 1;
    }
    if (mkdir_p(target) != 0) {
        fprintf(stderr, "tandem new webapp: could not create %s: %s\n", target, strerror(errno));
        return 1;
    }
    char target_real[PATH_MAX];
    if (!realpath(target, target_real)) {
        fprintf(stderr, "tandem new webapp: could not resolve %s: %s\n", target, strerror(errno));
        return 1;
    }
    char *rel = relative_path(target_real, std_real);
    if (!rel) {
        fprintf(stderr, "tandem new webapp: out of memory\n");
        return 1;
    }
    char *app_source = NULL;
    if (asprintf(&app_source,
                 "// A Tandem web app on std/web/app. Run it from this directory:\n"
                 "//\n"
                 "//   tandem run app.tdm\n"
                 "//\n"
                 "// Routes: GET / renders the home template through layout.html, GET /health\n"
                 "// answers JSON, and /static is served from public/. Middleware runs\n"
                 "// outermost first: request logging, the CORS allowlist, then the body limit.\n"
                 "\n"
                 "import * as appkit from \"%s/web/app.tdm\";\n"
                 "import * as middleware from \"%s/web/middleware.tdm\";\n"
                 "\n"
                 "const app = new appkit.App({\n"
                 "  name: \"webapp\",\n"
                 "  views: \"views\",\n"
                 "  layout: \"layout\",\n"
                 "  staticPrefix: \"/static\",\n"
                 "  staticRoot: \"public\"\n"
                 "});\n"
                 "\n"
                 "app.use(middleware.requestLogger());\n"
                 "app.use(middleware.cors({\n"
                 "  origins: [\"http://127.0.0.1:3000\", \"http://localhost:3000\"]\n"
                 "}));\n"
                 "app.use(middleware.bodyLimit(64 * 1024));\n"
                 "\n"
                 "app.get(\"/\", (req, ctx) => {\n"
                 "  const data = new Map();\n"
                 "  data.set(\"title\", \"Webapp\");\n"
                 "  return ctx.render(\"home\", data);\n"
                 "});\n"
                 "\n"
                 "app.get(\"/health\", (req, ctx) => ctx.jsonResponse({ ok: true, app: \"webapp\" }));\n"
                 "\n"
                 "const server = app.createServer({ port: 3000 });\n"
                 "println(\"webapp listening on http://127.0.0.1:\" + String(server.port));\n"
                 "await server.start();\n",
                 rel, rel) < 0) {
        fprintf(stderr, "tandem new webapp: out of memory\n");
        free(rel);
        return 1;
    }
    int ok = 1;
    ok = ok && write_file(target, "app.tdm", app_source);
    ok = ok && write_file(target, "views/layout.html", LAYOUT_HTML);
    ok = ok && write_file(target, "views/home.html", HOME_HTML);
    ok = ok && write_file(target, "public/style.css", STYLE_CSS);
    ok = ok && write_file(target, "README.md", README_MD);
    free(app_source);
    free(rel);
    if (!ok) return 1;
    printf("tandem new webapp: wrote a working app in %s\n", target);
    return 0;
}
