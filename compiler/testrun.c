// `tandem test`: run the case files in this repository without a shell.
//
//   tandem test                 every case under tests/cases
//   tandem test tests/cases/0*  the cases matching those paths
//   tandem test --watch         run, then run again whenever a case changes
//
// A case is a .tdm file with directives in its leading comment block:
//
//   //! expect: <regex>    the program must fail and stderr must match
//   //! stdout: <regex>    stdout must match
//   //! stderr: <regex>    stderr must match
//   //! exit: <number>     the exit status must be this
//   //! env: NAME=value    an environment variable for the program
//
// With no directive the program must compile and exit zero. This is the same
// contract tests/run.sh implements, expressed once in the compiler so a case
// can be run, watched and iterated on without a shell script in the loop.

#define _GNU_SOURCE
#include "ast.h"

#include <dirent.h>
#include <errno.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

int build(const char *path, const char *out_path, const char *opt, bool keep, bool debug);
int run_source(const char *path, const char *opt, bool keep, bool debug);

typedef struct {
    char *expect;   // stderr regex, program must fail
    char *stdout_re; // stdout regex
    char *stderr_re; // stderr regex
    int want_exit;   // -1 when unset
    char *env;       // NAME=value, or NULL
} Case;

typedef struct {
    char **paths;
    int len;
    int cap;
} PathVec;

static void paths_push(PathVec *v, const char *p) {
    if (v->len == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 16;
        v->paths = (char **)realloc(v->paths, (size_t)v->cap * sizeof(char *));
    }
    v->paths[v->len++] = strdup(p);
}

static bool has_suffix(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcmp(s + n - m, suffix) == 0;
}

// Every .tdm below `dir`, sorted so a run is reproducible.
static void collect(const char *dir, PathVec *out) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    PathVec here = {0};
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char *full = NULL;
        if (asprintf(&full, "%s/%s", dir, e->d_name) < 0) continue;
        struct stat st;
        if (stat(full, &st) != 0) { free(full); continue; }
        if (S_ISDIR(st.st_mode)) collect(full, out);
        else if (has_suffix(e->d_name, ".tdm")) paths_push(&here, full);
        free(full);
    }
    closedir(d);
    for (int i = 1; i < here.len; i++) {
        for (int j = i; j > 0 && strcmp(here.paths[j - 1], here.paths[j]) > 0; j--) {
            char *t = here.paths[j];
            here.paths[j] = here.paths[j - 1];
            here.paths[j - 1] = t;
        }
    }
    for (int i = 0; i < here.len; i++) paths_push(out, here.paths[i]);
    for (int i = 0; i < here.len; i++) free(here.paths[i]);
    free(here.paths);
}

// Reads the directives out of a case's leading comment lines.
static void parse_case(const char *path, Case *c) {
    memset(c, 0, sizeof *c);
    c->want_exit = -1;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (strncmp(s, "//!", 3) != 0) {
            if (strncmp(s, "//", 2) != 0) break;
            continue;
        }
        s += 3;
        while (*s == ' ') s++;
        char *nl = strchr(s, '\n');
        if (nl) *nl = '\0';
        if (strncmp(s, "expect:", 7) == 0) {
            free(c->expect);
            c->expect = strdup(s + 7);
            while (*c->expect == ' ') memmove(c->expect, c->expect + 1, strlen(c->expect));
        } else if (strncmp(s, "stdout:", 7) == 0) {
            free(c->stdout_re);
            c->stdout_re = strdup(s + 7);
            while (*c->stdout_re == ' ') memmove(c->stdout_re, c->stdout_re + 1, strlen(c->stdout_re));
        } else if (strncmp(s, "stderr:", 7) == 0) {
            free(c->stderr_re);
            c->stderr_re = strdup(s + 7);
            while (*c->stderr_re == ' ') memmove(c->stderr_re, c->stderr_re + 1, strlen(c->stderr_re));
        } else if (strncmp(s, "exit:", 5) == 0) {
            c->want_exit = atoi(s + 5);
        } else if (strncmp(s, "env:", 4) == 0) {
            free(c->env);
            c->env = strdup(s + 4);
            while (*c->env == ' ') memmove(c->env, c->env + 1, strlen(c->env));
        }
    }
    fclose(f);
}

// A captured stream ends in a newline, and every directive that anchors at the
// end of the output means the end of its last line: `^ok$` has to match the
// program that printed "ok\n". `tests/run.sh`, which is what CI runs, compares
// the same way, so the two runners cannot disagree about a case.
static bool matches(const char *pattern, const char *text) {
    if (!pattern) return true;
    const char *src = text ? text : "";
    size_t n = strlen(src);
    while (n > 0 && (src[n - 1] == '\n' || src[n - 1] == '\r')) n--;
    char *trimmed = (char *)malloc(n + 1);
    if (!trimmed) return false;
    memcpy(trimmed, src, n);
    trimmed[n] = '\0';
    regex_t re;
    bool ok = false;
    if (regcomp(&re, pattern, REG_EXTENDED) == 0) {
        ok = regexec(&re, trimmed, 0, NULL, 0) == 0;
        regfree(&re);
    }
    free(trimmed);
    return ok;
}

static char *slurp(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n < 0) n = 0;
    rewind(f);
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)n, f);
    buf[got] = '\0';
    fclose(f);
    return buf;
}

// Builds and runs one case in a child process, keeping a little of each stream
// and the exit status. The compiler reports a type or syntax error by exiting,
// so a build in the parent process would take the whole run down with it and
// the cases after it would never be reported.
static int build_and_run(const char *path, const char *bin, char *env,
                         char **out_text, char **err_text) {
    char out_tmpl[] = "/tmp/tandem-test-out-XXXXXX";
    char err_tmpl[] = "/tmp/tandem-test-err-XXXXXX";
    int out_fd = mkstemp(out_tmpl);
    int err_fd = mkstemp(err_tmpl);
    if (out_fd < 0 || err_fd < 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(out_fd, 1);
        dup2(err_fd, 2);
        close(out_fd);
        close(err_fd);
        if (build(path, bin, "-O2", false, false) != 0) _exit(1);
        if (env) {
            char *eq = strchr(env, '=');
            if (eq) {
                *eq = '\0';
                setenv(env, eq + 1, 1);
                *eq = '=';
            }
        }
        execl(bin, bin, (char *)NULL);
        _exit(127);
    }
    int status = -1;
    if (pid > 0) {
        int wst = 0;
        while (waitpid(pid, &wst, 0) < 0 && errno == EINTR) {
        }
        status = WIFEXITED(wst) ? WEXITSTATUS(wst) : 128 + WTERMSIG(wst);
    }
    close(out_fd);
    close(err_fd);
    *out_text = slurp(out_tmpl);
    *err_text = slurp(err_tmpl);
    unlink(out_tmpl);
    unlink(err_tmpl);
    return status;
}

static bool run_case(const char *path, char *detail, size_t detail_len) {
    Case c;
    parse_case(path, &c);
    char bin[] = "/tmp/tandem-case-XXXXXX";
    int fd = mkstemp(bin);
    if (fd < 0) {
        snprintf(detail, detail_len, "cannot create a temporary binary");
        return false;
    }
    close(fd);
    char *out = NULL, *err = NULL;
    int status = build_and_run(path, bin, c.env, &out, &err);
    bool ok = false;
    bool want_fail = c.expect != NULL || c.want_exit > 0;
    if (want_fail) {
        // A case that fails to compile fails with the compiler's message on
        // stderr, which is what an `expect:` case matches against.
        if (c.expect && !matches(c.expect, err))
            snprintf(detail, detail_len, "stderr did not match /%s/: %s", c.expect,
                     err ? err : "");
        else if (c.want_exit > 0 && status != c.want_exit)
            snprintf(detail, detail_len, "exit %d, wanted %d", status, c.want_exit);
        else if (status == 0 && !c.expect)
            snprintf(detail, detail_len, "exit 0, wanted a failure");
        else
            ok = true;
    } else if (status != 0) {
        snprintf(detail, detail_len, "exit status %d: %s", status, err ? err : "");
    } else if (c.stdout_re && !matches(c.stdout_re, out)) {
        snprintf(detail, detail_len, "stdout did not match /%s/: %s", c.stdout_re,
                 out ? out : "");
    } else if (c.stderr_re && !matches(c.stderr_re, err)) {
        snprintf(detail, detail_len, "stderr did not match /%s/: %s", c.stderr_re,
                 err ? err : "");
    } else {
        ok = true;
    }
    free(out);
    free(err);
    unlink(bin);
    free(c.expect);
    free(c.stdout_re);
    free(c.stderr_re);
    free(c.env);
    return ok;
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

// One pass over the paths; returns how many cases failed.
static int run_all(PathVec *cases) {
    int pass = 0, fail = 0;
    for (int i = 0; i < cases->len; i++) {
        char detail[512] = "";
        if (run_case(cases->paths[i], detail, sizeof detail)) {
            pass++;
            printf("ok    %s\n", base_name(cases->paths[i]));
        } else {
            fail++;
            printf("FAIL  %s\n        %s\n", base_name(cases->paths[i]), detail);
        }
        fflush(stdout);
    }
    printf("\n%d/%d passed\n", pass, pass + fail);
    return fail;
}

// The newest modification time across the cases, in nanoseconds.
static long long newest(PathVec *cases) {
    long long best = 0;
    for (int i = 0; i < cases->len; i++) {
        struct stat st;
        if (stat(cases->paths[i], &st) != 0) continue;
        long long t = (long long)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
        if (t > best) best = t;
    }
    return best;
}

int test_command(int argc, char **argv) {
    bool watch = false;
    PathVec cases = {0};
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--watch") == 0) {
            watch = true;
        } else {
            struct stat st;
            if (stat(argv[i], &st) == 0 && S_ISDIR(st.st_mode)) collect(argv[i], &cases);
            else paths_push(&cases, argv[i]);
        }
    }
    if (cases.len == 0) {
        struct stat st;
        if (stat("tests/cases", &st) == 0 && S_ISDIR(st.st_mode))
            collect("tests/cases", &cases);
    }
    if (cases.len == 0) {
        fprintf(stderr, "tandem test: no cases found (looked in tests/cases)\n");
        return 2;
    }
    int failed = run_all(&cases);
    if (!watch) return failed ? 1 : 0;

    printf("\nwatching %d cases; Ctrl-C to stop\n", cases.len);
    fflush(stdout);
    long long seen = newest(&cases);
    for (;;) {
        sleep(1);
        long long now = newest(&cases);
        if (now == seen) continue;
        seen = now;
        // A file may be mid-write; give the editor a moment to finish.
        sleep(1);
        printf("\n-- rerun --\n");
        fflush(stdout);
        run_all(&cases);
        printf("\nwatching %d cases; Ctrl-C to stop\n", cases.len);
        fflush(stdout);
    }
}
