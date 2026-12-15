// The `process` host object (runtime/process.c): the running program's own
// arguments, working directory, standard streams and status, and the child
// processes it starts.
//
// Where `os` keeps C's shapes (fork, execv, waitpid, pipe), `process` keeps
// Node's: `process.argv`, `process.stdout.write(s)`, `process.exit(n)` and
// `spawn`/`wait` as a pair, so a program can start a child, keep working, and
// collect the child's streams when it is ready for them.
//
// The handle `spawn` returns is the child's pid. Both pipes, the exit status
// and the output stay in a small table keyed by that pid until `wait` collects
// them, so a child started here is never reaped twice and never leaks zombies
// unless the program exits without waiting.

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

#include "tandem.h"

static void proc_panic(const char *what, const char *detail) {
    char buf[512];
    snprintf(buf, sizeof buf, "%s: %s", what, detail);
    tandem_panic(buf, 0, 0);
}

static void proc_fail(const char *what, int err) {
    char buf[512];
    snprintf(buf, sizeof buf, "%s: %s", what, strerror(err));
    tandem_panic(buf, 0, 0);
}

static void proc_need(int argc, int want, const char *what) {
    if (argc < want)
        tandem_arity_error(what, want, 6, argc, 0, 0);
}

static Str *proc_str(Value v, const char *what) {
    if (!is_str(v)) {
        char buf[256];
        snprintf(buf, sizeof buf, "%s expects a string", what);
        tandem_panic(buf, 0, 0);
    }
    return as_str(v);
}

static long proc_int(Value v, const char *what) {
    double d = tandem_to_number(v, what, 0, 0);
    if (!(d == d) || d < -2147483648.0 || d > 2147483647.0)
        tandem_panic("process: the number is out of range", 0, 0);
    return (long)d;
}

// ---- growable buffers ----------------------------------------------------

typedef struct {
    char *data;
    size_t len, cap;
} Buf;

static void buf_add(Buf *b, const char *p, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->len + n + 1) cap *= 2;
        char *grown = (char *)realloc(b->data, cap);
        if (!grown) tandem_panic("process: out of memory", 0, 0);
        b->data = grown;
        b->cap = cap;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = 0;
}

typedef struct {
    char **v;
    size_t len, cap;
} StrVec;

static void sv_push(StrVec *s, char *owned) {
    if (s->len + 2 > s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 8;
        char **grown = (char **)realloc(s->v, cap * sizeof *grown);
        if (!grown) tandem_panic("process: out of memory", 0, 0);
        s->v = grown;
        s->cap = cap;
    }
    s->v[s->len++] = owned;
    s->v[s->len] = NULL;
}

static void sv_push_copy(StrVec *s, const char *p, size_t n) {
    char *copy = (char *)malloc(n + 1);
    if (!copy) tandem_panic("process: out of memory", 0, 0);
    memcpy(copy, p, n);
    copy[n] = 0;
    sv_push(s, copy);
}

static void sv_free(StrVec *s) {
    for (size_t i = 0; i < s->len; i++) free(s->v[i]);
    free(s->v);
    s->v = NULL;
    s->len = s->cap = 0;
}

// ---- started children ----------------------------------------------------
//
// One entry per child that has not been waited on. The table is small and
// searched by pid: a program starts a handful of children, not thousands.

typedef struct {
    bool used;
    pid_t pid;
    int out_fd, err_fd;
} Child;

static Child *children;
static size_t children_len, children_cap;

static Child *child_take(pid_t pid) {
    for (size_t i = 0; i < children_len; i++) {
        if (children[i].used && children[i].pid == pid) return &children[i];
    }
    return NULL;
}

static Child *child_add(pid_t pid, int out_fd, int err_fd) {
    for (size_t i = 0; i < children_len; i++) {
        if (!children[i].used) {
            children[i] = (Child){true, pid, out_fd, err_fd};
            return &children[i];
        }
    }
    if (children_len == children_cap) {
        size_t cap = children_cap ? children_cap * 2 : 4;
        Child *grown = (Child *)realloc(children, cap * sizeof *grown);
        if (!grown) tandem_panic("process: out of memory", 0, 0);
        children = grown;
        children_cap = cap;
    }
    children[children_len] = (Child){true, pid, out_fd, err_fd};
    return &children[children_len++];
}

// ---- spawn ---------------------------------------------------------------

static int close_quietly(int fd) {
    if (fd < 0) return 0;
    int rc;
    do {
        rc = close(fd);
    } while (rc != 0 && errno == EINTR);
    return rc;
}

// Builds the argv the child will see and starts it. Returns the pid; on a
// failed exec the child reports errno back through a close-on-exec pipe, so
// the failure arrives here instead of as an exit status of 127.
// `argv` is the child's argv, argv[0] included; this takes it over and frees
// it before returning.
static pid_t proc_spawn(const char *cmd, StrVec *argv, const char *cwd) {
    int out_pipe[2] = {-1, -1}, err_pipe[2] = {-1, -1}, status_pipe[2] = {-1, -1};
    if (pipe2(out_pipe, O_CLOEXEC) != 0 || pipe2(err_pipe, O_CLOEXEC) != 0 ||
        pipe2(status_pipe, O_CLOEXEC) != 0) {
        int err = errno;
        close_quietly(out_pipe[0]);
        close_quietly(out_pipe[1]);
        close_quietly(err_pipe[0]);
        close_quietly(err_pipe[1]);
        close_quietly(status_pipe[0]);
        close_quietly(status_pipe[1]);
        sv_free(argv);
        proc_fail("process.spawn", err);
    }

    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) {
        int err = errno;
        close_quietly(out_pipe[0]);
        close_quietly(out_pipe[1]);
        close_quietly(err_pipe[0]);
        close_quietly(err_pipe[1]);
        close_quietly(status_pipe[0]);
        close_quietly(status_pipe[1]);
        sv_free(argv);
        proc_fail("process.spawn", err);
    }
    if (pid == 0) {
        // Child: wires its own descriptors and execs. Nothing here allocates a
        // Tandem value, so it is safe after fork.
        close_quietly(out_pipe[0]);
        close_quietly(err_pipe[0]);
        close_quietly(status_pipe[0]);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) dup2(devnull, 0);
        dup2(out_pipe[1], 1);
        dup2(err_pipe[1], 2);
        if (cwd && chdir(cwd) != 0) {
            int err = errno;
            ssize_t ignored = write(status_pipe[1], &err, sizeof err);
            (void)ignored;
            _exit(127);
        }
        execvp(cmd, argv->v);
        int err = errno;
        ssize_t ignored = write(status_pipe[1], &err, sizeof err);
        (void)ignored;
        _exit(127);
    }

    close_quietly(out_pipe[1]);
    close_quietly(err_pipe[1]);
    close_quietly(status_pipe[1]);
    sv_free(argv);

    int child_err = 0;
    ssize_t got;
    do {
        got = read(status_pipe[0], &child_err, sizeof child_err);
    } while (got < 0 && errno == EINTR);
    close_quietly(status_pipe[0]);
    if (got == (ssize_t)sizeof child_err) {
        // The child never reached execv. Reap it and report the reason.
        int status;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        close_quietly(out_pipe[0]);
        close_quietly(err_pipe[0]);
        char buf[512];
        snprintf(buf, sizeof buf, "process.spawn: %s: %s", cmd, strerror(child_err));
        tandem_panic(buf, 0, 0);
    }
    child_add(pid, out_pipe[0], err_pipe[0]);
    return pid;
}

// ---- wait ----------------------------------------------------------------

static void drain(int fd, Buf *into) {
    char chunk[8192];
    for (;;) {
        ssize_t n = read(fd, chunk, sizeof chunk);
        if (n > 0) {
            buf_add(into, chunk, (size_t)n);
            continue;
        }
        if (n == 0) return;          // end of the stream
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return;
        return;                      // a read error ends the stream too
    }
}

static void proc_wait(pid_t pid, Buf *out, Buf *err, int *status_out) {
    Child *c = child_take(pid);
    if (!c) {
        char buf[128];
        snprintf(buf, sizeof buf, "process.wait: no child with pid %d", (int)pid);
        tandem_panic(buf, 0, 0);
    }
    struct pollfd fds[2] = {
        {c->out_fd, POLLIN, 0},
        {c->err_fd, POLLIN, 0},
    };
    int open = 0;
    for (int i = 0; i < 2; i++) {
        if (fds[i].fd >= 0) {
            int flags = fcntl(fds[i].fd, F_GETFL, 0);
            if (flags >= 0) fcntl(fds[i].fd, F_SETFL, flags | O_NONBLOCK);
            open++;
        }
    }
    // Both streams are drained together: a child that fills one pipe while the
    // other is read first would block forever.
    while (open > 0) {
        int ready = poll(fds, 2, -1);
        if (ready < 0) {
            if (errno == EINTR) continue;
            int err = errno;
            close_quietly(c->out_fd);
            close_quietly(c->err_fd);
            c->used = false;
            proc_fail("process.wait", err);
        }
        for (int i = 0; i < 2; i++) {
            if (fds[i].fd < 0) continue;
            if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            size_t before = i == 0 ? out->len : err->len;
            drain(fds[i].fd, i == 0 ? out : err);
            bool closed = (fds[i].revents & POLLHUP) != 0 ||
                          (i == 0 ? out->len : err->len) == before;
            if (closed) {
                close_quietly(fds[i].fd);
                fds[i].fd = -1;
                open--;
            }
        }
    }
    c->used = false;

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            status = 0;
            break;
        }
    }
    *status_out = status;
}

static Value result_object(int status, Buf *out, Buf *err) {
    Value o = tandem_objmap_new();
    if (WIFSIGNALED(status)) {
        const char *name = tandem_os_signal_name(WTERMSIG(status));
        tandem_objmap_set(o, "code", V_NULL);
        tandem_objmap_set(o, "signal", tandem_str_new(name, strlen(name)));
    } else {
        tandem_objmap_set(o, "code",
                          from_double((double)(WIFEXITED(status) ? WEXITSTATUS(status)
                                                                 : 0)));
        tandem_objmap_set(o, "signal", V_NULL);
    }
    tandem_objmap_set(o, "stdout",
                      tandem_str_new(out->data ? out->data : "", out->len));
    tandem_objmap_set(o, "stderr",
                      tandem_str_new(err->data ? err->data : "", err->len));
    return o;
}

// ---- signals -------------------------------------------------------------

// `"term"`, `"sigterm"` and `"SIGTERM"` name one signal. The name is upper-
// cased with the SIG prefix in `out`, which the caller sizes at 64 bytes.
static const char *proc_signal_key(Str *s, char *out) {
    size_t n = s->len < 60 ? s->len : 60;
    size_t at = 0;
    if (n < 3 || strncasecmp(s->data, "SIG", 3) != 0) {
        memcpy(out, "SIG", 3);
        at = 3;
    }
    for (size_t i = 0; i < n; i++)
        out[at + i] = (char)(s->data[i] >= 'a' && s->data[i] <= 'z'
                                 ? s->data[i] - 'a' + 'A'
                                 : s->data[i]);
    out[at + n] = 0;
    return out;
}

static int proc_signal(Value v, const char *what) {
    if (is_num(v)) return (int)proc_int(v, what);
    if (!is_str(v)) {
        char buf[256];
        snprintf(buf, sizeof buf, "%s expects a signal name or number", what);
        tandem_panic(buf, 0, 0);
    }
    Str *s = as_str(v);
    char name[64];
    proc_signal_key(s, name);
    Value table = tandem_os_signal_constants();
    if (!tandem_objmap_has(table, name)) {
        char buf[256];
        snprintf(buf, sizeof buf, "%s: unknown signal '%.*s'", what,
                 (int)(s->len < 60 ? s->len : 60), s->data);
        tandem_panic(buf, 0, 0);
    }
    return (int)tandem_to_number(tandem_objmap_get(table, name, 0, 0), what, 0, 0);
}

// ---- properties ----------------------------------------------------------

// The `process` properties that are the same reading as their `os` twin: the
// two namespaces report one process, not two.
static const char *const PROC_FROM_OS[] = {
    "argv", "argv0", "execPath", "execArgv", "pid", "ppid", "platform",
    "arch", "env", "release", "version", "versions", "title", "exitCode",
    "devNull", "EOL", "constants", "stdin", NULL,
};

Value tandem_process_prop(const char *name) {
    if (!strcmp(name, "stdout")) return HOST_STDOUT;
    if (!strcmp(name, "stderr")) return HOST_STDERR;
    if (!strcmp(name, "signals")) return tandem_os_signal_constants();
    for (int i = 0; PROC_FROM_OS[i]; i++) {
        if (!strcmp(name, PROC_FROM_OS[i])) return tandem_os_prop(name);
    }
    char buf[160];
    snprintf(buf, sizeof buf, "process has no property '%s'", name);
    tandem_panic(buf, 0, 0);
    return V_UNDEF;
}

Value tandem_process_stream_prop(Value self, const char *name) {
    // A stream is read for its descriptor and written through its method; the
    // bound method is what lets `process.stdout.write(s)` dispatch to the
    // right descriptor without a second host object per stream.
    if (!strcmp(name, "write"))
        return tandem_bound_new(
            self, self == HOST_STDERR ? M_PROCESS_STDERR_WRITE
                                      : M_PROCESS_STDOUT_WRITE);
    Value info = tandem_os_prop(self == HOST_STDERR ? "stderr" : "stdout");
    if (tandem_objmap_has(info, name)) return tandem_objmap_get(info, name, 0, 0);
    char buf[160];
    snprintf(buf, sizeof buf, "process.%s has no property '%s'",
             self == HOST_STDERR ? "stderr" : "stdout", name);
    tandem_panic(buf, 0, 0);
    return V_UNDEF;
}

// The spawn options Node has that this one does not honour. `os.spawn` and
// `os.exec` take them for programs that need env, stdin or a timeout.
static const char *const PROC_UNSUPPORTED_OPTIONS[] = {
    "env", "input", "shell", "stdio", "inherit", "detached",
    "timeout", "maxBuffer", "truncate", "uid", "gid", NULL,
};

// ---- dispatch ------------------------------------------------------------

static Value proc_write_stream(int fd, const char *what, int argc, Value a0) {
    proc_need(argc, 1, what);
    Str *s = proc_str(a0, what);
    fflush(NULL);
    size_t off = 0;
    while (off < s->len) {
        ssize_t n = write(fd, s->data + off, s->len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            proc_fail(what, errno);
        }
        off += (size_t)n;
    }
    return from_double((double)off);
}

Value tandem_process_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                            Value a3, Value a4, Value a5) {
    switch (id) {
        case M_PROCESS_STDOUT_WRITE:
            return proc_write_stream(1, "process.stdout.write", argc, a0);
        case M_PROCESS_STDERR_WRITE:
            return proc_write_stream(2, "process.stderr.write", argc, a0);
        case M_PROCESS_EXIT: {
            Value code = argc > 0 ? a0 : from_double(0);
            return tandem_os_method(M_OS_EXIT, 1, code, V_UNDEF, V_UNDEF,
                                    V_UNDEF, V_UNDEF, V_UNDEF);
        }
        case M_PROCESS_CWD:
            return tandem_os_method(M_OS_CWD, 0, V_UNDEF, V_UNDEF, V_UNDEF,
                                    V_UNDEF, V_UNDEF, V_UNDEF);
        case M_PROCESS_CHDIR:
            proc_need(argc, 1, "process.chdir");
            return tandem_os_method(M_OS_CHDIR, 1, a0, V_UNDEF, V_UNDEF,
                                    V_UNDEF, V_UNDEF, V_UNDEF);
        case M_PROCESS_KILL: {
            proc_need(argc, 1, "process.kill");
            pid_t pid = (pid_t)proc_int(a0, "process.kill pid");
            int sig = argc > 1 ? proc_signal(a1, "process.kill signal") : SIGTERM;
            if (kill(pid, sig) != 0) proc_fail("process.kill", errno);
            return V_TRUE;
        }
        case M_PROCESS_SIGNAL_NAME: {
            proc_need(argc, 1, "process.signalName");
            int sig = proc_signal(a0, "process.signalName");
            const char *name = tandem_os_signal_name(sig);
            if (!strcmp(name, "SIGUNKNOWN")) return V_NULL;
            return tandem_str_new(name, strlen(name));
        }
        case M_PROCESS_SIGNAL_NUMBER: {
            proc_need(argc, 1, "process.signalNumber");
            if (!is_str(a0))
                tandem_panic("process.signalNumber expects a signal name", 0, 0);
            char name[64];
            proc_signal_key(as_str(a0), name);
            Value table = tandem_os_signal_constants();
            if (!tandem_objmap_has(table, name)) return V_UNDEF;
            return tandem_objmap_get(table, name, 0, 0);
        }
        case M_PROCESS_SPAWN:
        case M_PROCESS_EXEC: {
            const char *what = id == M_PROCESS_EXEC ? "process.exec"
                                                    : "process.spawn";
            proc_need(argc, 1, what);
            Str *cmd = proc_str(a0, what);
            StrVec argv = {0};
            const char *cwd = NULL;
            char cwd_buf[4096];
            if (id == M_PROCESS_EXEC) {
                // The convenience form runs one shell command line.
                sv_push_copy(&argv, "/bin/sh", 7);
                sv_push_copy(&argv, "-c", 2);
                sv_push_copy(&argv, cmd->data, cmd->len);
            } else {
                sv_push_copy(&argv, cmd->data, cmd->len);
                if (argc > 1 && a1 != V_UNDEF && a1 != V_NULL) {
                    if (!is_arr(a1))
                        tandem_panic("process.spawn arguments must be an array", 0, 0);
                    Arr *list = as_arr(a1);
                    for (size_t i = 0; i < list->len; i++) {
                        Str *text = proc_str(list->data[i], "process.spawn argument");
                        sv_push_copy(&argv, text->data, text->len);
                    }
                }
                if (argc > 2 && a2 != V_UNDEF && a2 != V_NULL) {
                    // Node's spawn options are wider than what this spawn
                    // honours. A key it cannot honour is named rather than
                    // ignored, so a program never believes it set an
                    // environment or a timeout that went nowhere.
                    if (tandem_objmap_has(a2, "cwd")) {
                        Str *dir = proc_str(tandem_objmap_get(a2, "cwd", 0, 0),
                                            "process.spawn cwd");
                        size_t n = dir->len < sizeof cwd_buf - 1
                                       ? dir->len
                                       : sizeof cwd_buf - 1;
                        memcpy(cwd_buf, dir->data, n);
                        cwd_buf[n] = 0;
                        cwd = cwd_buf;
                    }
                    for (int i = 0; PROC_UNSUPPORTED_OPTIONS[i]; i++) {
                        if (!tandem_objmap_has(a2, PROC_UNSUPPORTED_OPTIONS[i]))
                            continue;
                        char buf[160];
                        snprintf(buf, sizeof buf,
                                 "process.spawn does not support the '%s' option",
                                 PROC_UNSUPPORTED_OPTIONS[i]);
                        tandem_panic(buf, 0, 0);
                    }
                }
            }
            pid_t pid = proc_spawn(id == M_PROCESS_EXEC ? "/bin/sh" : cmd->data, &argv,
                                   cwd);
            (void)a3;
            (void)a4;
            (void)a5;
            if (id == M_PROCESS_SPAWN) return from_double((double)pid);

            Buf out = {0}, err = {0};
            int status = 0;
            proc_wait(pid, &out, &err, &status);
            Value result = result_object(status, &out, &err);
            free(out.data);
            free(err.data);
            return result;
        }
        case M_PROCESS_WAIT: {
            proc_need(argc, 1, "process.wait");
            pid_t pid = (pid_t)proc_int(a0, "process.wait pid");
            Buf out = {0}, err = {0};
            int status = 0;
            proc_wait(pid, &out, &err, &status);
            Value result = result_object(status, &out, &err);
            free(out.data);
            free(err.data);
            return result;
        }
        default:
            tandem_panic("Type error: unknown process method", 0, 0);
            return V_UNDEF;
    }
}
