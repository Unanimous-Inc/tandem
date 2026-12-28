// `tandem web dev`: a development server for a Tandem web app.
//
// The app entry is compiled with the same compiler that runs the command.
// The server serves a static root on 127.0.0.1, injects a tiny EventSource
// client into HTML responses, and watches the source tree. A change runs the
// build again; success broadcasts a reload event to every open SSE client,
// and failure keeps the last page behind a clean build-error page while the
// compiler diagnostics go to the terminal.

#define _GNU_SOURCE
#include "ast.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

typedef struct {
    char *app;
    char *root;
    char *out;
    char host[256];
    int port;
    int interval_ms;
    int failed;
    char error[4096];
    long generation;
    int sse[64];
    int nsse;
} Dev;

static const char *RELOAD_SCRIPT =
    "<script>new EventSource(\"/__tandem/reload\").addEventListener(\"reload\", function () { location.reload(); });</script>";

static void dev_usage(FILE *out) {
    fprintf(out,
            "Usage: tandem web dev <app.tdm> [options]\n"
            "\n"
            "Options\n"
            "  --root <dir>       static files to serve (default: the app's folder)\n"
            "  --port <n>         port on 127.0.0.1 (default: 3000)\n"
            "  --host <host>      bind address (default: 127.0.0.1)\n"
            "  --interval <ms>    watch polling interval (default: 150)\n"
            "  -h, --help         show this message\n");
}

static void self_path(char *out, size_t cap) {
    ssize_t n = readlink("/proc/self/exe", out, cap - 1);
    if (n > 0) {
        out[n] = 0;
        return;
    }
    snprintf(out, cap, "tandem");
}

static void trim_newline(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = 0;
}

// Run the compiler as a child and capture its stderr for the browser page.
static int run_tandem_build(const char *app, const char *out, char *error, size_t error_cap) {
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        snprintf(error, error_cap, "could not create the build pipe: %s", strerror(errno));
        return 0;
    }
    char self[PATH_MAX];
    self_path(self, sizeof self);
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        snprintf(error, error_cap, "could not start the build: %s", strerror(errno));
        return 0;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[1]);
        execl(self, self, "build", app, "-o", out, (char *)NULL);
        fprintf(stderr, "tandem: could not run %s: %s\n", self, strerror(errno));
        _exit(127);
    }
    close(pipefd[1]);
    char buf[4096];
    size_t used = 0;
    for (;;) {
        ssize_t n = read(pipefd[0], buf + used, sizeof buf - 1 - used);
        if (n <= 0) break;
        used += (size_t)n;
        if (used >= sizeof buf - 1) {
            char sink[512];
            while (read(pipefd[0], sink, sizeof sink) > 0) {}
            break;
        }
    }
    buf[used] = 0;
    close(pipefd[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        error[0] = 0;
        return 1;
    }
    if (used == 0) {
        snprintf(error, error_cap, "the Tandem build failed");
    } else {
        trim_newline(buf);
        snprintf(error, error_cap, "%s", buf);
        fprintf(stderr, "%s\n", buf);
    }
    return 0;
}

static int dev_build(Dev *d) {
    if (run_tandem_build(d->app, d->out, d->error, sizeof d->error)) {
        d->failed = 0;
        return 1;
    }
    d->failed = 1;
    return 0;
}

static unsigned long long hash_path(unsigned long long h, const char *path, const struct stat *st) {
    h = h * 1315423911ULL ^ (unsigned long long)st->st_size;
    h = h * 1315423911ULL ^ (unsigned long long)st->st_mtime;
#ifdef __linux__
    h = h * 1315423911ULL ^ (unsigned long long)st->st_mtim.tv_nsec;
#endif
    size_t n = strlen(path);
    for (size_t i = 0; i < n; i++) h = h * 1315423911ULL ^ (unsigned char)path[i];
    return h;
}

static void hash_tree(unsigned long long *h, const char *path, const char *skip, int depth) {
    if (depth > 16) return;
    if (skip && strcmp(path, skip) == 0) return;
    struct stat st;
    if (lstat(path, &st) != 0) return;
    *h = hash_path(*h, path, &st);
    if (!S_ISDIR(st.st_mode)) return;
    DIR *dir = opendir(path);
    if (!dir) return;
    struct dirent *e;
    while ((e = readdir(dir)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char child[PATH_MAX];
        if (snprintf(child, sizeof child, "%s/%s", path, e->d_name) < (int)sizeof child)
            hash_tree(h, child, skip, depth + 1);
    }
    closedir(dir);
}

static unsigned long long tree_signature_for(const char *root, const char *app, const char *skip) {
    unsigned long long h = 1469598103934665603ULL;
    hash_tree(&h, root, skip, 0);
    struct stat st;
    if (stat(app, &st) == 0) h = hash_path(h, app, &st);
    return h;
}

static unsigned long long tree_signature(Dev *d) {
    return tree_signature_for(d->root, d->app, NULL);
}

static const char *content_type_for(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (strcmp(dot, ".html") == 0 || strcmp(dot, ".htm") == 0) return "text/html; charset=utf-8";
    if (strcmp(dot, ".css") == 0) return "text/css; charset=utf-8";
    if (strcmp(dot, ".js") == 0 || strcmp(dot, ".mjs") == 0) return "text/javascript; charset=utf-8";
    if (strcmp(dot, ".json") == 0) return "application/json; charset=utf-8";
    if (strcmp(dot, ".svg") == 0) return "image/svg+xml";
    if (strcmp(dot, ".png") == 0) return "image/png";
    if (strcmp(dot, ".jpg") == 0 || strcmp(dot, ".jpeg") == 0) return "image/jpeg";
    if (strcmp(dot, ".txt") == 0) return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

static char *read_file(const char *path, size_t *out_len) {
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
    buf[got] = 0;
    fclose(f);
    *out_len = got;
    return buf;
}

static char *inject_reload(const char *html, size_t len, size_t *out_len) {
    char *copy = (char *)malloc(len + 1);
    if (!copy) return NULL;
    memcpy(copy, html, len);
    copy[len] = 0;
    const char *tag = RELOAD_SCRIPT;
    size_t tag_len = strlen(tag);
    char *lower = (char *)malloc(len + 1);
    if (!lower) {
        free(copy);
        return NULL;
    }
    for (size_t i = 0; i <= len; i++) lower[i] = (char)tolower((unsigned char)copy[i]);
    char *at = strstr(lower, "</body>");
    size_t pos = at ? (size_t)(at - lower) : len;
    char *out = (char *)malloc(len + tag_len + 1);
    if (!out) {
        free(copy);
        free(lower);
        return NULL;
    }
    memcpy(out, copy, pos);
    memcpy(out + pos, tag, tag_len);
    memcpy(out + pos + tag_len, copy + pos, len - pos);
    out[len + tag_len] = 0;
    *out_len = len + tag_len;
    free(copy);
    free(lower);
    return out;
}

static int is_html_name(const char *path) {
    const char *dot = strrchr(path, '.');
    return dot && (strcmp(dot, ".html") == 0 || strcmp(dot, ".htm") == 0);
}

static int mkdir_p(const char *path) {
    char tmp[PATH_MAX];
    if (strlen(path) == 0 || strlen(path) >= sizeof tmp) return -1;
    snprintf(tmp, sizeof tmp, "%s", path);
    size_t n = strlen(tmp);
    while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

static void remove_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) {
        unlink(path);
        return;
    }
    DIR *dir = opendir(path);
    if (!dir) return;
    struct dirent *e;
    while ((e = readdir(dir)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        char child[PATH_MAX];
        if (snprintf(child, sizeof child, "%s/%s", path, e->d_name) < (int)sizeof child)
            remove_tree(child);
    }
    closedir(dir);
    rmdir(path);
}

static int write_file_data(const char *path, const void *data, size_t len) {
    char parent[PATH_MAX];
    if (strlen(path) >= sizeof parent) return -1;
    snprintf(parent, sizeof parent, "%s", path);
    char *slash = strrchr(parent, '/');
    if (slash && slash != parent) {
        *slash = 0;
        if (mkdir_p(parent) != 0) return -1;
    }
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t wrote = len == 0 ? 0 : fwrite(data, 1, len, f);
    int bad = wrote != len || fclose(f) != 0;
    return bad ? -1 : 0;
}

static int is_text_asset(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return 0;
    static const char *const types[] = {
        ".html", ".htm", ".css", ".js", ".mjs", ".json", ".svg", ".txt",
        ".xml", ".map", ".webmanifest", NULL
    };
    for (int i = 0; types[i]; i++) {
        if (strcmp(dot, types[i]) == 0) return 1;
    }
    return 0;
}

// Write `<path>.gz` with a deterministic gzip, skipping the sibling when the
// compressed bytes are not smaller than the file they describe.
static void write_gzip_sibling(const char *path) {
    if (!is_text_asset(path)) return;
    char gz[PATH_MAX];
    if (snprintf(gz, sizeof gz, "%s.gz", path) >= (int)sizeof gz) return;
    int out = open(gz, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) return;
    pid_t pid = fork();
    if (pid < 0) {
        close(out);
        unlink(gz);
        return;
    }
    if (pid == 0) {
        int nullfd = open("/dev/null", O_RDONLY);
        if (nullfd >= 0) {
            dup2(nullfd, STDIN_FILENO);
            close(nullfd);
        }
        dup2(out, STDOUT_FILENO);
        close(out);
        execlp("gzip", "gzip", "-n", "-9", "-c", path, (char *)NULL);
        _exit(127);
    }
    close(out);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    struct stat plain, packed;
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 ||
        stat(path, &plain) != 0 || stat(gz, &packed) != 0 ||
        packed.st_size >= plain.st_size) {
        unlink(gz);
    }
}

typedef struct {
    char *rel;
    char *hashed;
    int html;
} AssetEntry;

typedef struct {
    AssetEntry *items;
    size_t count;
    size_t cap;
} AssetMap;

static void asset_map_free(AssetMap *m) {
    for (size_t i = 0; i < m->count; i++) {
        free(m->items[i].rel);
        free(m->items[i].hashed);
    }
    free(m->items);
    memset(m, 0, sizeof *m);
}

static int asset_map_add(AssetMap *m, const char *rel, const char *hashed, int html) {
    if (m->count == m->cap) {
        size_t cap = m->cap ? m->cap * 2 : 32;
        AssetEntry *next = (AssetEntry *)realloc(m->items, cap * sizeof *next);
        if (!next) return -1;
        m->items = next;
        m->cap = cap;
    }
    AssetEntry *e = &m->items[m->count];
    e->rel = strdup(rel);
    e->hashed = hashed ? strdup(hashed) : NULL;
    e->html = html;
    if (!e->rel || (hashed && !e->hashed)) {
        free(e->rel);
        free(e->hashed);
        return -1;
    }
    m->count++;
    return 0;
}

static void content_hash_hex(const unsigned char *data, size_t len, char out[9]) {
    unsigned long long h = 1469598103934665603ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= data[i];
        h *= 1099511628211ULL;
    }
    snprintf(out, 9, "%08llx", (unsigned long long)(h & 0xffffffffULL));
}

static int fingerprint_name(const char *rel, const char *hash, char *out, size_t cap) {
    const char *slash = strrchr(rel, '/');
    const char *base = slash ? slash + 1 : rel;
    const char *dot = strrchr(base, '.');
    int n;
    if (dot && dot != base) {
        int prefix = (int)(dot - rel);
        n = snprintf(out, cap, "%.*s.%s%s", prefix, rel, hash, dot);
    } else {
        n = snprintf(out, cap, "%s.%s", rel, hash);
    }
    return n >= 0 && (size_t)n < cap;
}

static int collect_assets(AssetMap *map, const char *root, const char *out_public,
                          const char *rel, const char *skip, int depth) {
    if (depth > 16) return 0;
    char src[PATH_MAX];
    int n = rel[0] ? snprintf(src, sizeof src, "%s/%s", root, rel)
                   : snprintf(src, sizeof src, "%s", root);
    if (n < 0 || (size_t)n >= sizeof src) return -1;
    if (skip && strcmp(src, skip) == 0) return 0;
    struct stat st;
    if (lstat(src, &st) != 0) return -1;
    if (S_ISDIR(st.st_mode)) {
        DIR *dir = opendir(src);
        if (!dir) return -1;
        struct dirent *e;
        int rc = 0;
        while (rc == 0 && (e = readdir(dir)) != NULL) {
            if (e->d_name[0] == '.') continue;
            char child_rel[PATH_MAX];
            int m = rel[0] ? snprintf(child_rel, sizeof child_rel, "%s/%s", rel, e->d_name)
                           : snprintf(child_rel, sizeof child_rel, "%s", e->d_name);
            if (m < 0 || (size_t)m >= sizeof child_rel) { rc = -1; break; }
            rc = collect_assets(map, root, out_public, child_rel, skip, depth + 1);
        }
        closedir(dir);
        return rc;
    }
    if (!S_ISREG(st.st_mode)) return 0;
    if (is_html_name(rel)) return asset_map_add(map, rel, NULL, 1);
    size_t len = 0;
    char *data = read_file(src, &len);
    if (!data) return -1;
    char hash[9];
    content_hash_hex((const unsigned char *)data, len, hash);
    char hashed[PATH_MAX];
    if (!fingerprint_name(rel, hash, hashed, sizeof hashed)) {
        free(data);
        return -1;
    }
    char dst[PATH_MAX];
    n = snprintf(dst, sizeof dst, "%s/%s", out_public, hashed);
    if (n < 0 || (size_t)n >= sizeof dst || write_file_data(dst, data, len) != 0) {
        free(data);
        return -1;
    }
    free(data);
    write_gzip_sibling(dst);
    return asset_map_add(map, rel, hashed, 0);
}

static int ref_before(char c) {
    return c == '"' || c == '\'' || c == '(' || c == '=' || c == ',' || c == ' ' || c == '\t' || c == '\n';
}

static int ref_after(char c) {
    return c == '"' || c == '\'' || c == ')' || c == '?' || c == '#' || c == ',' || c == ' ' || c == '\t' || c == '\n' || c == '>' || c == 0;
}

static int replace_refs_in_buffer(char **buf, size_t *len, const char *pat, const char *replacement) {
    size_t old_len = strlen(pat);
    size_t new_len = strlen(replacement);
    if (old_len == 0 || strcmp(pat, replacement) == 0) return 0;
    char *src = *buf;
    size_t cap = *len + new_len + 1;
    char *out = (char *)malloc(cap);
    if (!out) return -1;
    size_t used = 0;
    for (size_t i = 0; i <= *len;) {
        int match = i + old_len <= *len && memcmp(src + i, pat, old_len) == 0 &&
                    (i == 0 || ref_before(src[i - 1])) &&
                    (i + old_len == *len || ref_after(src[i + old_len]));
        size_t want = match ? new_len : 1;
        if (used + want + 1 > cap) {
            cap = (used + want + 1) * 2;
            char *grown = (char *)realloc(out, cap);
            if (!grown) { free(out); return -1; }
            out = grown;
        }
        if (match) {
            memcpy(out + used, replacement, new_len);
            used += new_len;
            i += old_len;
        } else if (i < *len) {
            out[used++] = src[i++];
        } else {
            break;
        }
    }
    out[used] = 0;
    free(src);
    *buf = out;
    *len = used;
    return 0;
}

static char *rewrite_html_refs(const char *html, size_t len, const AssetMap *map, size_t *out_len) {
    char *buf = (char *)malloc(len + 1);
    if (!buf) return NULL;
    memcpy(buf, html, len);
    buf[len] = 0;
    size_t cur = len;
    for (size_t i = 0; i < map->count; i++) {
        if (map->items[i].html || !map->items[i].hashed) continue;
        const char *rel = map->items[i].rel;
        const char *hashed = map->items[i].hashed;
        char pat[PATH_MAX], rep[PATH_MAX];
        if (snprintf(pat, sizeof pat, "/%s", rel) < (int)sizeof pat &&
            snprintf(rep, sizeof rep, "/%s", hashed) < (int)sizeof rep) {
            if (replace_refs_in_buffer(&buf, &cur, pat, rep) != 0) { free(buf); return NULL; }
        }
        if (snprintf(pat, sizeof pat, "./%s", rel) < (int)sizeof pat &&
            snprintf(rep, sizeof rep, "./%s", hashed) < (int)sizeof rep) {
            if (replace_refs_in_buffer(&buf, &cur, pat, rep) != 0) { free(buf); return NULL; }
        }
        if (replace_refs_in_buffer(&buf, &cur, rel, hashed) != 0) { free(buf); return NULL; }
    }
    *out_len = cur;
    return buf;
}

static int write_html_assets(const AssetMap *map, const char *root, const char *out_public) {
    for (size_t i = 0; i < map->count; i++) {
        if (!map->items[i].html) continue;
        char src[PATH_MAX], dst[PATH_MAX];
        int n = snprintf(src, sizeof src, "%s/%s", root, map->items[i].rel);
        int m = snprintf(dst, sizeof dst, "%s/%s", out_public, map->items[i].rel);
        if (n < 0 || (size_t)n >= sizeof src || m < 0 || (size_t)m >= sizeof dst) return -1;
        size_t len = 0;
        char *html = read_file(src, &len);
        if (!html) return -1;
        size_t out_len = 0;
        char *rewritten = rewrite_html_refs(html, len, map, &out_len);
        free(html);
        if (!rewritten) return -1;
        int rc = write_file_data(dst, rewritten, out_len);
        free(rewritten);
        if (rc != 0) return -1;
        write_gzip_sibling(dst);
    }
    return 0;
}

static int fingerprint_assets(const char *root, const char *out_public, const char *skip,
                              size_t *count_out, char *error, size_t error_cap) {
    remove_tree(out_public);
    if (mkdir_p(out_public) != 0) {
        snprintf(error, error_cap, "could not create the output public directory: %s", strerror(errno));
        return 0;
    }
    AssetMap map;
    memset(&map, 0, sizeof map);
    if (collect_assets(&map, root, out_public, "", skip, 0) != 0 ||
        write_html_assets(&map, root, out_public) != 0) {
        snprintf(error, error_cap, "could not fingerprint the static root %s", root);
        asset_map_free(&map);
        return 0;
    }
    if (count_out) *count_out = map.count;
    asset_map_free(&map);
    return 1;
}

static void html_escape(const char *src, char *out, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 8 < cap; i++) {
        if (src[i] == '&') { memcpy(out + j, "&amp;", 5); j += 5; }
        else if (src[i] == '<') { memcpy(out + j, "&lt;", 4); j += 4; }
        else if (src[i] == '>') { memcpy(out + j, "&gt;", 4); j += 4; }
        else out[j++] = src[i];
    }
    out[j] = 0;
}

static void send_all(int fd, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, data + off, len - off, MSG_NOSIGNAL);
        if (n <= 0) break;
        off += (size_t)n;
    }
}

static void send_response(int fd, int status, const char *status_text, const char *type,
                          const char *body, size_t len, int head_only) {
    char head[512];
    int n = snprintf(head, sizeof head,
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                     status, status_text, type, len);
    send_all(fd, head, (size_t)n);
    if (!head_only) send_all(fd, body, len);
}

static void serve_error_page(Dev *d, int fd, int head_only) {
    char escaped[8192];
    html_escape(d->error, escaped, sizeof escaped);
    char body[12288];
    int n = snprintf(body, sizeof body,
                     "<!doctype html><html><head><meta charset=\"utf-8\"><title>Build failed</title></head>"
                     "<body><h1>Build failed</h1><pre>%s</pre>%s</body></html>",
                     escaped, RELOAD_SCRIPT);
    if (n < 0) n = 0;
    send_response(fd, 500, "Internal Server Error", "text/html; charset=utf-8", body, (size_t)n, head_only);
}

static void add_sse(Dev *d, int fd) {
    if (d->nsse >= (int)(sizeof d->sse / sizeof d->sse[0])) {
        close(fd);
        return;
    }
    const char *head = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                       "Cache-Control: no-cache\r\nConnection: keep-alive\r\n\r\n: connected\n\n";
    send_all(fd, head, strlen(head));
    d->sse[d->nsse++] = fd;
}

static void broadcast_reload(Dev *d) {
    char msg[96];
    int n = snprintf(msg, sizeof msg, "event: reload\ndata: %ld\n\n", ++d->generation);
    int keep = 0;
    for (int i = 0; i < d->nsse; i++) {
        if (send(d->sse[i], msg, (size_t)n, MSG_NOSIGNAL) == n) d->sse[keep++] = d->sse[i];
        else close(d->sse[i]);
    }
    d->nsse = keep;
}

static void handle_request(Dev *d, int fd) {
    char req[8192];
    size_t used = 0;
    struct timeval tv = {1, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    while (used < sizeof req - 1) {
        ssize_t n = recv(fd, req + used, sizeof req - 1 - used, 0);
        if (n <= 0) break;
        used += (size_t)n;
        req[used] = 0;
        if (strstr(req, "\r\n\r\n")) break;
    }
    if (used == 0) {
        close(fd);
        return;
    }
    char *sp = strchr(req, ' ');
    if (!sp) {
        close(fd);
        return;
    }
    char method[16];
    size_t mlen = (size_t)(sp - req);
    if (mlen >= sizeof method) mlen = sizeof method - 1;
    memcpy(method, req, mlen);
    method[mlen] = 0;
    char *path = sp + 1;
    char *end = strpbrk(path, " \r\n");
    if (!end) {
        close(fd);
        return;
    }
    *end = 0;
    char *query = strchr(path, '?');
    if (query) *query = 0;
    int head_only = strcmp(method, "HEAD") == 0;

    if (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0) {
        send_response(fd, 405, "Method Not Allowed", "text/plain; charset=utf-8", "method not allowed\n", 18, head_only);
        close(fd);
        return;
    }
    if (strcmp(path, "/__tandem/reload") == 0) {
        if (head_only) {
            send_response(fd, 200, "OK", "text/event-stream", "", 0, 1);
            close(fd);
        } else {
            add_sse(d, fd);
        }
        return;
    }
    if (d->failed) {
        serve_error_page(d, fd, head_only);
        close(fd);
        return;
    }
    if (strstr(path, "..") != NULL) {
        send_response(fd, 403, "Forbidden", "text/plain; charset=utf-8", "forbidden\n", 10, head_only);
        close(fd);
        return;
    }
    char file[PATH_MAX];
    if (strcmp(path, "/") == 0) path = "/index.html";
    if (snprintf(file, sizeof file, "%s%s", d->root, path) >= (int)sizeof file) {
        send_response(fd, 414, "URI Too Long", "text/plain; charset=utf-8", "path too long\n", 14, head_only);
        close(fd);
        return;
    }
    struct stat st;
    if (stat(file, &st) == 0 && S_ISDIR(st.st_mode)) {
        size_t n = strlen(file);
        if (n + 12 < sizeof file) {
            strcat(file, "/index.html");
        }
    }
    size_t len = 0;
    char *body = read_file(file, &len);
    if (!body) {
        send_response(fd, 404, "Not Found", "text/plain; charset=utf-8", "not found\n", 10, head_only);
        close(fd);
        return;
    }
    const char *type = content_type_for(file);
    const char *dot = strrchr(file, '.');
    int is_html = dot && (strcmp(dot, ".html") == 0 || strcmp(dot, ".htm") == 0);
    if (is_html) {
        size_t injected_len = 0;
        char *injected = inject_reload(body, len, &injected_len);
        if (injected) {
            free(body);
            body = injected;
            len = injected_len;
        }
    }
    send_response(fd, 200, "OK", type, body, len, head_only);
    free(body);
    close(fd);
}

static int open_listener(Dev *d) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)d->port);
    if (inet_pton(AF_INET, d->host, &addr.sin_addr) != 1) {
        close(fd);
        return -1;
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(fd, 32) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

typedef struct {
    char *app;
    char *root;
    char *out;
    int watch;
    int interval_ms;
} WebBuild;

static void web_build_usage(FILE *out) {
    fprintf(out,
            "Usage: tandem web build <app.tdm> [options]\n"
            "\n"
            "Options\n"
            "  --root <dir>       static files to fingerprint (default: the app's folder)\n"
            "  --out <dir>        deployable output directory (default: <root>/dist)\n"
            "  --watch            rebuild when the app or a static file changes\n"
            "  --interval <ms>    watch polling interval (default: 150)\n"
            "  -h, --help         show this message\n"
            "\n"
            "The output directory holds `server` (the built app) and `public/`\n"
            "(fingerprinted static files with HTML references rewritten).\n");
}

static int web_build_once(WebBuild *b) {
    char error[4096];
    char server[PATH_MAX];
    char public_dir[PATH_MAX];
    if (snprintf(server, sizeof server, "%s/server", b->out) >= (int)sizeof server ||
        snprintf(public_dir, sizeof public_dir, "%s/public", b->out) >= (int)sizeof public_dir) {
        fprintf(stderr, "tandem web build: output path is too long\n");
        return 0;
    }
    if (mkdir_p(b->out) != 0) {
        fprintf(stderr, "tandem web build: could not create %s: %s\n", b->out, strerror(errno));
        return 0;
    }
    if (!run_tandem_build(b->app, server, error, sizeof error)) {
        fprintf(stderr, "tandem web build: build failed\n");
        return 0;
    }
    size_t static_count = 0;
    if (!fingerprint_assets(b->root, public_dir, b->out, &static_count, error, sizeof error)) {
        fprintf(stderr, "tandem web build: %s\n", error);
        return 0;
    }
    printf("tandem web build: wrote %s (server, %zu static files)\n", b->out, static_count);
    fflush(stdout);
    return 1;
}

static void strip_trailing_slashes(char *path) {
    size_t n = strlen(path);
    while (n > 1 && path[n - 1] == '/') path[--n] = 0;
}

static int web_build_command(int argc, char **argv) {
    WebBuild b;
    memset(&b, 0, sizeof b);
    b.interval_ms = 150;
    int i = 1;
    if (i < argc && (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0)) {
        web_build_usage(stdout);
        return 0;
    }
    if (i >= argc) {
        web_build_usage(stderr);
        return 2;
    }
    b.app = strdup(argv[i++]);
    while (i < argc) {
        if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) b.root = strdup(argv[++i]);
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) b.out = strdup(argv[++i]);
        else if (strcmp(argv[i], "--watch") == 0) b.watch = 1;
        else if (strcmp(argv[i], "--interval") == 0 && i + 1 < argc) b.interval_ms = atoi(argv[++i]);
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            web_build_usage(stdout);
            return 0;
        } else {
            fprintf(stderr, "tandem web build: unknown option '%s'\n\n", argv[i]);
            web_build_usage(stderr);
            return 2;
        }
        i++;
    }
    if (!b.app) {
        web_build_usage(stderr);
        return 2;
    }
    if (!b.root) {
        const char *slash = strrchr(b.app, '/');
        if (slash) b.root = strndup(b.app, (size_t)(slash - b.app));
        else b.root = strdup(".");
    }
    if (!b.out) {
        if (asprintf(&b.out, "%s/dist", b.root) < 0) {
            fprintf(stderr, "tandem web build: out of memory\n");
            return 1;
        }
    }
    strip_trailing_slashes(b.root);
    strip_trailing_slashes(b.out);
    if (b.interval_ms < 20) b.interval_ms = 20;
    if (strcmp(b.out, "/") == 0 || strcmp(b.out, b.root) == 0) {
        fprintf(stderr, "tandem web build: --out must differ from --root and /\n");
        return 2;
    }
    if (!web_build_once(&b)) {
        if (!b.watch) return 1;
        fprintf(stderr, "tandem web build: waiting for changes\n");
        fflush(stderr);
    }
    if (!b.watch) return 0;
    unsigned long long last = tree_signature_for(b.root, b.app, b.out);
    for (;;) {
        struct timespec ts;
        ts.tv_sec = b.interval_ms / 1000;
        ts.tv_nsec = (long)(b.interval_ms % 1000) * 1000000L;
        nanosleep(&ts, NULL);
        unsigned long long now = tree_signature_for(b.root, b.app, b.out);
        if (now == last) continue;
        last = now;
        if (web_build_once(&b)) {
            fprintf(stderr, "tandem web build: rebuilt\n");
        } else {
            fprintf(stderr, "tandem web build: build failed; waiting for changes\n");
        }
        fflush(stderr);
    }
}

int web_command(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "build") == 0) return web_build_command(argc - 1, argv + 1);
    if (argc < 2 || strcmp(argv[1], "dev") != 0) {
        dev_usage(stderr);
        return 2;
    }
    Dev d;
    memset(&d, 0, sizeof d);
    d.port = 3000;
    d.interval_ms = 150;
    snprintf(d.host, sizeof d.host, "127.0.0.1");
    int i = 2;
    if (i < argc && (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0)) {
        dev_usage(stdout);
        return 0;
    }
    if (i >= argc) {
        dev_usage(stderr);
        return 2;
    }
    d.app = strdup(argv[i++]);
    while (i < argc) {
        if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) d.root = strdup(argv[++i]);
        else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) d.port = atoi(argv[++i]);
        else if (strcmp(argv[i], "--host") == 0 && i + 1 < argc) snprintf(d.host, sizeof d.host, "%s", argv[++i]);
        else if (strcmp(argv[i], "--interval") == 0 && i + 1 < argc) d.interval_ms = atoi(argv[++i]);
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            dev_usage(stdout);
            return 0;
        } else {
            fprintf(stderr, "tandem web dev: unknown option '%s'\n\n", argv[i]);
            dev_usage(stderr);
            return 2;
        }
        i++;
    }
    if (!d.root) {
        const char *slash = strrchr(d.app, '/');
        if (slash) d.root = strndup(d.app, (size_t)(slash - d.app));
        else d.root = strdup(".");
    }
    char tempdir[] = "/tmp/tandem-web-dev-XXXXXX";
    if (!mkdtemp(tempdir)) {
        fprintf(stderr, "tandem web dev: could not create the build directory: %s\n", strerror(errno));
        return 1;
    }
    if (asprintf(&d.out, "%s/app", tempdir) < 0) {
        fprintf(stderr, "tandem web dev: out of memory\n");
        return 1;
    }
    if (d.interval_ms < 20) d.interval_ms = 20;
    if (d.port < 0 || d.port > 65535) {
        fprintf(stderr, "tandem web dev: invalid port %d\n", d.port);
        return 2;
    }
    if (!dev_build(&d)) {
        fprintf(stderr, "tandem web dev: build failed; serving the error page\n");
    }
    int listen_fd = open_listener(&d);
    if (listen_fd < 0) {
        fprintf(stderr, "tandem web dev: could not listen on %s:%d: %s\n", d.host, d.port, strerror(errno));
        return 1;
    }
    printf("tandem web dev: http://%s:%d/ (serving %s)\n", d.host, d.port, d.root);
    fflush(stdout);
    unsigned long long last = tree_signature(&d);
    for (;;) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(listen_fd, &rfds);
        struct timeval tv;
        tv.tv_sec = d.interval_ms / 1000;
        tv.tv_usec = (d.interval_ms % 1000) * 1000;
        int ready = select(listen_fd + 1, &rfds, NULL, NULL, &tv);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready > 0 && FD_ISSET(listen_fd, &rfds)) {
            int fd = accept(listen_fd, NULL, NULL);
            if (fd >= 0) handle_request(&d, fd);
        }
        unsigned long long now = tree_signature(&d);
        if (now != last) {
            last = now;
            if (dev_build(&d)) {
                fprintf(stderr, "tandem web dev: rebuilt\n");
            } else {
                fprintf(stderr, "tandem web dev: build failed; serving the error page\n");
            }
            broadcast_reload(&d);
        }
    }
    close(listen_fd);
    return 0;
}
