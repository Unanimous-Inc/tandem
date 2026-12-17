// `tandem test`: run the case files in this repository without a shell.
//
//   tandem test                 every case under tests/cases
//   tandem test tests/cases/0*  the cases matching those paths
//   tandem test --watch         run, then run again whenever a case changes
//
// The contract -- what a case's directives mean and how a result is decided --
// lives in exactly one place, `tests/run.sh`, because that is what CI runs: a
// local verdict has to agree with the authority, and two implementations of one
// contract disagree eventually. This command finds that script and calls it
// with the arguments it was given, so `tandem test` and `./tests/run.sh` cannot
// answer differently.
//
// Only `--watch` lives here, because a shell script cannot wait on a directory.

#define _GNU_SOURCE
#include "ast.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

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

static bool is_file(const char *path) {
    struct stat st;
    return path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

// The runner script, resolved from wherever this binary happens to be: the
// build puts it at <root>/tests/run.sh with the binary at <root>/bin/tandem,
// and a run from inside the tree finds it by walking up. TANDEM_RUNNER names
// it outright, which is what a test of the wrapper itself uses.
static char *find_runner(void) {
    const char *env = getenv("TANDEM_RUNNER");
    if (env && *env) return is_file(env) ? strdup(env) : NULL;

    char exe[4096];
    if (tandem_exe_path(exe, sizeof exe)) {
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = '\0';
            char *cand = NULL;
            if (asprintf(&cand, "%s/../tests/run.sh", exe) >= 0 && is_file(cand)) return cand;
            free(cand);
        }
    }

    char dir[4096];
    if (!getcwd(dir, sizeof dir)) return NULL;
    for (int level = 0; level < 8; level++) {
        char *cand = NULL;
        if (asprintf(&cand, "%s/tests/run.sh", strcmp(dir, "/") == 0 ? "" : dir) >= 0 &&
            is_file(cand))
            return cand;
        free(cand);
        char *up = strrchr(dir, '/');
        if (!up || up == dir) break;
        *up = '\0';
        if (!*dir) strcpy(dir, "/");
        if (strcmp(dir, "/") == 0) {
            if (is_file("/tests/run.sh")) return strdup("/tests/run.sh");
            break;
        }
    }
    return NULL;
}

// Runs the script with the arguments this command was given, and returns its
// exit status: zero when every case passed.
static int run_script(const char *runner, int argc, char **argv) {
    char **args = (char **)calloc((size_t)argc + 3, sizeof(char *));
    if (!args) return 2;
    args[0] = (char *)"bash";
    args[1] = (char *)runner;
    for (int i = 0; i < argc; i++) args[i + 2] = argv[i];
    args[argc + 2] = NULL;

    pid_t pid = fork();
    if (pid < 0) {
        free(args);
        return 2;
    }
    if (pid == 0) {
        execvp("bash", args);
        _exit(127);
    }
    int status = 2;
    int wst = 0;
    while (waitpid(pid, &wst, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(wst)) status = WEXITSTATUS(wst);
    else if (WIFSIGNALED(wst)) status = 128 + WTERMSIG(wst);
    free(args);
    return status;
}

// The newest modification time across the cases, in nanoseconds.
static long long newest(PathVec *cases) {
    long long best = 0;
    for (int i = 0; i < cases->len; i++) {
        struct stat st;
        if (stat(cases->paths[i], &st) != 0) continue;
#if defined(__APPLE__)
        long long t = (long long)st.st_mtimespec.tv_sec * 1000000000LL +
                      st.st_mtimespec.tv_nsec;
#else
        long long t = (long long)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
#endif
        if (t > best) best = t;
    }
    return best;
}

int test_command(int argc, char **argv) {
    bool watch = false;
    PathVec cases = {0};
    int nargs = 0;
    char **args = (char **)calloc((size_t)argc + 1, sizeof(char *));
    if (!args) return 2;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--watch") == 0) {
            watch = true;
            continue;
        }
        args[nargs++] = argv[i];
        struct stat st;
        if (stat(argv[i], &st) == 0 && S_ISDIR(st.st_mode)) collect(argv[i], &cases);
        else paths_push(&cases, argv[i]);
    }

    char *runner = find_runner();
    if (!runner) {
        fprintf(stderr,
                "tandem test: tests/run.sh not found.\n"
                "  The case contract lives there -- it is the runner CI uses -- so\n"
                "  this command calls it rather than keeping a second copy. Run from\n"
                "  a checkout, or set TANDEM_RUNNER to the script.\n");
        return 2;
    }

    int status = run_script(runner, nargs, args);
    if (!watch) return status == 0 ? 0 : 1;

    if (cases.len == 0) {
        struct stat st;
        if (stat("tests/cases", &st) == 0 && S_ISDIR(st.st_mode)) collect("tests/cases", &cases);
    }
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
        run_script(runner, nargs, args);
        printf("\nwatching %d cases; Ctrl-C to stop\n", cases.len);
        fflush(stdout);
    }
}
