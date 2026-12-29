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
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

#include "tandem.h"

// ---- errors --------------------------------------------------------------
//
// A failure here is a Tandem exception, not a process exit: a program that
// starts an optional child, or collects a pid it no longer has, has to be able
// to catch the failure and carry on, exactly as it can with fs and os. The C
// helpers below park the message and jump back to the boundary in
// tandem_process_method; `proc_jmp` is null only if one is reached before that
// boundary exists, where the old hard failure is the honest fallback.

static __thread jmp_buf *proc_jmp;

// pipe2() is Linux-only; Darwin gets close-on-exec through fcntl. A child
// started here must not inherit the other children's pipes, so the flag is not
// optional and is applied by hand.
static int proc_pipe(int fds[2]) {
#ifdef __APPLE__
    if (pipe(fds) != 0) return -1;
    for (int i = 0; i < 2; i++) {
        if (fcntl(fds[i], F_SETFD, FD_CLOEXEC) != 0) {
            int err = errno;
            close(fds[0]);
            close(fds[1]);
            errno = err;
            return -1;
        }
    }
    return 0;
#else
    return pipe2(fds, O_CLOEXEC);
#endif
}

static void proc_raise(const char *msg) {
    tandem_throw(tandem_str_new(msg, strlen(msg)));
    if (proc_jmp) longjmp(*proc_jmp, 1);
    tandem_panic(msg, 0, 0);
}

// Node's name for an errno, which is what its child-process errors carry
// ("spawn /x ENOENT"), so a program that reads a message gets the same word.
static const char *proc_errno_name(int e) {
    switch (e) {
        case ENOENT: return "ENOENT";
        case EACCES: return "EACCES";
        case EPERM: return "EPERM";
        case ENOTDIR: return "ENOTDIR";
        case ENOEXEC: return "ENOEXEC";
        case E2BIG: return "E2BIG";
        case ELOOP: return "ELOOP";
        case ENOMEM: return "ENOMEM";
        case EMFILE: return "EMFILE";
        case ENFILE: return "ENFILE";
        case EAGAIN: return "EAGAIN";
        case EINVAL: return "EINVAL";
        case ESRCH: return "ESRCH";
        case EINTR: return "EINTR";
        case ETXTBSY: return "ETXTBSY";
        case EFAULT: return "EFAULT";
        case EIO: return "EIO";
        default: return "EIO";
    }
}

// `Error: <call> <CODE>` is Node's shape for a failed syscall on a child
// ("kill ESRCH"), so a program that reads the message gets the same words.
static void proc_fail_code(const char *what, int err) {
    char buf[512];
    snprintf(buf, sizeof buf, "Error: %s %s", what, proc_errno_name(err));
    proc_raise(buf);
}

static void proc_need(int argc, int want, const char *what) {
    if (argc >= want) return;
    char buf[192];
    snprintf(buf, sizeof buf, "'%s' expects at least %d argument%s but got %d",
             what, want, want == 1 ? "" : "s", argc);
    proc_raise(buf);
}

static Str *proc_str(Value v, const char *what) {
    if (!is_str(v)) {
        char buf[256];
        snprintf(buf, sizeof buf, "Type error: %s expects a string", what);
        proc_raise(buf);
    }
    return str_view(v);
}

static long proc_int(Value v, const char *what) {
    if (!is_num(v)) {
        char buf[256];
        snprintf(buf, sizeof buf, "Type error: %s expects a number", what);
        proc_raise(buf);
    }
    double d = to_double(v);
    if (!(d == d) || d < -2147483648.0 || d > 2147483647.0) {
        char buf[256];
        snprintf(buf, sizeof buf, "Range error: %s is out of range", what);
        proc_raise(buf);
    }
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
    // A UTF-8 character can straddle two pipe reads, so up to three bytes of an
    // unfinished sequence wait here for the next poll. Nothing else is kept:
    // what the program does not take stays in the pipe, and the child blocks.
    char out_tail[4], err_tail[4];
    int out_tail_len, err_tail_len;
    bool out_eof, err_eof;
    bool exited;
    int status;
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
    // The read ends are non-blocking from the start: poll must never wait, and
    // wait() sets the flag itself as well.
    for (int i = 0; i < 2; i++) {
        int fd = i == 0 ? out_fd : err_fd;
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    for (size_t i = 0; i < children_len; i++) {
        if (!children[i].used) {
            children[i] = (Child){0};
            children[i].used = true;
            children[i].pid = pid;
            children[i].out_fd = out_fd;
            children[i].err_fd = err_fd;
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
    children[children_len] = (Child){0};
    children[children_len].used = true;
    children[children_len].pid = pid;
    children[children_len].out_fd = out_fd;
    children[children_len].err_fd = err_fd;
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

// The environment object becomes the "K=V" list the child sees. Node's rules
// apply: a value is stringified, and an `undefined`/`null` value drops the
// variable rather than sending the word "undefined" to the child.
static StrVec proc_envp_from_value(Value env) {
    StrVec sv = {0};
    if (!is_objmap(env)) {
        proc_raise("Type error: process.spawn env expects an object");
        return sv;
    }
    ObjMap *o = (ObjMap *)to_ptr(env);
    for (uint32_t i = 0; i < o->len; i++) {
        Value v = o->vals[i];
        if (v == V_UNDEF || v == V_NULL) continue;
        Value text = is_str(v) ? v : tandem_str_from_value(v);
        Str *t = str_view(text);
        size_t klen = strlen(o->keys[i]);
        char *entry = (char *)malloc(klen + 1 + t->len + 1);
        if (!entry) tandem_panic("process: out of memory", 0, 0);
        memcpy(entry, o->keys[i], klen);
        entry[klen] = '=';
        memcpy(entry + klen + 1, t->data, t->len);
        entry[klen + 1 + t->len] = 0;
        sv_push(&sv, entry);
    }
    // An empty object is an empty environment, not an inherited one: the child
    // has to receive a list, or `envp->v == NULL` would mean "inherit".
    if (!sv.v) {
        sv.v = (char **)malloc(sizeof *sv.v);
        if (!sv.v) tandem_panic("process: out of memory", 0, 0);
        sv.v[0] = NULL;
        sv.cap = 1;
    }
    return sv;
}

// execvpe(3) resolves a bare program against the *caller's* PATH, but Node
// resolves a child against the PATH in the environment it was given, so
// `spawn("tool", [], { env: { PATH: "/opt/bin" } })` finds /opt/bin/tool. This
// searches the child's own list, and falls back to execvp's default path when
// that list carries no PATH at all.
static void proc_exec_child(const char *cmd, char **argv, char **envp) {
    if (!envp) {
        execvp(cmd, argv);
        return;
    }
    if (strchr(cmd, '/')) {
        execve(cmd, argv, envp);
        return;
    }
    const char *path = "/bin:/usr/bin";
    for (char **e = envp; *e; e++) {
        if (!strncmp(*e, "PATH=", 5)) {
            path = *e + 5;
            break;
        }
    }
    // execvp's own rule: report EACCES (or ENOEXEC) if a candidate existed but
    // could not be run, and ENOENT only when no candidate existed at all.
    int saved = ENOENT;
    const char *at = path;
    for (;;) {
        const char *end = strchr(at, ':');
        size_t n = end ? (size_t)(end - at) : strlen(at);
        char candidate[4096];
        size_t need = n + (n ? 1 : 0) + strlen(cmd) + 1;
        if (need <= sizeof candidate) {
            if (n) snprintf(candidate, sizeof candidate, "%.*s/%s", (int)n, at, cmd);
            else snprintf(candidate, sizeof candidate, "%s", cmd);
            execve(candidate, argv, envp);
            if (saved == ENOENT &&
                (errno == EACCES || errno == ENOEXEC || errno == ENOTDIR))
                saved = errno;
        }
        if (!end) break;
        at = end + 1;
    }
    errno = saved;
}

// Builds the argv the child will see and starts it. Returns the pid; on a
// failed exec the child reports errno back through a close-on-exec pipe, so
// the failure arrives here instead of as an exit status of 127.
// `argv` is the child's argv, argv[0] included; this takes it over and frees
// it before returning.
static pid_t proc_spawn(const char *cmd, StrVec *argv, const char *cwd,
                        StrVec *envp) {
    int out_pipe[2] = {-1, -1}, err_pipe[2] = {-1, -1}, status_pipe[2] = {-1, -1};
    if (proc_pipe(out_pipe) != 0 || proc_pipe(err_pipe) != 0 ||
        proc_pipe(status_pipe) != 0) {
        int err = errno;
        close_quietly(out_pipe[0]);
        close_quietly(out_pipe[1]);
        close_quietly(err_pipe[0]);
        close_quietly(err_pipe[1]);
        close_quietly(status_pipe[0]);
        close_quietly(status_pipe[1]);
        sv_free(argv);
        if (envp) sv_free(envp);
        proc_fail_code("spawn", err);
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
        if (envp) sv_free(envp);
        proc_fail_code("spawn", err);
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
        proc_exec_child(cmd, argv->v, envp ? envp->v : NULL);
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
        if (envp) sv_free(envp);
        char buf[512];
        snprintf(buf, sizeof buf, "Error: spawn %s %s", cmd, proc_errno_name(child_err));
        proc_raise(buf);
    }
    if (envp) sv_free(envp);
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

// How much of `p` is whole UTF-8. An unfinished sequence at the end (up to
// three bytes of one character) is held back for the next call, so a chunk a
// program inspects on its own is never half a character. Bytes that are not
// UTF-8 at all are passed through rather than held forever.
static size_t utf8_prefix_len(const char *p, size_t n) {
    size_t back = 0;
    for (size_t i = n; i > 0 && back < 4; back++) {
        unsigned char c = (unsigned char)p[i - 1];
        if ((c & 0xC0) != 0x80) {  // a lead byte, or ASCII
            size_t need = c < 0x80 ? 1
                          : (c & 0xE0) == 0xC0 ? 2
                          : (c & 0xF0) == 0xE0 ? 3
                          : (c & 0xF8) == 0xF0 ? 4
                                               : 0;
            if (need == 0) return n;
            return (n - (i - 1)) >= need ? n : i - 1;
        }
        i--;
    }
    return n;
}

// Takes what the pipe holds right now, up to `max` bytes, and appends the part
// that is whole UTF-8. At end of stream the tail is flushed as it stands: those
// bytes are the child's, and swallowing them would lose output.
static void poll_stream(Child *c, int which, long max, Buf *into) {
    int *fd = which == 0 ? &c->out_fd : &c->err_fd;
    char *tail = which == 0 ? c->out_tail : c->err_tail;
    int *tail_len = which == 0 ? &c->out_tail_len : &c->err_tail_len;
    bool *eof = which == 0 ? &c->out_eof : &c->err_eof;

    Buf raw = {0};
    if (*tail_len > 0) {
        buf_add(&raw, tail, (size_t)*tail_len);
        *tail_len = 0;
    }
    long got = 0;
    while (*fd >= 0 && !*eof && got < max) {
        char chunk[8192];
        size_t want = sizeof chunk;
        if ((long)want > max - got) want = (size_t)(max - got);
        ssize_t n = read(*fd, chunk, want);
        if (n > 0) {
            buf_add(&raw, chunk, (size_t)n);
            got += (long)n;
            continue;
        }
        if (n == 0) {
            *eof = true;
        } else if (errno == EINTR) {
            continue;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
            *eof = true;  // a read error ends the stream, as it does in wait
        } else {
            break;
        }
        close_quietly(*fd);
        *fd = -1;
    }
    size_t keep = *eof ? raw.len : utf8_prefix_len(raw.data ? raw.data : "", raw.len);
    if (keep) buf_add(into, raw.data, keep);
    if (raw.len > keep) {
        memcpy(tail, raw.data + keep, raw.len - keep);
        *tail_len = (int)(raw.len - keep);
    }
    free(raw.data);
}

// Reaps the child if it has finished, without waiting. `exited` and `status`
// outlive the poll so wait() can still report the status once.
static void poll_reap(Child *c) {
    if (c->exited) return;
    int status = 0;
    pid_t got = waitpid(c->pid, &status, WNOHANG);
    if (got == c->pid) {
        c->exited = true;
        c->status = status;
    } else if (got < 0 && errno != EINTR) {
        c->exited = true;
        c->status = 0;
    }
}

static void proc_wait(pid_t pid, Buf *out, Buf *err, int *status_out) {
    Child *c = child_take(pid);
    if (!c) {
        char buf[128];
        snprintf(buf, sizeof buf, "Error: process.wait: no child with pid %d", (int)pid);
        proc_raise(buf);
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
            proc_fail_code("process.wait", err);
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
    // Bytes a poll held back as half a character belong to this stream too, so
    // they go in front of what wait read: poll and wait mix byte-exact.
    for (int i = 0; i < 2; i++) {
        int *tail_len = i == 0 ? &c->out_tail_len : &c->err_tail_len;
        if (*tail_len <= 0) continue;
        Buf merged = {0};
        buf_add(&merged, i == 0 ? c->out_tail : c->err_tail, (size_t)*tail_len);
        Buf *src = i == 0 ? out : err;
        if (src->len) buf_add(&merged, src->data, src->len);
        free(src->data);
        *src = merged;
        *tail_len = 0;
    }
    c->used = false;

    // A poll may have reaped the child already; its status is the answer then.
    int status = c->status;
    if (!c->exited) {
        status = 0;
        while (waitpid(pid, &status, 0) < 0) {
            if (errno != EINTR) {
                status = 0;
                break;
            }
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
        snprintf(buf, sizeof buf, "Type error: %s expects a signal name or number",
                 what);
        proc_raise(buf);
    }
    Str *s = str_view(v);
    char name[64];
    proc_signal_key(s, name);
    Value table = tandem_os_signal_constants();
    if (!tandem_objmap_has(table, name)) {
        char buf[256];
        snprintf(buf, sizeof buf, "Error: %s: unknown signal '%.*s'", what,
                 (int)(s->len < 60 ? s->len : 60), s->data);
        proc_raise(buf);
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
// `os.exec` take them for programs that need stdin, a shell or a timeout.
static const char *const PROC_UNSUPPORTED_OPTIONS[] = {
    "input", "shell", "stdio", "inherit", "detached",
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
            proc_fail_code(what, errno);
        }
        off += (size_t)n;
    }
    return from_double((double)off);
}

static Value proc_dispatch(uint32_t id, int argc, Value a0, Value a1, Value a2,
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
            if (kill(pid, sig) != 0) proc_fail_code("kill", errno);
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
                proc_raise("Type error: process.signalNumber expects a signal name");
            char name[64];
            proc_signal_key(str_view(a0), name);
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
            StrVec envp = {0};
            bool with_env = false;
            if (id == M_PROCESS_EXEC) {
                // The convenience form runs one shell command line.
                sv_push_copy(&argv, "/bin/sh", 7);
                sv_push_copy(&argv, "-c", 2);
                sv_push_copy(&argv, cmd->data, cmd->len);
            } else {
                sv_push_copy(&argv, cmd->data, cmd->len);
                if (argc > 1 && a1 != V_UNDEF && a1 != V_NULL) {
                    if (!is_arr(a1))
                        proc_raise("Type error: process.spawn arguments must be an array");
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
                    if (tandem_objmap_has(a2, "env")) {
                        Value env = tandem_objmap_get(a2, "env", 0, 0);
                        if (env != V_UNDEF && env != V_NULL) {
                            // Checked before anything is built from it, so the
                            // argv list is released with the error.
                            if (!is_objmap(env)) {
                                sv_free(&argv);
                                proc_raise(
                                    "Type error: process.spawn env expects an object");
                            }
                            envp = proc_envp_from_value(env);
                            with_env = true;
                        }
                    }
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
                                 "Error: process.spawn does not support the '%s' option",
                                 PROC_UNSUPPORTED_OPTIONS[i]);
                        sv_free(&argv);
                        if (with_env) sv_free(&envp);
                        proc_raise(buf);
                    }
                }
            }
            pid_t pid = proc_spawn(id == M_PROCESS_EXEC ? "/bin/sh" : cmd->data, &argv,
                                   cwd, with_env ? &envp : NULL);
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
        case M_PROCESS_POLL: {
            proc_need(argc, 1, "process.poll");
            pid_t pid = (pid_t)proc_int(a0, "process.poll pid");
            long max = 65536;
            if (argc > 1 && a1 != V_UNDEF && a1 != V_NULL) {
                long want = proc_int(a1, "process.poll maxBytes");
                if (want <= 0)
                    proc_raise(
                        "Range error: process.poll maxBytes must be positive "
                        "(process.wait reads the rest)");
                max = want;
            }
            Child *c = child_take(pid);
            if (!c) {
                char buf[128];
                snprintf(buf, sizeof buf, "Error: process.poll: no child with pid %d",
                         (int)pid);
                proc_raise(buf);
            }
            Buf out = {0}, err = {0};
            poll_stream(c, 0, max, &out);
            poll_stream(c, 1, max, &err);
            poll_reap(c);

            Value o = tandem_objmap_new();
            tandem_objmap_set(o, "stdout",
                              tandem_str_new(out.data ? out.data : "", out.len));
            tandem_objmap_set(o, "stderr",
                              tandem_str_new(err.data ? err.data : "", err.len));
            free(out.data);
            free(err.data);
            if (!c->exited) {
                tandem_objmap_set(o, "code", V_UNDEF);
                tandem_objmap_set(o, "signal", V_UNDEF);
            } else if (WIFSIGNALED(c->status)) {
                const char *name = tandem_os_signal_name(WTERMSIG(c->status));
                tandem_objmap_set(o, "code", V_UNDEF);
                tandem_objmap_set(o, "signal", tandem_str_new(name, strlen(name)));
            } else {
                tandem_objmap_set(o, "code",
                                  from_double((double)(WIFEXITED(c->status)
                                                           ? WEXITSTATUS(c->status)
                                                           : 0)));
                tandem_objmap_set(o, "signal", V_UNDEF);
            }
            tandem_objmap_set(o, "done",
                              (c->exited && c->out_eof && c->err_eof) ? V_TRUE : V_FALSE);
            return o;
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
            proc_raise("Type error: unknown process method");
            return V_UNDEF;
    }
}

Value tandem_process_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                            Value a3, Value a4, Value a5) {
    Value tdm_out = V_UNDEF;
    if (tandem_tdm_try("process", id, argc, a0, a1, a2, a3, a4, a5, &tdm_out))
        return tdm_out;
    // The host-method boundary is also the exception boundary: an error raised
    // anywhere below it is parked as a Tandem exception and returns here.
    jmp_buf buf;
    jmp_buf *prev = proc_jmp;
    proc_jmp = &buf;
    if (setjmp(buf) != 0) {
        proc_jmp = prev;
        return V_UNDEF;
    }
    Value out = proc_dispatch(id, argc, a0, a1, a2, a3, a4, a5);
    proc_jmp = prev;
    return out;
}
