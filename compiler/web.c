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

static void hash_tree(unsigned long long *h, const char *path, int depth) {
    if (depth > 16) return;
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
            hash_tree(h, child, depth + 1);
    }
    closedir(dir);
}

static unsigned long long tree_signature(Dev *d) {
    unsigned long long h = 1469598103934665603ULL;
    hash_tree(&h, d->root, 0);
    struct stat st;
    if (stat(d->app, &st) == 0) h = hash_path(h, d->app, &st);
    return h;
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

int web_command(int argc, char **argv) {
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
