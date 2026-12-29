// The os host object: process, system and command APIs.
//
// Two lineages share one module:
//   - the C/POSIX process surface (getpid, fork, execv, waitpid, kill,
//     setrlimit, ...), which keeps C's shapes;
//   - the Node shapes (process.*, os.*, child_process.*): execSync, spawn,
//     platform, cpus, userInfo, ...
// Where the two names collide (platform, release, version), the property
// follows Node's `process` object and the kernel reading keeps a distinct
// method name (type, kernelRelease, kernelVersion).
//
// Blocking calls (system, popen, waitpid, fork) have C's blocking semantics.
// The promise-returning forms (exec, execFile, spawn) run the whole child on
// the worker pool, so the event loop keeps running while a command executes.
#define _GNU_SOURCE
#include "tandem.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <ifaddrs.h>
#include <limits.h>
#include <math.h>
#include <net/if.h>
#include <netinet/in.h>
#ifdef __APPLE__
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/mach_host.h>
#include <mach/vm_statistics.h>
#include <net/if_dl.h>
#include <sys/sysctl.h>
#else
#include <netpacket/packet.h>
#endif
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#ifndef __APPLE__
#include <sys/prctl.h>
#include <sys/sysinfo.h>
#endif
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// The project version, from the header the Makefile generates out of `VERSION`.
// A hand-built runtime -- a unit-test harness compiling these sources on its own
// -- has no such header and no version to report, so it says so instead of
// inventing one.
#if defined(__has_include)
#if __has_include("version.h")
#include "version.h"
#endif
#endif
#ifndef TANDEM_VERSION
#define TANDEM_VERSION "unknown"
#endif

#define OS_VERSION TANDEM_VERSION
#define OS_PATH_MAX 4096
#define OS_CAPTURE_DEFAULT (1u << 20)

// ---- platform shims -----------------------------------------------------
//
// The few POSIX calls whose names or shapes differ between Linux and Darwin.

#ifdef __APPLE__
// Darwin has no pipe2(); apply the same flags with fcntl.
static int os_pipe2(int fds[2], int flags) {
    if (pipe(fds) != 0) return -1;
    for (int i = 0; i < 2; i++) {
        if (flags & O_NONBLOCK)
            fcntl(fds[i], F_SETFL, fcntl(fds[i], F_GETFL) | O_NONBLOCK);
        if (flags & O_CLOEXEC) fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    }
    return 0;
}

// execvpe() is a GNU extension; walk PATH the same way execvp() does.
static int os_execvpe(const char *file, char *const argv[],
                      char *const envp[]) {
    if (strchr(file, '/')) return execve(file, argv, envp);
    const char *path = getenv("PATH");
    if (!path) path = "/usr/bin:/bin";
    int access_error = 0;
    const char *p = path;
    while (p && *p) {
        const char *colon = strchr(p, ':');
        size_t n = colon ? (size_t)(colon - p) : strlen(p);
        char buf[OS_PATH_MAX];
        if (n + strlen(file) + 2 < sizeof buf) {
            if (n == 0) snprintf(buf, sizeof buf, "./%s", file);
            else snprintf(buf, sizeof buf, "%.*s/%s", (int)n, p, file);
            execve(buf, argv, envp);
            if (errno == EACCES) access_error = 1;
            else if (errno != ENOENT && errno != ENOTDIR) return -1;
        }
        p = colon ? colon + 1 : NULL;
    }
    errno = access_error ? EACCES : ENOENT;
    return -1;
}

static int os_clearenv(void) {
    static char *empty[] = {NULL};
    *_NSGetEnviron() = empty;
    return 0;
}

static void os_set_proc_name(const char *name) {
    // Darwin has no prctl(PR_SET_NAME); os.title still reports os_title.
    (void)name;
}

// sysinfo() on Linux; the sysctl and Mach VM counters supply the same two
// numbers on Darwin.
static bool os_mem_sizes(double *total, double *avail) {
    int64_t mem = 0;
    size_t sz = sizeof mem;
    if (sysctlbyname("hw.memsize", &mem, &sz, NULL, 0) != 0) return false;
    *total = (double)mem;
    *avail = 0;
    mach_port_t host = mach_host_self();
    vm_size_t page = 0;
    vm_statistics64_data_t stats;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_page_size(host, &page) == KERN_SUCCESS &&
        host_statistics64(host, HOST_VM_INFO64, (host_info64_t)&stats,
                          &count) == KERN_SUCCESS)
        *avail = (double)(stats.free_count + stats.inactive_count) *
                 (double)page;
    mach_port_deallocate(mach_task_self(), host);
    return true;
}
#else
#define os_pipe2 pipe2
#define os_execvpe execvpe
#define os_clearenv clearenv
static void os_set_proc_name(const char *name) {
    (void)prctl(PR_SET_NAME, (char *)name, 0, 0, 0);
}
static bool os_mem_sizes(double *total, double *avail) {
    struct sysinfo si;
    if (sysinfo(&si) != 0) return false;
    *total = (double)si.totalram * (double)si.mem_unit;
    *avail = (double)si.freeram * (double)si.mem_unit;
    return true;
}
#endif

// ---- main() state --------------------------------------------------------

static int os_argc;
static char **os_argv;
static int os_exit_status;

void tandem_os_set_argv(int argc, char **argv) {
    os_argc = argc;
    os_argv = argv;
}

int tandem_os_exit_status(void) { return os_exit_status; }

// Exit handlers: Node's process.on('exit'). They run once, in reverse order,
// from main() on the normal path and from os.exit(); a handler is synchronous
// (an await inside it has no event loop left to resume on).
#define OS_MAX_EXIT_HANDLERS 128
static Value os_exit_handlers[OS_MAX_EXIT_HANDLERS];
static int os_exit_handler_count;
static bool os_exit_roots;
static bool os_exit_ran;

void tandem_os_run_exit_handlers(void) {
    if (os_exit_ran) return;
    os_exit_ran = true;
    while (os_exit_handler_count > 0) {
        Value fn = os_exit_handlers[--os_exit_handler_count];
        os_exit_handlers[os_exit_handler_count] = 0;
        Value none[1] = {V_UNDEF};
        tandem_call(fn, 0, none, 0, 0);
        if (tandem_exception_flag) {
            Value e = tandem_exception_take();
            Value text = tandem_str_from_value(e);
            tandem_where_exception(stderr);
            fprintf(stderr, "Uncaught exception in exit handler: %s\n",
                    str_view(text)->data);
            fflush(stderr);
        }
    }
}

// ---- errors -------------------------------------------------------------
//
// Like fs, the host-method entry point is an exception boundary: a helper
// deep in a call parks the message as a Tandem exception and jumps back.

static jmp_buf *os_jmp;

static void os_raise_msg(const char *msg) {
    tandem_throw(tandem_str_new(msg, strlen(msg)));
    if (os_jmp) longjmp(*os_jmp, 1);
    tandem_panic(msg, 0, 0);
}

static const char *os_errno_name(int e) {
    switch (e) {
        case EPERM: return "EPERM";
        case ENOENT: return "ENOENT";
        case ESRCH: return "ESRCH";
        case EINTR: return "EINTR";
        case EIO: return "EIO";
        case ENXIO: return "ENXIO";
        case E2BIG: return "E2BIG";
        case ENOEXEC: return "ENOEXEC";
        case EBADF: return "EBADF";
        case ECHILD: return "ECHILD";
        case EAGAIN: return "EAGAIN";
        case ENOMEM: return "ENOMEM";
        case EACCES: return "EACCES";
        case EFAULT: return "EFAULT";
        case EBUSY: return "EBUSY";
        case EEXIST: return "EEXIST";
        case EXDEV: return "EXDEV";
        case ENODEV: return "ENODEV";
        case ENOTDIR: return "ENOTDIR";
        case EISDIR: return "EISDIR";
        case EINVAL: return "EINVAL";
        case ENFILE: return "ENFILE";
        case EMFILE: return "EMFILE";
        case ENOTTY: return "ENOTTY";
        case ETXTBSY: return "ETXTBSY";
        case EFBIG: return "EFBIG";
        case ENOSPC: return "ENOSPC";
        case ESPIPE: return "ESPIPE";
        case EROFS: return "EROFS";
        case EMLINK: return "EMLINK";
        case EPIPE: return "EPIPE";
        case ENAMETOOLONG: return "ENAMETOOLONG";
        case ENOSYS: return "ENOSYS";
        case ENOTEMPTY: return "ENOTEMPTY";
        case ELOOP: return "ELOOP";
        case EOVERFLOW: return "EOVERFLOW";
        case ETIMEDOUT: return "ETIMEDOUT";
        case ERANGE: return "ERANGE";
        case ENOTSOCK: return "ENOTSOCK";
        case ECONNREFUSED: return "ECONNREFUSED";
        case ECONNRESET: return "ECONNRESET";
        case EADDRINUSE: return "EADDRINUSE";
        default: return "EIO";
    }
}

static void os_fail(const char *op, int err) {
    char buf[512];
    snprintf(buf, sizeof buf, "Error: %s: %s, %s", os_errno_name(err),
             strerror(err), op);
    os_raise_msg(buf);
}

static void os_need(int argc, int n, const char *name) {
    if (argc >= n) return;
    char buf[192];
    snprintf(buf, sizeof buf, "'%s' expects at least %d argument%s but got %d",
             name, n, n == 1 ? "" : "s", argc);
    os_raise_msg(buf);
}

// ---- value helpers ------------------------------------------------------

static Value os_str_value(const char *s) { return tandem_str_new(s, strlen(s)); }
static Value os_str_n(const char *s, size_t n) { return tandem_str_new(s, n); }

static void os_obj_num(Value o, const char *k, double n) {
    tandem_objmap_set(o, k, from_double(n));
}
static void os_obj_bool(Value o, const char *k, bool b) {
    tandem_objmap_set(o, k, b ? V_TRUE : V_FALSE);
}
static void os_obj_str(Value o, const char *k, const char *s) {
    tandem_objmap_set(o, k, os_str_value(s));
}
static void os_obj_str_n(Value o, const char *k, const char *s, size_t n) {
    tandem_objmap_set(o, k, os_str_n(s, n));
}
static void os_obj_null(Value o, const char *k) {
    tandem_objmap_set(o, k, V_NULL);
}

static const char *os_arg_string(Value v, const char *what) {
    if (!is_str(v)) {
        char buf[256];
        snprintf(buf, sizeof buf, "Type error: %s expects a string", what);
        os_raise_msg(buf);
        return "";
    }
    return str_view(v)->data;
}

static double os_arg_number(Value v, const char *what) {
    if (!is_num(v)) {
        char buf[256];
        snprintf(buf, sizeof buf, "Type error: %s expects a number", what);
        os_raise_msg(buf);
        return 0;
    }
    return to_double(v);
}

static int os_arg_int(Value v, const char *what, int lo, int hi) {
    double d = os_arg_number(v, what);
    if (!(d >= (double)lo && d <= (double)hi)) {
        char buf[256];
        snprintf(buf, sizeof buf, "Range error: %s is out of range", what);
        os_raise_msg(buf);
        return lo;
    }
    return (int)d;
}

static bool os_opt_has(Value opts, const char *key) {
    return is_objmap(opts) && tandem_objmap_has(opts, key);
}

static Value os_opt_get(Value opts, const char *key) {
    return tandem_objmap_get(opts, key, 0, 0);
}

static bool os_opt_bool(Value opts, const char *key, bool def) {
    if (!os_opt_has(opts, key)) return def;
    return tandem_truthy(os_opt_get(opts, key));
}

static int os_opt_int(Value opts, const char *key, int def, const char *what,
                      int lo, int hi) {
    if (!os_opt_has(opts, key)) return def;
    return os_arg_int(os_opt_get(opts, key), what, lo, hi);
}

static bool os_callable(Value v) {
    if (!is_ptr(v)) return false;
    uint32_t tag = ((Obj *)to_ptr(v))->tag;
    return tag == T_FN || tag == T_BOUND || tag == T_MBOUND || tag == T_PARTIAL;
}

// ---- growable C strings --------------------------------------------------

typedef struct {
    char **v;
    int len, cap;
} StrVec;

static void sv_push(StrVec *s, const char *text) {
    if (s->len + 2 > s->cap) {
        int cap = s->cap ? s->cap * 2 : 8;
        char **grown = (char **)realloc(s->v, (size_t)cap * sizeof *grown);
        if (!grown) os_raise_msg("Error: ENOMEM: out of memory");
        s->v = grown;
        s->cap = cap;
    }
    s->v[s->len] = strdup(text);
    if (!s->v[s->len]) os_raise_msg("Error: ENOMEM: out of memory");
    s->len++;
    s->v[s->len] = NULL;
}

static void sv_push_owned(StrVec *s, char *text) {
    if (!text) os_raise_msg("Error: ENOMEM: out of memory");
    if (s->len + 2 > s->cap) {
        int cap = s->cap ? s->cap * 2 : 8;
        char **grown = (char **)realloc(s->v, (size_t)cap * sizeof *grown);
        if (!grown) {
            free(text);
            os_raise_msg("Error: ENOMEM: out of memory");
        }
        s->v = grown;
        s->cap = cap;
    }
    s->v[s->len++] = text;
    s->v[s->len] = NULL;
}

static void sv_free(StrVec *s) {
    for (int i = 0; i < s->len; i++) free(s->v[i]);
    free(s->v);
    s->v = NULL;
    s->len = s->cap = 0;
}

// ---- small file reader (for /proc and friends) ---------------------------

static char *os_slurp(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    size_t cap = 8192, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        close(fd);
        return NULL;
    }
    for (;;) {
        if (len + 1 >= cap) {
            cap *= 2;
            char *grown = (char *)realloc(buf, cap);
            if (!grown) {
                free(buf);
                close(fd);
                return NULL;
            }
            buf = grown;
        }
        ssize_t n = read(fd, buf + len, cap - len - 1);
        if (n < 0) {
            if (errno == EINTR) continue;
            free(buf);
            close(fd);
            return NULL;
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    close(fd);
    buf[len] = 0;
    return buf;
}

static double os_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static double os_timeval_seconds(struct timeval tv) {
    return (double)tv.tv_sec + (double)tv.tv_usec / 1e6;
}

// ---- uname-derived names ------------------------------------------------

static const char *os_platform_name(const char *sysname) {
    static char buf[64];
    size_t n = strlen(sysname);
    if (n >= sizeof buf) n = sizeof buf - 1;
    for (size_t i = 0; i < n; i++) buf[i] = (char)tolower((unsigned char)sysname[i]);
    buf[n] = 0;
    return buf;
}

static const char *os_arch_name(const char *machine) {
    if (!strcmp(machine, "x86_64") || !strcmp(machine, "amd64")) return "x64";
    if (!strcmp(machine, "i386") || !strcmp(machine, "i486") ||
        !strcmp(machine, "i586") || !strcmp(machine, "i686"))
        return "ia32";
    if (!strcmp(machine, "aarch64") || !strcmp(machine, "arm64")) return "arm64";
    if (!strncmp(machine, "arm", 3)) return "arm";
    if (!strncmp(machine, "ppc64", 5)) return "ppc64";
    if (!strncmp(machine, "ppc", 3)) return "ppc";
    if (!strncmp(machine, "s390", 4)) return "s390x";
    if (!strncmp(machine, "riscv64", 7)) return "riscv64";
    if (!strncmp(machine, "mips", 4)) return "mips";
    return machine;
}

static const char *os_signal_name(int sig) {
    switch (sig) {
#ifdef SIGHUP
        case SIGHUP: return "SIGHUP";
#endif
#ifdef SIGINT
        case SIGINT: return "SIGINT";
#endif
#ifdef SIGQUIT
        case SIGQUIT: return "SIGQUIT";
#endif
#ifdef SIGILL
        case SIGILL: return "SIGILL";
#endif
#ifdef SIGTRAP
        case SIGTRAP: return "SIGTRAP";
#endif
#ifdef SIGABRT
        case SIGABRT: return "SIGABRT";
#endif
#ifdef SIGBUS
        case SIGBUS: return "SIGBUS";
#endif
#ifdef SIGFPE
        case SIGFPE: return "SIGFPE";
#endif
#ifdef SIGKILL
        case SIGKILL: return "SIGKILL";
#endif
#ifdef SIGUSR1
        case SIGUSR1: return "SIGUSR1";
#endif
#ifdef SIGSEGV
        case SIGSEGV: return "SIGSEGV";
#endif
#ifdef SIGUSR2
        case SIGUSR2: return "SIGUSR2";
#endif
#ifdef SIGPIPE
        case SIGPIPE: return "SIGPIPE";
#endif
#ifdef SIGALRM
        case SIGALRM: return "SIGALRM";
#endif
#ifdef SIGTERM
        case SIGTERM: return "SIGTERM";
#endif
#ifdef SIGCHLD
        case SIGCHLD: return "SIGCHLD";
#endif
#ifdef SIGCONT
        case SIGCONT: return "SIGCONT";
#endif
#ifdef SIGSTOP
        case SIGSTOP: return "SIGSTOP";
#endif
#ifdef SIGTSTP
        case SIGTSTP: return "SIGTSTP";
#endif
#ifdef SIGWINCH
        case SIGWINCH: return "SIGWINCH";
#endif
        default: return "SIGUNKNOWN";
    }
}

const char *tandem_os_signal_name(int sig) { return os_signal_name(sig); }

// ---- process metadata values -------------------------------------------

static Value os_uname_object(void) {
    struct utsname u;
    if (uname(&u) != 0) os_fail("uname", errno);
    Value o = tandem_objmap_new();
    os_obj_str(o, "sysname", u.sysname);
    os_obj_str(o, "nodename", u.nodename);
    os_obj_str(o, "release", u.release);
    os_obj_str(o, "version", u.version);
    os_obj_str(o, "machine", u.machine);
#if defined(_GNU_SOURCE) && !defined(__APPLE__)
    os_obj_str(o, "domainname", u.domainname);
#endif
    return o;
}

static Value os_hostname_value(void) {
    char buf[256];
    if (gethostname(buf, sizeof buf) != 0) os_fail("gethostname", errno);
    buf[sizeof buf - 1] = 0;
    return os_str_value(buf);
}

static const char *os_home_dir(void) {
    const char *home = getenv("HOME");
    if (home && *home) return home;
    struct passwd *pw = getpwuid(getuid());
    return pw && pw->pw_dir ? pw->pw_dir : "/";
}

static const char *os_tmp_dir(void) {
    const char *tmp = getenv("TMPDIR");
    return tmp && *tmp ? tmp : "/tmp";
}

static Value os_env_object(void) {
    extern char **environ;
    Value o = tandem_objmap_new();
    for (char **e = environ; e && *e; e++) {
        const char *eq = strchr(*e, '=');
        if (!eq || eq == *e) continue;
        char key[256];
        size_t n = (size_t)(eq - *e);
        if (n >= sizeof key) continue;
        memcpy(key, *e, n);
        key[n] = 0;
        tandem_objmap_set(o, key, os_str_n(eq + 1, strlen(eq + 1)));
    }
    return o;
}

static Value os_argv_value(void) {
    Value arr = tandem_array_new(os_argc > 0 ? (size_t)os_argc : 1);
    for (int i = 0; i < os_argc; i++)
        tandem_array_push(arr, os_str_value(os_argv[i]));
    return arr;
}

static Value os_exec_path_value(void) {
    char buf[OS_PATH_MAX];
#ifdef __APPLE__
    uint32_t size = (uint32_t)sizeof buf;
    if (_NSGetExecutablePath(buf, &size) == 0) {
        char resolved[OS_PATH_MAX];
        if (realpath(buf, resolved)) return os_str_value(resolved);
        return os_str_value(buf);
    }
#else
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n > 0) return os_str_n(buf, (size_t)n);
#endif
    if (os_argc > 0) return os_str_value(os_argv[0]);
    return os_str_value("");
}

static char os_title[64];

static Value os_title_value(void) {
    if (os_title[0]) return os_str_value(os_title);
#ifdef __APPLE__
    const char *prog = getprogname();
    return os_str_value(prog ? prog : "");
#else
    char buf[64] = "";
    FILE *f = fopen("/proc/self/comm", "r");
    if (f) {
        if (fgets(buf, sizeof buf, f)) {
            size_t n = strlen(buf);
            while (n && (buf[n - 1] == '\n' || buf[n - 1] == ' ')) buf[--n] = 0;
        }
        fclose(f);
    }
    return os_str_value(buf);
#endif
}

static Value os_versions_object(void) {
    Value o = tandem_objmap_new();
    os_obj_str(o, "tandem", OS_VERSION);
    struct utsname u;
    if (uname(&u) == 0) {
        os_obj_str(o, "kernel", u.release);
        os_obj_str(o, "sysname", u.sysname);
        os_obj_str(o, "machine", u.machine);
    }
    return o;
}

// Node's os.cpus(): one object per logical CPU with model, speed (MHz) and
// cumulative times in milliseconds.
static void os_cpuinfo_parse(const char *info, char models[][128], double *speeds,
                             int max) {
    for (int i = 0; i < max; i++) {
        models[i][0] = 0;
        speeds[i] = 0;
    }
    if (!info) return;
    int cur = -1;
    const char *p = info;
    while (p && *p) {
        const char *end = strchr(p, '\n');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n > 9 && !strncmp(p, "processor", 9)) {
            const char *c = memchr(p, ':', n);
            if (c) cur = atoi(c + 1);
        } else if (cur >= 0 && cur < max && n > 10 &&
                   !strncmp(p, "model name", 10)) {
            const char *c = memchr(p, ':', n);
            if (c) {
                c++;
                while (*c == ' ' || *c == '\t') c++;
                size_t len = strlen(c);
                if (len >= 128) len = 127;
                memcpy(models[cur], c, len);
                models[cur][len] = 0;
            }
        } else if (cur >= 0 && cur < max && n > 7 &&
                   !strncmp(p, "cpu MHz", 7)) {
            const char *c = memchr(p, ':', n);
            if (c) speeds[cur] = atof(c + 1);
        }
        p = end ? end + 1 : NULL;
    }
}

static Value os_cpus_value(void) {
#ifdef __APPLE__
    // /proc does not exist on Darwin: logical CPU count, brand string and
    // frequency come from sysctl, and the load ticks from the Mach host.
    int ncpu = 1;
    size_t sz = sizeof ncpu;
    if (sysctlbyname("hw.logicalcpu", &ncpu, &sz, NULL, 0) != 0 || ncpu < 1)
        ncpu = 1;
    char model[128] = "Apple";
    sz = sizeof model;
    sysctlbyname("machdep.cpu.brand_string", model, &sz, NULL, 0);
    double mhz = 0;
    uint64_t freq = 0;
    sz = sizeof freq;
    if (sysctlbyname("hw.cpufrequency_max", &freq, &sz, NULL, 0) == 0)
        mhz = (double)freq / 1e6;
    long hz = sysconf(_SC_CLK_TCK);
    if (hz <= 0) hz = 100;
    const double ms = 1000.0 / (double)hz;
    double user = 0, nice = 0, sys = 0, idle = 0;
    host_cpu_load_info_data_t load;
    mach_msg_type_number_t lc = HOST_CPU_LOAD_INFO_COUNT;
    mach_port_t host = mach_host_self();
    if (host_statistics(host, HOST_CPU_LOAD_INFO, (host_info_t)&load,
                        &lc) == KERN_SUCCESS) {
        user = (double)load.cpu_ticks[CPU_STATE_USER] * ms;
        nice = (double)load.cpu_ticks[CPU_STATE_NICE] * ms;
        sys = (double)load.cpu_ticks[CPU_STATE_SYSTEM] * ms;
        idle = (double)load.cpu_ticks[CPU_STATE_IDLE] * ms;
    }
    mach_port_deallocate(mach_task_self(), host);
    Value out = tandem_array_new((size_t)ncpu);
    for (int i = 0; i < ncpu; i++) {
        Value o = tandem_objmap_new();
        os_obj_str(o, "model", model);
        os_obj_num(o, "speed", mhz);
        Value times = tandem_objmap_new();
        os_obj_num(times, "user", user);
        os_obj_num(times, "nice", nice);
        os_obj_num(times, "sys", sys);
        os_obj_num(times, "idle", idle);
        os_obj_num(times, "irq", 0);
        tandem_objmap_set(o, "times", times);
        tandem_array_push(out, o);
    }
    return out;
#else
    char *info = os_slurp("/proc/cpuinfo");
    char *stat = os_slurp("/proc/stat");
    long hz = sysconf(_SC_CLK_TCK);
    if (hz <= 0) hz = 100;

    int max_cpus = 1024;
    char(*models)[128] = (char(*)[128])calloc((size_t)max_cpus, 128);
    double *speeds = (double *)calloc((size_t)max_cpus, sizeof *speeds);
    if (!models || !speeds) {
        free(models);
        free(speeds);
        free(info);
        free(stat);
        os_raise_msg("Error: ENOMEM: out of memory");
    }
    os_cpuinfo_parse(info, models, speeds, max_cpus);

    Value out = tandem_array_new(8);
    if (stat) {
        char *line = stat;
        while (line && *line) {
            char *nl = strchr(line, '\n');
            if (nl) *nl = 0;
            if (!strncmp(line, "cpu", 3) && isdigit((unsigned char)line[3])) {
                int idx = -1;
                unsigned long long user = 0, nice = 0, sys = 0, idle = 0;
                unsigned long long iowait = 0, irq = 0, softirq = 0, steal = 0;
                int fields = sscanf(line, "cpu%d %llu %llu %llu %llu %llu %llu %llu %llu",
                                    &idx, &user, &nice, &sys, &idle, &iowait, &irq,
                                    &softirq, &steal);
                if (fields >= 5) {
                    Value o = tandem_objmap_new();
                    const char *model = "unknown";
                    double mhz = 0;
                    if (idx >= 0 && idx < max_cpus && models[idx][0]) {
                        model = models[idx];
                        mhz = speeds[idx];
                    } else {
                        for (int k = 0; k < max_cpus; k++)
                            if (models[k][0]) {
                                model = models[k];
                                mhz = speeds[k];
                                break;
                            }
                    }
                    os_obj_str(o, "model", model);
                    os_obj_num(o, "speed", mhz);
                    Value times = tandem_objmap_new();
                    const double ms = 1000.0 / (double)hz;
                    os_obj_num(times, "user", (double)user * ms);
                    os_obj_num(times, "nice", (double)nice * ms);
                    os_obj_num(times, "sys", (double)sys * ms);
                    os_obj_num(times, "idle", (double)idle * ms);
                    os_obj_num(times, "irq", (double)(irq + softirq) * ms);
                    tandem_objmap_set(o, "times", times);
                    tandem_array_push(out, o);
                }
            }
            line = nl ? nl + 1 : NULL;
        }
    }
    free(models);
    free(speeds);
    free(info);
    free(stat);
    return out;
#endif
}

static Value os_loadavg_value(void) {
    double avg[3] = {0, 0, 0};
    int n = getloadavg(avg, 3);
    if (n < 0) n = 0;
    Value arr = tandem_array_new((size_t)(n ? n : 3));
    for (int i = 0; i < 3; i++) tandem_array_push(arr, from_double(avg[i]));
    return arr;
}

static double os_totalmem_value(void) {
    double total = 0, avail = 0;
    if (!os_mem_sizes(&total, &avail)) os_fail("sysinfo", errno);
    return total;
}

static double os_freemem_value(void) {
    double total = 0, avail = 0;
    if (!os_mem_sizes(&total, &avail)) os_fail("sysinfo", errno);
    return avail;
}

static Value os_uptime_value(void) {
    struct timespec ts;
#ifdef CLOCK_BOOTTIME
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0)
        return from_double((double)ts.tv_sec + (double)ts.tv_nsec / 1e9);
#endif
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return from_double((double)ts.tv_sec + (double)ts.tv_nsec / 1e9);
    char *text = os_slurp("/proc/uptime");
    double up = text ? atof(text) : 0;
    free(text);
    return from_double(up);
}

static Value os_hrtime_value(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    Value arr = tandem_array_new(2);
    tandem_array_push(arr, from_double((double)ts.tv_sec));
    tandem_array_push(arr, from_double((double)ts.tv_nsec));
    return arr;
}

static Value os_hrtime_bigint_value(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    char buf[48];
    snprintf(buf, sizeof buf, "%lld%09ld", (long long)ts.tv_sec, ts.tv_nsec);
    return os_str_value(buf);
}

// ---- props --------------------------------------------------------------

#define OS_CONST_NUM(obj, name) os_obj_num((obj), #name, (double)(name))
#define OS_CONST_SIGNAL(obj, name)                                            \
    do {                                                                      \
        os_obj_num((obj), #name, (double)(name));                              \
    } while (0)

// The SIG* name-to-number map, shared by `os.constants.signals` and
// `process.signals` so both report the same names.
static Value os_signals_object(void) {
    Value signals = tandem_objmap_new();
#ifdef SIGHUP
    OS_CONST_SIGNAL(signals, SIGHUP);
#endif
#ifdef SIGINT
    OS_CONST_SIGNAL(signals, SIGINT);
#endif
#ifdef SIGQUIT
    OS_CONST_SIGNAL(signals, SIGQUIT);
#endif
#ifdef SIGILL
    OS_CONST_SIGNAL(signals, SIGILL);
#endif
#ifdef SIGTRAP
    OS_CONST_SIGNAL(signals, SIGTRAP);
#endif
#ifdef SIGABRT
    OS_CONST_SIGNAL(signals, SIGABRT);
#endif
#ifdef SIGBUS
    OS_CONST_SIGNAL(signals, SIGBUS);
#endif
#ifdef SIGFPE
    OS_CONST_SIGNAL(signals, SIGFPE);
#endif
#ifdef SIGKILL
    OS_CONST_SIGNAL(signals, SIGKILL);
#endif
#ifdef SIGUSR1
    OS_CONST_SIGNAL(signals, SIGUSR1);
#endif
#ifdef SIGSEGV
    OS_CONST_SIGNAL(signals, SIGSEGV);
#endif
#ifdef SIGUSR2
    OS_CONST_SIGNAL(signals, SIGUSR2);
#endif
#ifdef SIGPIPE
    OS_CONST_SIGNAL(signals, SIGPIPE);
#endif
#ifdef SIGALRM
    OS_CONST_SIGNAL(signals, SIGALRM);
#endif
#ifdef SIGTERM
    OS_CONST_SIGNAL(signals, SIGTERM);
#endif
#ifdef SIGSTKFLT
    OS_CONST_SIGNAL(signals, SIGSTKFLT);
#endif
#ifdef SIGCHLD
    OS_CONST_SIGNAL(signals, SIGCHLD);
#endif
#ifdef SIGCONT
    OS_CONST_SIGNAL(signals, SIGCONT);
#endif
#ifdef SIGSTOP
    OS_CONST_SIGNAL(signals, SIGSTOP);
#endif
#ifdef SIGTSTP
    OS_CONST_SIGNAL(signals, SIGTSTP);
#endif
#ifdef SIGTTIN
    OS_CONST_SIGNAL(signals, SIGTTIN);
#endif
#ifdef SIGTTOU
    OS_CONST_SIGNAL(signals, SIGTTOU);
#endif
#ifdef SIGURG
    OS_CONST_SIGNAL(signals, SIGURG);
#endif
#ifdef SIGXCPU
    OS_CONST_SIGNAL(signals, SIGXCPU);
#endif
#ifdef SIGXFSZ
    OS_CONST_SIGNAL(signals, SIGXFSZ);
#endif
#ifdef SIGVTALRM
    OS_CONST_SIGNAL(signals, SIGVTALRM);
#endif
#ifdef SIGPROF
    OS_CONST_SIGNAL(signals, SIGPROF);
#endif
#ifdef SIGWINCH
    OS_CONST_SIGNAL(signals, SIGWINCH);
#endif
#ifdef SIGIO
    OS_CONST_SIGNAL(signals, SIGIO);
#endif
#ifdef SIGPWR
    OS_CONST_SIGNAL(signals, SIGPWR);
#endif
#ifdef SIGSYS
    OS_CONST_SIGNAL(signals, SIGSYS);
#endif
    return signals;
}

Value tandem_os_signal_constants(void) { return os_signals_object(); }

static Value os_constants_object(void) {
    Value c = tandem_objmap_new();
    tandem_objmap_set(c, "signals", os_signals_object());

    Value errno_obj = tandem_objmap_new();
#ifdef E2BIG
    OS_CONST_NUM(errno_obj, E2BIG);
#endif
#ifdef EACCES
    OS_CONST_NUM(errno_obj, EACCES);
#endif
#ifdef EADDRINUSE
    OS_CONST_NUM(errno_obj, EADDRINUSE);
#endif
#ifdef EBADF
    OS_CONST_NUM(errno_obj, EBADF);
#endif
#ifdef EBUSY
    OS_CONST_NUM(errno_obj, EBUSY);
#endif
#ifdef ECHILD
    OS_CONST_NUM(errno_obj, ECHILD);
#endif
#ifdef ECONNREFUSED
    OS_CONST_NUM(errno_obj, ECONNREFUSED);
#endif
#ifdef ECONNRESET
    OS_CONST_NUM(errno_obj, ECONNRESET);
#endif
#ifdef EEXIST
    OS_CONST_NUM(errno_obj, EEXIST);
#endif
#ifdef EFAULT
    OS_CONST_NUM(errno_obj, EFAULT);
#endif
#ifdef EFBIG
    OS_CONST_NUM(errno_obj, EFBIG);
#endif
#ifdef EINTR
    OS_CONST_NUM(errno_obj, EINTR);
#endif
#ifdef EINVAL
    OS_CONST_NUM(errno_obj, EINVAL);
#endif
#ifdef EIO
    OS_CONST_NUM(errno_obj, EIO);
#endif
#ifdef EISDIR
    OS_CONST_NUM(errno_obj, EISDIR);
#endif
#ifdef EMFILE
    OS_CONST_NUM(errno_obj, EMFILE);
#endif
#ifdef ENAMETOOLONG
    OS_CONST_NUM(errno_obj, ENAMETOOLONG);
#endif
#ifdef ENFILE
    OS_CONST_NUM(errno_obj, ENFILE);
#endif
#ifdef ENOENT
    OS_CONST_NUM(errno_obj, ENOENT);
#endif
#ifdef ENOEXEC
    OS_CONST_NUM(errno_obj, ENOEXEC);
#endif
#ifdef ENOMEM
    OS_CONST_NUM(errno_obj, ENOMEM);
#endif
#ifdef ENOSPC
    OS_CONST_NUM(errno_obj, ENOSPC);
#endif
#ifdef ENOTDIR
    OS_CONST_NUM(errno_obj, ENOTDIR);
#endif
#ifdef ENOTEMPTY
    OS_CONST_NUM(errno_obj, ENOTEMPTY);
#endif
#ifdef ENOTSOCK
    OS_CONST_NUM(errno_obj, ENOTSOCK);
#endif
#ifdef EPERM
    OS_CONST_NUM(errno_obj, EPERM);
#endif
#ifdef EPIPE
    OS_CONST_NUM(errno_obj, EPIPE);
#endif
#ifdef ERANGE
    OS_CONST_NUM(errno_obj, ERANGE);
#endif
#ifdef EROFS
    OS_CONST_NUM(errno_obj, EROFS);
#endif
#ifdef ESPIPE
    OS_CONST_NUM(errno_obj, ESPIPE);
#endif
#ifdef ESRCH
    OS_CONST_NUM(errno_obj, ESRCH);
#endif
#ifdef ETIMEDOUT
    OS_CONST_NUM(errno_obj, ETIMEDOUT);
#endif
#ifdef EXDEV
    OS_CONST_NUM(errno_obj, EXDEV);
#endif
    tandem_objmap_set(c, "errno", errno_obj);

    Value prio = tandem_objmap_new();
    OS_CONST_NUM(prio, PRIO_PROCESS);
    OS_CONST_NUM(prio, PRIO_PGRP);
    OS_CONST_NUM(prio, PRIO_USER);
    tandem_objmap_set(c, "priority", prio);

    Value rlimits = tandem_objmap_new();
#ifdef RLIMIT_CPU
    OS_CONST_NUM(rlimits, RLIMIT_CPU);
#endif
#ifdef RLIMIT_FSIZE
    OS_CONST_NUM(rlimits, RLIMIT_FSIZE);
#endif
#ifdef RLIMIT_DATA
    OS_CONST_NUM(rlimits, RLIMIT_DATA);
#endif
#ifdef RLIMIT_STACK
    OS_CONST_NUM(rlimits, RLIMIT_STACK);
#endif
#ifdef RLIMIT_CORE
    OS_CONST_NUM(rlimits, RLIMIT_CORE);
#endif
#ifdef RLIMIT_RSS
    OS_CONST_NUM(rlimits, RLIMIT_RSS);
#endif
#ifdef RLIMIT_NPROC
    OS_CONST_NUM(rlimits, RLIMIT_NPROC);
#endif
#ifdef RLIMIT_NOFILE
    OS_CONST_NUM(rlimits, RLIMIT_NOFILE);
#endif
#ifdef RLIMIT_MEMLOCK
    OS_CONST_NUM(rlimits, RLIMIT_MEMLOCK);
#endif
#ifdef RLIMIT_AS
    OS_CONST_NUM(rlimits, RLIMIT_AS);
#endif
#ifdef RLIMIT_LOCKS
    OS_CONST_NUM(rlimits, RLIMIT_LOCKS);
#endif
#ifdef RLIMIT_SIGPENDING
    OS_CONST_NUM(rlimits, RLIMIT_SIGPENDING);
#endif
#ifdef RLIMIT_MSGQUEUE
    OS_CONST_NUM(rlimits, RLIMIT_MSGQUEUE);
#endif
#ifdef RLIMIT_NICE
    OS_CONST_NUM(rlimits, RLIMIT_NICE);
#endif
#ifdef RLIMIT_RTPRIO
    OS_CONST_NUM(rlimits, RLIMIT_RTPRIO);
#endif
#ifdef RLIMIT_RTTIME
    OS_CONST_NUM(rlimits, RLIMIT_RTTIME);
#endif
    tandem_objmap_set(c, "rlimit", rlimits);

    Value wait = tandem_objmap_new();
    OS_CONST_NUM(wait, WNOHANG);
    OS_CONST_NUM(wait, WUNTRACED);
#ifdef WCONTINUED
    OS_CONST_NUM(wait, WCONTINUED);
#endif
    tandem_objmap_set(c, "wait", wait);

    return c;
}

Value tandem_os_prop(const char *name) {
    if (!strcmp(name, "pid")) return from_double((double)getpid());
    if (!strcmp(name, "ppid")) return from_double((double)getppid());
    if (!strcmp(name, "argv0"))
        return os_str_value(os_argc > 0 ? os_argv[0] : "");
    if (!strcmp(name, "exitCode")) return from_double((double)os_exit_status);
    if (!strcmp(name, "stdin") || !strcmp(name, "stdout") ||
        !strcmp(name, "stderr")) {
        int fd = name[3] == 'i' ? 0 : (name[3] == 'o' ? 1 : 2);
        Value o = tandem_objmap_new();
        os_obj_num(o, "fd", fd);
        bool tty = isatty(fd) != 0;
        os_obj_bool(o, "isTTY", tty);
        struct winsize ws;
        if (tty && ioctl(fd, TIOCGWINSZ, &ws) == 0) {
            os_obj_num(o, "columns", ws.ws_col);
            os_obj_num(o, "rows", ws.ws_row);
        }
        return o;
    }
    if (!strcmp(name, "platform")) {
        struct utsname u;
        if (uname(&u) != 0) os_fail("uname", errno);
        return os_str_value(os_platform_name(u.sysname));
    }
    if (!strcmp(name, "arch")) {
        struct utsname u;
        if (uname(&u) != 0) os_fail("uname", errno);
        return os_str_value(os_arch_name(u.machine));
    }
    if (!strcmp(name, "argv")) return os_argv_value();
    if (!strcmp(name, "execPath")) return os_exec_path_value();
    if (!strcmp(name, "execArgv")) return tandem_array_new(0);
    if (!strcmp(name, "env")) return os_env_object();
    if (!strcmp(name, "version")) return os_str_value(OS_VERSION);
    if (!strcmp(name, "versions")) return os_versions_object();
    if (!strcmp(name, "release")) {
        struct utsname u;
        if (uname(&u) != 0) os_fail("uname", errno);
        return os_str_value(u.release);
    }
    if (!strcmp(name, "title")) return os_title_value();
    if (!strcmp(name, "devNull")) return os_str_value("/dev/null");
    if (!strcmp(name, "EOL")) return os_str_value("\n");
    if (!strcmp(name, "constants")) return os_constants_object();
    if (!strcmp(name, "WNOHANG")) return from_double((double)WNOHANG);
    if (!strcmp(name, "WUNTRACED")) return from_double((double)WUNTRACED);
#ifdef WCONTINUED
    if (!strcmp(name, "WCONTINUED")) return from_double((double)WCONTINUED);
#endif
#ifdef SIGINT
    if (!strcmp(name, "SIGINT")) return from_double((double)SIGINT);
#endif
#ifdef SIGTERM
    if (!strcmp(name, "SIGTERM")) return from_double((double)SIGTERM);
#endif
#ifdef SIGKILL
    if (!strcmp(name, "SIGKILL")) return from_double((double)SIGKILL);
#endif
#ifdef SIGSEGV
    if (!strcmp(name, "SIGSEGV")) return from_double((double)SIGSEGV);
#endif
#ifdef SIGBUS
    if (!strcmp(name, "SIGBUS")) return from_double((double)SIGBUS);
#endif
#ifdef SIGCHLD
    if (!strcmp(name, "SIGCHLD")) return from_double((double)SIGCHLD);
#endif
#ifdef SIGPIPE
    if (!strcmp(name, "SIGPIPE")) return from_double((double)SIGPIPE);
#endif
#ifdef SIGHUP
    if (!strcmp(name, "SIGHUP")) return from_double((double)SIGHUP);
#endif
#ifdef SIGQUIT
    if (!strcmp(name, "SIGQUIT")) return from_double((double)SIGQUIT);
#endif
#ifdef SIGALRM
    if (!strcmp(name, "SIGALRM")) return from_double((double)SIGALRM);
#endif
#ifdef SIGUSR1
    if (!strcmp(name, "SIGUSR1")) return from_double((double)SIGUSR1);
#endif
#ifdef SIGUSR2
    if (!strcmp(name, "SIGUSR2")) return from_double((double)SIGUSR2);
#endif
    if (!strcmp(name, "PRIO_PROCESS")) return from_double((double)PRIO_PROCESS);
    if (!strcmp(name, "PRIO_PGRP")) return from_double((double)PRIO_PGRP);
    if (!strcmp(name, "PRIO_USER")) return from_double((double)PRIO_USER);
    if (!strcmp(name, "RUSAGE_SELF")) return from_double((double)RUSAGE_SELF);
    if (!strcmp(name, "RUSAGE_CHILDREN"))
        return from_double((double)RUSAGE_CHILDREN);

    char buf[128];
    snprintf(buf, sizeof buf, "Type error: os has no property '%s'", name);
    tandem_panic(buf, 0, 0);
    return V_UNDEF;
}

void tandem_os_set_prop(const char *name, Value v, int line, int col) {
    if (!strcmp(name, "exitCode")) {
        double d = tandem_to_number(v, "exitCode", line, col);
        if (!(d >= 0 && d <= 255))
            tandem_panic("Range error: exitCode must be between 0 and 255", line,
                         col);
        os_exit_status = (int)d;
        return;
    }
    if (!strcmp(name, "title")) {
        if (!is_str(v))
            tandem_panic("Type error: title expects a string", line, col);
        const char *title = str_view(v)->data;
        size_t n = strlen(title);
        if (n > 15) n = 15; // Linux keeps 15 bytes of comm
        memcpy(os_title, title, n);
        os_title[n] = 0;
        os_set_proc_name(os_title);
        return;
    }
    char buf[160];
    snprintf(buf, sizeof buf, "Type error: cannot set os property '%s'", name);
    tandem_panic(buf, line, col);
}

// ---- signals ------------------------------------------------------------
//
// The C handler only writes the signal number into a self-pipe. The
// scheduler polls that descriptor alongside its waiters (tandem_signal_source)
// and runs registered Tandem handlers as coroutines on the event-loop thread,
// so a handler may await like any other Tandem code.

static int os_sigpipe[2] = {-1, -1};
static Value os_sig_handlers[NSIG];
static bool os_sig_roots;

static void os_signal_handler(int sig) {
    int saved = errno;
    unsigned char byte = (unsigned char)sig;
    ssize_t n = write(os_sigpipe[1], &byte, 1);
    (void)n;
    errno = saved;
}

static void os_signal_dispatch(void) {
    unsigned char byte;
    while (read(os_sigpipe[0], &byte, 1) == 1) {
        Value fn = os_sig_handlers[byte];
        if (fn == 0) continue;
        Value arg = from_double((double)byte);
        tandem_async_newv(fn, 1, &arg);
    }
}

static void os_signal_init(void) {
    if (os_sigpipe[0] >= 0) return;
    if (os_pipe2(os_sigpipe, O_NONBLOCK | O_CLOEXEC) != 0) os_fail("pipe", errno);
    tandem_signal_source(os_sigpipe[0], os_signal_dispatch);
    if (!os_sig_roots) {
        tandem_gc_add_root_range(os_sig_handlers, NSIG);
        os_sig_roots = true;
    }
}

// Signal arguments accept a number or a name ("SIGTERM", case-insensitive),
// like Node's process.kill and friends.
static int os_signal_from_value(Value v, const char *what, bool allow_zero) {
    if (is_num(v)) return os_arg_int(v, what, allow_zero ? 0 : 1, NSIG - 1);
    if (is_str(v)) {
        const char *name = str_view(v)->data;
        for (int s = 1; s < NSIG; s++) {
            const char *n = os_signal_name(s);
            if (strcmp(n, "SIGUNKNOWN") != 0 && strcasecmp(n, name) == 0)
                return s;
        }
    }
    char buf[192];
    snprintf(buf, sizeof buf, "Range error: %s is not a known signal", what);
    os_raise_msg(buf);
    return 0;
}

// The stack guard owns the SIGSEGV and SIGBUS actions for the program's whole
// life (runtime/guard.c). A Tandem handler for either one is registered with the
// guard, which forwards a signal a process sent and reports an overflow itself,
// so installing a handler can no longer cost the program its overflow report.
static bool os_guard_owns(int sig) {
#ifdef SIGBUS
    if (sig == SIGBUS) return true;
#endif
    return sig == SIGSEGV;
}

static void os_guard_handler_sync(void) {
    bool any = false;
#ifdef SIGBUS
    any = os_sig_handlers[SIGBUS] != 0;
#endif
    if (os_sig_handlers[SIGSEGV] != 0) any = true;
    tandem_guard_set_user_handler(any ? os_signal_handler : NULL);
}

static Value os_on_signal_value(int sig, Value fn) {
    if (sig <= 0 || sig >= NSIG)
        os_raise_msg("Range error: invalid signal number");
    if (!os_callable(fn))
        os_raise_msg("Type error: os.onSignal expects a function");
    if (sig == SIGKILL || sig == SIGSTOP) os_fail("sigaction", EINVAL);
    os_signal_init();
    if (os_guard_owns(sig)) {
        double previous = os_sig_handlers[sig] != 0 ? 2 : 0;
        os_sig_handlers[sig] = fn;
        os_guard_handler_sync();
        return from_double(previous);
    }
    os_sig_handlers[sig] = fn;
    struct sigaction sa, old;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = os_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    if (sigaction(sig, &sa, &old) != 0) os_fail("sigaction", errno);
    if (old.sa_handler == SIG_IGN) return from_double(1);
    if (old.sa_handler == SIG_DFL) return from_double(0);
    return from_double(2);
}

static Value os_off_signal_value(int sig) {
    if (sig <= 0 || sig >= NSIG)
        os_raise_msg("Range error: invalid signal number");
    os_sig_handlers[sig] = 0;
    if (sig == SIGKILL || sig == SIGSTOP) return V_UNDEF;
    if (os_guard_owns(sig)) {
        os_guard_handler_sync();
        return V_UNDEF;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    if (sigaction(sig, &sa, NULL) != 0) os_fail("sigaction", errno);
    return V_UNDEF;
}

static Value os_signal_value(int sig, Value action) {
    if (sig <= 0 || sig >= NSIG)
        os_raise_msg("Range error: invalid signal number");
    if (os_callable(action)) return os_on_signal_value(sig, action);
    if (sig == SIGKILL || sig == SIGSTOP) os_fail("sigaction", EINVAL);
    struct sigaction sa, old;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    if (is_str(action)) {
        const char *s = str_view(action)->data;
        if (!strcmp(s, "ignore") || !strcmp(s, "SIG_IGN")) sa.sa_handler = SIG_IGN;
        else if (!strcmp(s, "default") || !strcmp(s, "SIG_DFL"))
            sa.sa_handler = SIG_DFL;
        else
            os_raise_msg(
                "Type error: os.signal expects 'default', 'ignore', 0, 1 or a function");
    } else if (is_num(action)) {
        double d = to_double(action);
        if (d == 0) sa.sa_handler = SIG_DFL;
        else if (d == 1) sa.sa_handler = SIG_IGN;
        else
            os_raise_msg(
                "Range error: os.signal handler must be 0 (default) or 1 (ignore)");
    } else {
        os_raise_msg(
            "Type error: os.signal expects 'default', 'ignore', 0, 1 or a function");
    }
    if (os_guard_owns(sig)) {
        // The action is the guard's, so "default" is the only disposition that
        // can be honoured: it clears the Tandem handler and the guard reports
        // an overflow again. Ignoring SIGSEGV would silently retire that.
        if (sa.sa_handler == SIG_IGN)
            os_raise_msg(
                "Range error: the runtime keeps SIGSEGV and SIGBUS to report a stack overflow");
        double previous = os_sig_handlers[sig] != 0 ? 2 : 0;
        os_sig_handlers[sig] = 0;
        os_guard_handler_sync();
        return from_double(previous);
    }
    if (sigaction(sig, &sa, &old) != 0) os_fail("sigaction", errno);
    os_sig_handlers[sig] = 0;
    if (old.sa_handler == SIG_IGN) return from_double(1);
    if (old.sa_handler == SIG_DFL) return from_double(0);
    return from_double(2);
}

static Value os_sigprocmask_value(Value howv, Value setv) {
    int how = SIG_BLOCK;
    if (is_str(howv)) {
        const char *s = str_view(howv)->data;
        if (!strcmp(s, "block")) how = SIG_BLOCK;
        else if (!strcmp(s, "unblock")) how = SIG_UNBLOCK;
        else if (!strcmp(s, "set")) how = SIG_SETMASK;
        else os_raise_msg("Type error: how expects 'block', 'unblock' or 'set'");
    } else if (is_num(howv)) {
        how = (int)to_double(howv);
    }
    sigset_t set, old;
    sigemptyset(&set);
    if (is_arr(setv)) {
        Arr *a = as_arr(setv);
        for (uint32_t i = 0; i < a->len; i++)
            sigaddset(&set, os_signal_from_value(a->data[i], "os.sigprocmask signal", false));
    } else if (is_num(setv)) {
        sigaddset(&set, os_signal_from_value(setv, "os.sigprocmask signal", false));
    } else if (setv != V_UNDEF && setv != V_NULL) {
        os_raise_msg(
            "Type error: os.sigprocmask expects a signal number or an array");
    }
    if (sigprocmask(how, &set, &old) != 0) os_fail("sigprocmask", errno);
    Value arr = tandem_array_new(4);
    for (int s = 1; s < NSIG; s++)
        if (sigismember(&old, s) == 1)
            tandem_array_push(arr, from_double((double)s));
    return arr;
}

// ---- popen streams ------------------------------------------------------

typedef struct {
    int fd;
    FILE *fp;
} OsPopen;

static OsPopen *os_popens;
static size_t os_npopens, os_cap_popens;

static Value os_popen_value(const char *cmd, const char *mode) {
    if (strcmp(mode, "r") && strcmp(mode, "w") && strcmp(mode, "re") &&
        strcmp(mode, "we"))
        os_raise_msg("Range error: os.popen mode must be 'r' or 'w'");
    fflush(NULL);
    FILE *fp = popen(cmd, mode);
    if (!fp) os_fail("popen", errno);
    int fd = fileno(fp);
    if (os_npopens == os_cap_popens) {
        size_t cap = os_cap_popens ? os_cap_popens * 2 : 8;
        OsPopen *grown = (OsPopen *)realloc(os_popens, cap * sizeof *grown);
        if (!grown) {
            pclose(fp);
            os_raise_msg("Error: ENOMEM: out of memory");
        }
        os_popens = grown;
        os_cap_popens = cap;
    }
    os_popens[os_npopens].fd = fd;
    os_popens[os_npopens].fp = fp;
    os_npopens++;
    return from_double((double)fd);
}

static Value os_pclose_value(int fd) {
    for (size_t i = 0; i < os_npopens; i++) {
        if (os_popens[i].fd != fd) continue;
        FILE *fp = os_popens[i].fp;
        os_popens[i] = os_popens[--os_npopens];
        int status = pclose(fp);
        if (status < 0) os_fail("pclose", errno);
        return from_double((double)status);
    }
    os_raise_msg("Error: EBADF: no such popen stream");
    return V_UNDEF;
}

// ---- child process jobs -------------------------------------------------
//
// A job is plain C data. The worker thread forks, feeds stdin, drains the
// pipes and reaps the child; the done callback runs on the event-loop thread
// and turns the captured bytes into Tandem values.

typedef struct {
    int op;
    char *label;
    char *program;
    char **argv;
    char **envp;
    char *cwd;
    unsigned char *input;
    size_t input_len;
    bool has_input;
    bool inherit;
    bool detached;
    int uid, gid;
    bool set_uid, set_gid;
    double timeout_ms;
    size_t max_buffer;
    bool truncate;
    Value promise;

    int err;
    int err_errno;
    int status;
    pid_t pid;
    char *out;
    size_t out_len, out_cap;
    char *errout;
    size_t errout_len, errout_cap;
    bool timed_out;
    bool truncated;
} OsJob;

static void os_job_free(OsJob *j) {
    if (!j) return;
    free(j->label);
    free(j->program);
    if (j->argv) {
        for (char **p = j->argv; *p; p++) free(*p);
        free(j->argv);
    }
    if (j->envp) {
        for (char **p = j->envp; *p; p++) free(*p);
        free(j->envp);
    }
    free(j->cwd);
    free(j->input);
    free(j->out);
    free(j->errout);
    free(j);
}

static OsJob *os_job_new(int op) {
    OsJob *j = (OsJob *)calloc(1, sizeof *j);
    if (!j) os_raise_msg("Error: ENOMEM: out of memory");
    j->op = op;
    j->max_buffer = OS_CAPTURE_DEFAULT;
    return j;
}

static void os_capture(OsJob *j, bool is_err, const char *data, size_t n) {
    char **buf = is_err ? &j->errout : &j->out;
    size_t *len = is_err ? &j->errout_len : &j->out_len;
    size_t *cap = is_err ? &j->errout_cap : &j->out_cap;
    if (j->max_buffer) {
        size_t room = *len < j->max_buffer ? j->max_buffer - *len : 0;
        if (n > room) {
            n = room;
            j->truncated = true;
        }
    }
    if (n == 0) return;
    if (*len + n + 1 > *cap) {
        size_t want = *cap ? *cap * 2 : 4096;
        while (want < *len + n + 1) want *= 2;
        char *grown = (char *)realloc(*buf, want);
        if (!grown) return; // drop output rather than kill the command
        *buf = grown;
        *cap = want;
    }
    memcpy(*buf + *len, data, n);
    *len += n;
    (*buf)[*len] = 0;
}

static void os_job_args(OsJob *j, const char *prog, Value args) {
    StrVec sv = {0};
    sv_push(&sv, prog);
    if (is_arr(args)) {
        Arr *a = as_arr(args);
        for (uint32_t i = 0; i < a->len; i++)
            sv_push(&sv, os_arg_string(a->data[i], "argument"));
    } else if (args != V_UNDEF && args != V_NULL) {
        sv_push(&sv, os_arg_string(args, "argument"));
    }
    j->argv = sv.v;
    j->program = strdup(prog);
    if (!j->program) os_raise_msg("Error: ENOMEM: out of memory");
}

static void os_text_append(char **buf, size_t *len, size_t *cap, const char *s,
                           size_t n) {
    if (*len + n + 1 > *cap) {
        size_t want = *cap ? *cap * 2 : 64;
        while (want < *len + n + 1) want *= 2;
        char *grown = (char *)realloc(*buf, want);
        if (!grown) os_raise_msg("Error: ENOMEM: out of memory");
        *buf = grown;
        *cap = want;
    }
    memcpy(*buf + *len, s, n);
    *len += n;
    (*buf)[*len] = 0;
}

static void os_shell_quote_append(char **buf, size_t *len, size_t *cap,
                                 const char *s) {
    os_text_append(buf, len, cap, " '", 2);
    for (const char *p = s; *p; p++) {
        if (*p == '\'') os_text_append(buf, len, cap, "'\\''", 4);
        else os_text_append(buf, len, cap, p, 1);
    }
    os_text_append(buf, len, cap, "'", 1);
}

static char *os_shell_command(const char *prog, Value args) {
    size_t len = 0, cap = 64;
    char *out = (char *)malloc(cap);
    if (!out) os_raise_msg("Error: ENOMEM: out of memory");
    out[0] = 0;
    os_text_append(&out, &len, &cap, prog, strlen(prog));
    if (is_arr(args)) {
        Arr *a = as_arr(args);
        for (uint32_t i = 0; i < a->len; i++)
            os_shell_quote_append(&out, &len, &cap,
                                  os_arg_string(a->data[i], "argument"));
    } else if (args != V_UNDEF && args != V_NULL) {
        os_shell_quote_append(&out, &len, &cap,
                              os_arg_string(args, "argument"));
    }
    return out;
}

static void os_job_shell(OsJob *j, const char *command) {
    StrVec sv = {0};
    sv_push(&sv, "/bin/sh");
    sv_push(&sv, "-c");
    sv_push(&sv, command);
    j->argv = sv.v;
    j->program = strdup("/bin/sh");
    if (!j->program) os_raise_msg("Error: ENOMEM: out of memory");
}

static char **os_envp_from_value(Value env);

static void os_job_env(OsJob *j, Value env) {
    j->envp = os_envp_from_value(env);
}

static void os_job_input(OsJob *j, Value v) {
    if (v == V_UNDEF || v == V_NULL) return;
    if (is_str(v)) {
        Str *s = str_view(v);
        j->input = (unsigned char *)malloc(s->len ? s->len : 1);
        if (!j->input) os_raise_msg("Error: ENOMEM: out of memory");
        memcpy(j->input, s->data, s->len);
        j->input_len = s->len;
    } else if (is_arr(v)) {
        Arr *a = as_arr(v);
        j->input = (unsigned char *)malloc(a->len ? a->len : 1);
        if (!j->input) os_raise_msg("Error: ENOMEM: out of memory");
        for (uint32_t i = 0; i < a->len; i++)
            j->input[i] =
                (unsigned char)os_arg_int(a->data[i], "input byte", 0, 255);
        j->input_len = a->len;
    } else {
        os_raise_msg(
            "Type error: input expects a string or an array of bytes");
    }
    j->has_input = true;
}

// Shared option parsing for spawn/exec/execFile. `force_shell` is set by the
// exec forms, which always go through /bin/sh like Node's exec.
static void os_job_setup(OsJob *j, Value file, Value args, Value opts,
                         bool force_shell) {
    const char *prog = os_arg_string(file, "command");
    bool shell = force_shell || os_opt_bool(opts, "shell", false);
    if (shell) {
        char *command = os_shell_command(prog, args);
        os_job_shell(j, command);
        j->label = command;
    } else {
        os_job_args(j, prog, args);
        j->label = strdup(prog);
        if (!j->label) os_raise_msg("Error: ENOMEM: out of memory");
    }
    if (os_opt_has(opts, "cwd")) {
        const char *cwd = os_arg_string(os_opt_get(opts, "cwd"), "cwd");
        j->cwd = strdup(cwd);
        if (!j->cwd) os_raise_msg("Error: ENOMEM: out of memory");
    }
    if (os_opt_has(opts, "env")) os_job_env(j, os_opt_get(opts, "env"));
    if (os_opt_has(opts, "input")) os_job_input(j, os_opt_get(opts, "input"));
    if (os_opt_has(opts, "timeout"))
        j->timeout_ms = os_arg_number(os_opt_get(opts, "timeout"), "timeout");
    if (os_opt_has(opts, "maxBuffer"))
        j->max_buffer = (size_t)os_arg_number(os_opt_get(opts, "maxBuffer"),
                                              "maxBuffer");
    j->truncate = os_opt_bool(opts, "truncate", false);
    j->inherit = os_opt_bool(opts, "inherit", false) ||
                 os_opt_bool(opts, "stdioInherit", false);
    if (os_opt_has(opts, "stdio")) {
        Value s = os_opt_get(opts, "stdio");
        if (is_str(s) && !strcmp(str_view(s)->data, "inherit"))
            j->inherit = true;
    }
    j->detached = os_opt_bool(opts, "detached", false);
    if (os_opt_has(opts, "uid")) {
        j->uid = os_opt_int(opts, "uid", 0, "uid", 0, INT_MAX);
        j->set_uid = true;
    }
    if (os_opt_has(opts, "gid")) {
        j->gid = os_opt_int(opts, "gid", 0, "gid", 0, INT_MAX);
        j->set_gid = true;
    }
}

static void os_job_run(void *arg) {
    OsJob *j = (OsJob *)arg;
    int in_p[2] = {-1, -1}, out_p[2] = {-1, -1}, err_p[2] = {-1, -1};
    int exec_p[2] = {-1, -1};
    bool capture = !j->inherit;
    bool want_in = capture && j->has_input;

    if (capture) {
        if (os_pipe2(out_p, O_CLOEXEC) != 0 || os_pipe2(err_p, O_CLOEXEC) != 0 ||
            (want_in && os_pipe2(in_p, O_CLOEXEC) != 0) ||
            os_pipe2(exec_p, O_CLOEXEC) != 0) {
            j->err = 1;
            j->err_errno = errno;
            goto close_pipes;
        }
    } else if (os_pipe2(exec_p, O_CLOEXEC) != 0) {
        j->err = 1;
        j->err_errno = errno;
        goto close_pipes;
    }

    pid_t pid = fork();
    if (pid < 0) {
        j->err = 1;
        j->err_errno = errno;
        goto close_pipes;
    }

    if (pid == 0) {
        int e = 0;
        if (j->detached) setsid();
        if (j->detached || j->timeout_ms > 0) setpgid(0, 0);
        // Handlers installed by the parent must not run in the child between
        // fork and exec, and the parent's mask must not leak into the program.
        struct sigaction dfl;
        memset(&dfl, 0, sizeof dfl);
        dfl.sa_handler = SIG_DFL;
        for (int s = 1; s < NSIG; s++) sigaction(s, &dfl, NULL);
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        if (want_in) {
            if (dup2(in_p[0], 0) < 0) e = errno;
        } else if (capture) {
            int n = open("/dev/null", O_RDONLY);
            if (n >= 0) {
                if (dup2(n, 0) < 0) e = errno;
                close(n);
            }
        }
        if (!e && capture) {
            if (dup2(out_p[1], 1) < 0 || dup2(err_p[1], 2) < 0) e = errno;
        }
        if (want_in) {
            close(in_p[0]);
            close(in_p[1]);
        }
        if (capture) {
            close(out_p[0]);
            close(out_p[1]);
            close(err_p[0]);
            close(err_p[1]);
        }
        close(exec_p[0]);
        if (!e && j->cwd && chdir(j->cwd) != 0) e = errno;
        if (!e && j->set_gid && setgid((gid_t)j->gid) != 0) e = errno;
        if (!e && j->set_uid && setuid((uid_t)j->uid) != 0) e = errno;
        if (!e) {
            if (j->envp) os_execvpe(j->argv[0], j->argv, j->envp);
            else execvp(j->argv[0], j->argv);
            e = errno;
        }
        if (e != 0) {
            ssize_t wr = write(exec_p[1], &e, sizeof e);
            (void)wr;
        }
        _exit(127);
    }

    j->pid = pid;
    if (want_in) close(in_p[0]);
    if (capture) {
        close(out_p[1]);
        close(err_p[1]);
    }
    close(exec_p[1]);

    // If exec failed, the child reports errno here before exiting.
    int child_err = 0;
    ssize_t got;
    do {
        got = read(exec_p[0], &child_err, sizeof child_err);
    } while (got < 0 && errno == EINTR);
    close(exec_p[0]);
    if (got == (ssize_t)sizeof child_err) {
        j->err = 1;
        j->err_errno = child_err;
        if (want_in) close(in_p[1]);
        if (capture) {
            close(out_p[0]);
            close(err_p[0]);
        }
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
        }
        j->status = st;
        return;
    }

    int out_fd = capture ? out_p[0] : -1;
    int err_fd = capture ? err_p[0] : -1;
    int in_fd = want_in ? in_p[1] : -1;
    if (out_fd >= 0)
        fcntl(out_fd, F_SETFL, fcntl(out_fd, F_GETFL) | O_NONBLOCK);
    if (err_fd >= 0)
        fcntl(err_fd, F_SETFL, fcntl(err_fd, F_GETFL) | O_NONBLOCK);
    if (in_fd >= 0)
        fcntl(in_fd, F_SETFL, fcntl(in_fd, F_GETFL) | O_NONBLOCK);

    // A child that exits before reading all of stdin must not kill us with
    // SIGPIPE: block it on this thread so write() just returns EPIPE.
    sigset_t pipe_set, old_set;
    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_set, &old_set);

    size_t in_pos = 0;
    double deadline = j->timeout_ms > 0 ? os_now_ms() + j->timeout_ms : -1;
    char buf[65536];
    while (out_fd >= 0 || err_fd >= 0 || in_fd >= 0) {
        struct pollfd pfds[3];
        nfds_t n = 0;
        int idx_out = -1, idx_err = -1, idx_in = -1;
        if (out_fd >= 0) {
            pfds[n].fd = out_fd;
            pfds[n].events = POLLIN;
            pfds[n].revents = 0;
            idx_out = (int)n++;
        }
        if (err_fd >= 0) {
            pfds[n].fd = err_fd;
            pfds[n].events = POLLIN;
            pfds[n].revents = 0;
            idx_err = (int)n++;
        }
        if (in_fd >= 0) {
            pfds[n].fd = in_fd;
            pfds[n].events = POLLOUT;
            pfds[n].revents = 0;
            idx_in = (int)n++;
        }
        int tmo = -1;
        if (deadline >= 0) {
            double left = deadline - os_now_ms();
            tmo = left <= 0 ? 0 : (int)(left + 0.999);
        }
        int rc = poll(pfds, n, tmo);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) {
            j->timed_out = true;
            break;
        }
        if (idx_out >= 0 && pfds[idx_out].revents) {
            ssize_t r = read(out_fd, buf, sizeof buf);
            if (r > 0) {
                os_capture(j, false, buf, (size_t)r);
            } else if (r == 0 ||
                       (errno != EAGAIN && errno != EINTR)) {
                close(out_fd);
                out_fd = -1;
            }
        }
        if (idx_err >= 0 && pfds[idx_err].revents) {
            ssize_t r = read(err_fd, buf, sizeof buf);
            if (r > 0) {
                os_capture(j, true, buf, (size_t)r);
            } else if (r == 0 ||
                       (errno != EAGAIN && errno != EINTR)) {
                close(err_fd);
                err_fd = -1;
            }
        }
        if (idx_in >= 0 && pfds[idx_in].revents) {
            ssize_t w = write(in_fd, j->input + in_pos, j->input_len - in_pos);
            if (w > 0) {
                in_pos += (size_t)w;
            } else if (w < 0 && errno != EAGAIN && errno != EINTR) {
                close(in_fd);
                in_fd = -1;
            }
            if (in_fd >= 0 && in_pos == j->input_len) {
                close(in_fd);
                in_fd = -1;
            }
        }
    }
    pthread_sigmask(SIG_SETMASK, &old_set, NULL);
    if (in_fd >= 0) close(in_fd);
    if (out_fd >= 0) close(out_fd);
    if (err_fd >= 0) close(err_fd);

    int status = 0;
    if (j->timed_out) {
        kill(pid, SIGTERM);
        kill(-pid, SIGTERM);
        struct timespec ts = {0, 50 * 1000 * 1000};
        nanosleep(&ts, NULL);
        kill(pid, SIGKILL);
        kill(-pid, SIGKILL);
    }
    if (!capture && j->timeout_ms > 0 && !j->timed_out) {
        double dl = os_now_ms() + j->timeout_ms;
        for (;;) {
            pid_t r = waitpid(pid, &status, WNOHANG);
            if (r == pid || r < 0) break;
            if (os_now_ms() >= dl) {
                j->timed_out = true;
                kill(pid, SIGTERM);
                kill(-pid, SIGTERM);
                struct timespec ts = {0, 50 * 1000 * 1000};
                nanosleep(&ts, NULL);
                kill(pid, SIGKILL);
                kill(-pid, SIGKILL);
                while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
                }
                break;
            }
            struct timespec ts = {0, 5 * 1000 * 1000};
            nanosleep(&ts, NULL);
        }
    } else if (!capture) {
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
    } else {
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
    }
    j->status = status;
    return;

close_pipes:
    for (int i = 0; i < 2; i++) {
        if (in_p[i] >= 0) close(in_p[i]);
        if (out_p[i] >= 0) close(out_p[i]);
        if (err_p[i] >= 0) close(err_p[i]);
        if (exec_p[i] >= 0) close(exec_p[i]);
    }
}

static void os_status_fields(Value o, int status) {
    if (WIFEXITED(status)) os_obj_num(o, "status", WEXITSTATUS(status));
    else os_obj_null(o, "status");
    if (WIFSIGNALED(status)) {
        int s = WTERMSIG(status);
        os_obj_num(o, "signalNumber", s);
        os_obj_str(o, "signal", os_signal_name(s));
    } else {
        os_obj_null(o, "signal");
    }
    os_obj_bool(o, "stopped", WIFSTOPPED(status));
#ifdef WIFCONTINUED
    os_obj_bool(o, "continued", WIFCONTINUED(status));
#endif
}

static Value os_job_result(OsJob *j) {
    Value o = tandem_objmap_new();
    os_obj_num(o, "pid", (double)j->pid);
    os_status_fields(o, j->status);
    os_obj_str_n(o, "stdout", j->out ? j->out : "", j->out_len);
    os_obj_str_n(o, "stderr", j->errout ? j->errout : "", j->errout_len);
    Value out = tandem_array_new(2);
    tandem_array_push(out, os_str_n(j->out ? j->out : "", j->out_len));
    tandem_array_push(out, os_str_n(j->errout ? j->errout : "", j->errout_len));
    tandem_objmap_set(o, "output", out);
    os_obj_bool(o, "timedOut", j->timed_out);
    os_obj_bool(o, "truncated", j->truncated);
    return o;
}

static void os_job_error_message(OsJob *j, char *buf, size_t cap) {
    buf[0] = 0;
    if (j->err) {
        snprintf(buf, cap, "Error: %s: %s, %s", os_errno_name(j->err_errno),
                 strerror(j->err_errno), j->label ? j->label : "command");
        return;
    }
    if (j->timed_out) {
        snprintf(buf, cap, "Error: Command timed out: %s",
                 j->label ? j->label : "command");
    } else if (j->truncated) {
        snprintf(buf, cap, "Error: maxBuffer exceeded: %s",
                 j->label ? j->label : "command");
    } else if (WIFSIGNALED(j->status)) {
        snprintf(buf, cap, "Error: Command failed with signal %s: %s",
                 os_signal_name(WTERMSIG(j->status)),
                 j->label ? j->label : "command");
    } else {
        snprintf(buf, cap, "Error: Command failed with exit code %d: %s",
                 WIFEXITED(j->status) ? WEXITSTATUS(j->status) : -1,
                 j->label ? j->label : "command");
    }
    size_t at = strlen(buf);
    if (at + 1 < cap && j->errout && j->errout_len)
        snprintf(buf + at, cap - at, "\n%s", j->errout);
    else if (at + 1 < cap && j->out && j->out_len)
        snprintf(buf + at, cap - at, "\n%s", j->out);
}

// Runs the job inline (C-style blocking) and throws on failure.
static Value os_command_sync(OsJob *j) {
    os_job_run(j);
    bool bad = j->err || j->timed_out || (j->truncated && !j->truncate) ||
               !WIFEXITED(j->status) || WEXITSTATUS(j->status) != 0;
    if (bad) {
        char msg[4096];
        os_job_error_message(j, msg, sizeof msg);
        os_job_free(j);
        os_raise_msg(msg);
    }
    Value r = os_job_result(j);
    os_job_free(j);
    return r;
}

// spawnSync's shape: never throws for a failed command, reports `error`.
static Value os_command_sync_spawn(OsJob *j) {
    os_job_run(j);
    Value r = os_job_result(j);
    if (j->err || j->timed_out || (j->truncated && !j->truncate)) {
        char msg[4096];
        os_job_error_message(j, msg, sizeof msg);
        os_obj_str(r, "error", msg);
    }
    os_job_free(j);
    return r;
}

static void os_job_done(void *arg) {
    OsJob *j = (OsJob *)arg;
    bool bad = j->err || j->timed_out || (j->truncated && !j->truncate);
    if (!bad && (j->op == M_OS_EXEC || j->op == M_OS_EXEC_FILE))
        bad = !WIFEXITED(j->status) || WEXITSTATUS(j->status) != 0;
    if (bad) {
        char msg[4096];
        os_job_error_message(j, msg, sizeof msg);
        tandem_promise_reject(j->promise, os_str_value(msg));
    } else {
        tandem_promise_resolve(j->promise, os_job_result(j));
    }
    os_job_free(j);
}

static Value os_command_async(OsJob *j) {
    Value promise = tandem_promise_new();
    j->promise = promise;
    TandemPoolJob job = {os_job_run, os_job_done, j, promise};
    if (!tandem_pool_submit(TANDEM_POOL_BLOCKING, &job)) {
        // The pool is unavailable or full: finish inline rather than lose the
        // operation. The promise is settled before the caller can await it.
        os_job_run(j);
        os_job_done(j);
    }
    return promise;
}

static char **os_envp_from_value(Value env) {
    if (!is_objmap(env)) os_raise_msg("Type error: env expects an object");
    ObjMap *o = (ObjMap *)to_ptr(env);
    StrVec sv = {0};
    for (uint32_t i = 0; i < o->len; i++) {
        Value v = o->vals[i];
        if (v == V_UNDEF || v == V_NULL) continue;
        Value text = is_str(v) ? v : tandem_str_from_value(v);
        const char *s = str_view(text)->data;
        size_t klen = strlen(o->keys[i]);
        size_t slen = strlen(s);
        char *entry = (char *)malloc(klen + 1 + slen + 1);
        if (!entry) os_raise_msg("Error: ENOMEM: out of memory");
        memcpy(entry, o->keys[i], klen);
        entry[klen] = '=';
        memcpy(entry + klen + 1, s, slen + 1);
        sv_push_owned(&sv, entry);
    }
    return sv.v;
}

// ---- system information values -----------------------------------------

static Value os_cpu_usage_value(Value prev) {
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) != 0) os_fail("getrusage", errno);
    double user = os_timeval_seconds(ru.ru_utime);
    double system = os_timeval_seconds(ru.ru_stime);
    if (is_objmap(prev)) {
        Value pu = tandem_objmap_get(prev, "user", 0, 0);
        Value ps = tandem_objmap_get(prev, "system", 0, 0);
        if (is_num(pu)) user -= to_double(pu);
        if (is_num(ps)) system -= to_double(ps);
    }
    Value o = tandem_objmap_new();
    os_obj_num(o, "user", user < 0 ? 0 : user);
    os_obj_num(o, "system", system < 0 ? 0 : system);
    return o;
}

static Value os_memory_usage_value(void) {
    struct rusage ru;
    double rss = 0;
#ifdef __APPLE__
    if (getrusage(RUSAGE_SELF, &ru) == 0) rss = (double)ru.ru_maxrss;
#else
    if (getrusage(RUSAGE_SELF, &ru) == 0) rss = (double)ru.ru_maxrss * 1024.0;
#endif
    double heap = tandem_gc_live_bytes();
    Value o = tandem_objmap_new();
    os_obj_num(o, "rss", rss);
    os_obj_num(o, "heapTotal", heap);
    os_obj_num(o, "heapUsed", heap);
    os_obj_num(o, "external", 0);
    os_obj_num(o, "arrayBuffers", 0);
    return o;
}

static Value os_resource_usage_value(int who) {
    struct rusage ru;
    if (getrusage(who, &ru) != 0) os_fail("getrusage", errno);
    Value o = tandem_objmap_new();
    os_obj_num(o, "userCPUTime", os_timeval_seconds(ru.ru_utime) * 1e6);
    os_obj_num(o, "systemCPUTime", os_timeval_seconds(ru.ru_stime) * 1e6);
#ifdef __APPLE__
    os_obj_num(o, "maxRSS", (double)ru.ru_maxrss / 1024.0);
#else
    os_obj_num(o, "maxRSS", (double)ru.ru_maxrss);
#endif
    os_obj_num(o, "sharedMemorySize", (double)ru.ru_ixrss);
    os_obj_num(o, "unsharedDataSize", (double)ru.ru_idrss);
    os_obj_num(o, "unsharedStackSize", (double)ru.ru_isrss);
    os_obj_num(o, "minorPageFault", (double)ru.ru_minflt);
    os_obj_num(o, "majorPageFault", (double)ru.ru_majflt);
    os_obj_num(o, "swappedOut", (double)ru.ru_nswap);
    os_obj_num(o, "fsRead", (double)ru.ru_inblock);
    os_obj_num(o, "fsWrite", (double)ru.ru_oublock);
    os_obj_num(o, "ipcSent", (double)ru.ru_msgsnd);
    os_obj_num(o, "ipcReceived", (double)ru.ru_msgrcv);
    os_obj_num(o, "signalsCount", (double)ru.ru_nsignals);
    os_obj_num(o, "voluntaryContextSwitches", (double)ru.ru_nvcsw);
    os_obj_num(o, "involuntaryContextSwitches", (double)ru.ru_nivcsw);
    return o;
}

static Value os_times_value(void) {
    struct tms t;
    clock_t c = times(&t);
    if (c == (clock_t)-1) os_fail("times", errno);
    long hz = sysconf(_SC_CLK_TCK);
    if (hz <= 0) hz = 100;
    double d = (double)hz;
    Value o = tandem_objmap_new();
    os_obj_num(o, "user", (double)t.tms_utime / d);
    os_obj_num(o, "nice", 0);
    os_obj_num(o, "sys", (double)t.tms_stime / d);
    os_obj_num(o, "idle", 0);
    os_obj_num(o, "irq", 0);
    os_obj_num(o, "childrenUser", (double)t.tms_cutime / d);
    os_obj_num(o, "childrenSystem", (double)t.tms_cstime / d);
    os_obj_num(o, "elapsed", (double)c / d);
    return o;
}

static Value os_user_info_value(void) {
    Value o = tandem_objmap_new();
    uid_t uid = getuid();
    gid_t gid = getgid();
    struct passwd pw, *res = NULL;
    char buf[16384];
    if (getpwuid_r(uid, &pw, buf, sizeof buf, &res) == 0 && res) {
        os_obj_num(o, "uid", (double)pw.pw_uid);
        os_obj_num(o, "gid", (double)pw.pw_gid);
        os_obj_str(o, "username", pw.pw_name);
        os_obj_str(o, "homedir", pw.pw_dir);
        os_obj_str(o, "shell", pw.pw_shell);
    } else {
        const char *login = getlogin();
        const char *home = getenv("HOME");
        const char *shell = getenv("SHELL");
        os_obj_num(o, "uid", (double)uid);
        os_obj_num(o, "gid", (double)gid);
        os_obj_str(o, "username", login ? login : "unknown");
        os_obj_str(o, "homedir", home ? home : "/");
        os_obj_str(o, "shell", shell ? shell : "/bin/sh");
    }
    return o;
}

static int os_prefix_len(const unsigned char *bytes, int n) {
    int bits = 0;
    for (int i = 0; i < n; i++) {
        unsigned char b = bytes[i];
        if (b == 0xFF) {
            bits += 8;
            continue;
        }
        while (b & 0x80) {
            bits++;
            b = (unsigned char)(b << 1);
        }
        break;
    }
    return bits;
}

static void os_format_mac(const unsigned char *addr, int n, char *out,
                          size_t cap) {
    size_t at = 0;
    out[0] = 0;
    for (int i = 0; i < n && at + 3 < cap; i++)
        at += (size_t)snprintf(out + at, cap - at, "%s%02x", i ? ":" : "",
                              addr[i]);
}

static void os_iface_mac(struct ifaddrs *list, const char *name, char *out,
                         size_t cap) {
    out[0] = 0;
    for (struct ifaddrs *i = list; i; i = i->ifa_next) {
#ifdef __APPLE__
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_LINK) continue;
        if (strcmp(i->ifa_name, name) != 0) continue;
        struct sockaddr_dl *dl = (struct sockaddr_dl *)i->ifa_addr;
        if (dl->sdl_alen <= 0) continue;
        os_format_mac((const unsigned char *)LLADDR(dl), dl->sdl_alen, out, cap);
        return;
#else
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_PACKET) continue;
        if (strcmp(i->ifa_name, name) != 0) continue;
        struct sockaddr_ll *ll = (struct sockaddr_ll *)i->ifa_addr;
        os_format_mac(ll->sll_addr, ll->sll_halen, out, cap);
        return;
#endif
    }
}

static Value os_network_interfaces_value(void) {
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) != 0) os_fail("getifaddrs", errno);
    Value result = tandem_objmap_new();
    for (struct ifaddrs *ifa = list; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr) continue;
        int fam = ifa->ifa_addr->sa_family;
        if (fam != AF_INET && fam != AF_INET6) continue;
        Value arr;
        if (tandem_objmap_has(result, ifa->ifa_name))
            arr = tandem_objmap_get(result, ifa->ifa_name, 0, 0);
        else {
            arr = tandem_array_new(2);
            tandem_objmap_set(result, ifa->ifa_name, arr);
        }
        char addr[INET6_ADDRSTRLEN] = "", mask[INET6_ADDRSTRLEN] = "";
        char mac[64];
        int prefix = 0;
        os_iface_mac(list, ifa->ifa_name, mac, sizeof mac);
        const char *family;
        if (fam == AF_INET) {
            family = "IPv4";
            struct sockaddr_in *sin = (struct sockaddr_in *)ifa->ifa_addr;
            inet_ntop(AF_INET, &sin->sin_addr, addr, sizeof addr);
            if (ifa->ifa_netmask) {
                struct sockaddr_in *m = (struct sockaddr_in *)ifa->ifa_netmask;
                inet_ntop(AF_INET, &m->sin_addr, mask, sizeof mask);
                prefix = os_prefix_len((const unsigned char *)&m->sin_addr, 4);
            }
        } else {
            family = "IPv6";
            struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)ifa->ifa_addr;
            inet_ntop(AF_INET6, &sin6->sin6_addr, addr, sizeof addr);
            if (ifa->ifa_netmask) {
                struct sockaddr_in6 *m =
                    (struct sockaddr_in6 *)ifa->ifa_netmask;
                inet_ntop(AF_INET6, &m->sin6_addr, mask, sizeof mask);
                prefix =
                    os_prefix_len((const unsigned char *)&m->sin6_addr, 16);
            }
        }
        Value o = tandem_objmap_new();
        os_obj_str(o, "address", addr);
        os_obj_str(o, "netmask", mask);
        os_obj_str(o, "family", family);
        os_obj_str(o, "mac", mac);
        os_obj_bool(o, "internal", (ifa->ifa_flags & IFF_LOOPBACK) != 0);
        char cidr[INET6_ADDRSTRLEN + 8];
        snprintf(cidr, sizeof cidr, "%s/%d", addr, prefix);
        os_obj_str(o, "cidr", cidr);
        tandem_array_push(arr, o);
    }
    freeifaddrs(list);
    return result;
}

static Value os_rlimit_value(int resource) {
    struct rlimit rl;
    if (getrlimit(resource, &rl) != 0) os_fail("getrlimit", errno);
    Value o = tandem_objmap_new();
    os_obj_num(o, "soft", rl.rlim_cur == RLIM_INFINITY ? (double)INFINITY
                                                      : (double)rl.rlim_cur);
    os_obj_num(o, "hard", rl.rlim_max == RLIM_INFINITY ? (double)INFINITY
                                                      : (double)rl.rlim_max);
    os_obj_num(o, "resource", resource);
    return o;
}

static void os_setrlimit_value(int resource, Value softv, Value hardv) {
    struct rlimit rl;
    if (getrlimit(resource, &rl) != 0) os_fail("getrlimit", errno);
    if (softv != V_UNDEF) {
        double d = os_arg_number(softv, "soft limit");
        rl.rlim_cur =
            (d == (double)INFINITY || d < 0) ? RLIM_INFINITY : (rlim_t)d;
    }
    if (hardv != V_UNDEF) {
        double d = os_arg_number(hardv, "hard limit");
        rl.rlim_max =
            (d == (double)INFINITY || d < 0) ? RLIM_INFINITY : (rlim_t)d;
    }
    if (setrlimit(resource, &rl) != 0) os_fail("setrlimit", errno);
}

static int os_sysconf_lookup(const char *n) {
#ifdef _SC_ARG_MAX
    if (!strcmp(n, "SC_ARG_MAX")) return _SC_ARG_MAX;
#endif
#ifdef _SC_CHILD_MAX
    if (!strcmp(n, "SC_CHILD_MAX")) return _SC_CHILD_MAX;
#endif
#ifdef _SC_CLK_TCK
    if (!strcmp(n, "SC_CLK_TCK")) return _SC_CLK_TCK;
#endif
#ifdef _SC_OPEN_MAX
    if (!strcmp(n, "SC_OPEN_MAX")) return _SC_OPEN_MAX;
#endif
#ifdef _SC_PAGESIZE
    if (!strcmp(n, "SC_PAGESIZE") || !strcmp(n, "SC_PAGE_SIZE"))
        return _SC_PAGESIZE;
#endif
#ifdef _SC_NPROCESSORS_CONF
    if (!strcmp(n, "SC_NPROCESSORS_CONF")) return _SC_NPROCESSORS_CONF;
#endif
#ifdef _SC_NPROCESSORS_ONLN
    if (!strcmp(n, "SC_NPROCESSORS_ONLN")) return _SC_NPROCESSORS_ONLN;
#endif
#ifdef _SC_PHYS_PAGES
    if (!strcmp(n, "SC_PHYS_PAGES")) return _SC_PHYS_PAGES;
#endif
#ifdef _SC_AVPHYS_PAGES
    if (!strcmp(n, "SC_AVPHYS_PAGES")) return _SC_AVPHYS_PAGES;
#endif
#ifdef _SC_HOST_NAME_MAX
    if (!strcmp(n, "SC_HOST_NAME_MAX")) return _SC_HOST_NAME_MAX;
#endif
#ifdef _SC_SYMLOOP_MAX
    if (!strcmp(n, "SC_SYMLOOP_MAX")) return _SC_SYMLOOP_MAX;
#endif
#ifdef _SC_STREAM_MAX
    if (!strcmp(n, "SC_STREAM_MAX")) return _SC_STREAM_MAX;
#endif
    return -1;
}

static Value os_sysconf_value(Value name) {
    long id;
    if (is_str(name)) {
        id = os_sysconf_lookup(str_view(name)->data);
        if (id < 0) os_raise_msg("Range error: unknown sysconf name");
    } else {
        id = os_arg_int(name, "os.sysconf name", 0, INT_MAX);
    }
    errno = 0;
    long v = sysconf((int)id);
    if (v == -1 && errno != 0) os_fail("sysconf", errno);
    return from_double((double)v);
}

static Value os_passwd_object(struct passwd *pw) {
    Value o = tandem_objmap_new();
    os_obj_num(o, "uid", (double)pw->pw_uid);
    os_obj_num(o, "gid", (double)pw->pw_gid);
    os_obj_str(o, "username", pw->pw_name);
    os_obj_str(o, "homedir", pw->pw_dir);
    os_obj_str(o, "shell", pw->pw_shell);
    os_obj_str(o, "gecos", pw->pw_gecos);
    return o;
}

static Value os_group_object(struct group *gr) {
    Value o = tandem_objmap_new();
    os_obj_str(o, "name", gr->gr_name);
    os_obj_num(o, "gid", (double)gr->gr_gid);
    Value members = tandem_array_new(4);
    for (char **m = gr->gr_mem; m && *m; m++)
        tandem_array_push(members, os_str_value(*m));
    tandem_objmap_set(o, "members", members);
    return o;
}

static Value os_status_value(int status) {
    Value o = tandem_objmap_new();
    os_obj_num(o, "rawStatus", (double)status);
    os_status_fields(o, status);
    return o;
}

// ---- exec helpers -------------------------------------------------------

static char **os_argv_from_value(Value args, const char *fallback0) {
    StrVec sv = {0};
    if (is_arr(args)) {
        Arr *a = as_arr(args);
        for (uint32_t i = 0; i < a->len; i++)
            sv_push(&sv, os_arg_string(a->data[i], "argument"));
    } else if (args != V_UNDEF && args != V_NULL) {
        os_raise_msg("Type error: arguments expect an array of strings");
    }
    if (sv.len == 0) sv_push(&sv, fallback0);
    return sv.v;
}

static void os_argv_free(char **argv) {
    if (!argv) return;
    for (char **p = argv; *p; p++) free(*p);
    free(argv);
}

static void os_envp_free(char **envp) {
    if (!envp) return;
    for (char **p = envp; *p; p++) free(*p);
    free(envp);
}

static Value os_execv_value(bool use_path, bool with_env, int argc, Value *a,
                            const char *name) {
    os_need(argc, with_env ? 3 : 2, name);
    const char *path = os_arg_string(a[0], name);
    char **argv = os_argv_from_value(a[1], path);
    char **envp = with_env ? os_envp_from_value(a[2]) : NULL;
    fflush(NULL);
    if (envp) {
        if (use_path) os_execvpe(path, argv, envp);
        else execve(path, argv, envp);
    } else {
        if (use_path) execvp(path, argv);
        else execv(path, argv);
    }
    int err = errno;
    os_argv_free(argv);
    os_envp_free(envp);
    os_fail(name, err);
    return V_UNDEF;
}

static Value os_execl_value(bool use_path, int argc, Value *a,
                            const char *name) {
    os_need(argc, 1, name);
    const char *path = os_arg_string(a[0], name);
    StrVec sv = {0};
    sv_push(&sv, path);
    for (int i = 1; i < argc; i++)
        sv_push(&sv, os_arg_string(a[i], "argument"));
    fflush(NULL);
    if (use_path) execvp(path, sv.v);
    else execv(path, sv.v);
    int err = errno;
    sv_free(&sv);
    os_fail(name, err);
    return V_UNDEF;
}

// ---- dispatch -----------------------------------------------------------

static Value os_dispatch(uint32_t id, int argc, Value a0, Value a1, Value a2,
                         Value a3, Value a4, Value a5) {
    Value a[6] = {a0, a1, a2, a3, a4, a5};
    (void)a;

    switch (id) {
        // ---- identity and credentials ----
        case M_OS_GETPID: return from_double((double)getpid());
        case M_OS_GETPPID: return from_double((double)getppid());
        case M_OS_GETPGRP: return from_double((double)getpgrp());
        case M_OS_GETPGID:
            os_need(argc, 1, "os.getpgid");
            return from_double(
                (double)getpgid((pid_t)os_arg_int(a0, "os.getpgid pid", 0, INT_MAX)));
        case M_OS_SETPGID: {
            os_need(argc, 2, "os.setpgid");
            pid_t pid = (pid_t)os_arg_int(a0, "os.setpgid pid", 0, INT_MAX);
            pid_t pgid = (pid_t)os_arg_int(a1, "os.setpgid pgid", 0, INT_MAX);
            if (setpgid(pid, pgid) != 0) os_fail("setpgid", errno);
            return V_UNDEF;
        }
        case M_OS_GETSID:
            os_need(argc, 1, "os.getsid");
            return from_double(
                (double)getsid((pid_t)os_arg_int(a0, "os.getsid pid", 0, INT_MAX)));
        case M_OS_SETSID: {
            pid_t p = setsid();
            if (p < 0) os_fail("setsid", errno);
            return from_double((double)p);
        }
        case M_OS_GETUID: return from_double((double)getuid());
        case M_OS_GETEUID: return from_double((double)geteuid());
        case M_OS_GETGID: return from_double((double)getgid());
        case M_OS_GETEGID: return from_double((double)getegid());
        case M_OS_GETGROUPS: {
            int n = getgroups(0, NULL);
            if (n < 0) os_fail("getgroups", errno);
            gid_t *list = (gid_t *)malloc((size_t)(n ? n : 1) * sizeof *list);
            if (!list) os_raise_msg("Error: ENOMEM: out of memory");
            int got = getgroups(n, list);
            if (got < 0) {
                int err = errno;
                free(list);
                os_fail("getgroups", err);
            }
            Value arr = tandem_array_new((size_t)got);
            for (int i = 0; i < got; i++)
                tandem_array_push(arr, from_double((double)list[i]));
            free(list);
            return arr;
        }
        case M_OS_SETUID:
            os_need(argc, 1, "os.setuid");
            if (setuid((uid_t)os_arg_int(a0, "os.setuid uid", 0, INT_MAX)) != 0)
                os_fail("setuid", errno);
            return V_UNDEF;
        case M_OS_SETEUID:
            os_need(argc, 1, "os.seteuid");
            if (seteuid((uid_t)os_arg_int(a0, "os.seteuid uid", 0, INT_MAX)) != 0)
                os_fail("seteuid", errno);
            return V_UNDEF;
        case M_OS_SETGID:
            os_need(argc, 1, "os.setgid");
            if (setgid((gid_t)os_arg_int(a0, "os.setgid gid", 0, INT_MAX)) != 0)
                os_fail("setgid", errno);
            return V_UNDEF;
        case M_OS_SETEGID:
            os_need(argc, 1, "os.setegid");
            if (setegid((gid_t)os_arg_int(a0, "os.setegid gid", 0, INT_MAX)) != 0)
                os_fail("setegid", errno);
            return V_UNDEF;
        case M_OS_SETGROUPS: {
            os_need(argc, 1, "os.setgroups");
            if (!is_arr(a0))
                os_raise_msg("Type error: os.setgroups expects an array");
            Arr *arr = as_arr(a0);
            gid_t *list = (gid_t *)malloc((size_t)(arr->len ? arr->len : 1) *
                                         sizeof *list);
            if (!list) os_raise_msg("Error: ENOMEM: out of memory");
            for (uint32_t i = 0; i < arr->len; i++)
                list[i] = (gid_t)os_arg_int(arr->data[i], "group id", 0,
                                           INT_MAX);
            int rc = setgroups(arr->len, list);
            int err = errno;
            free(list);
            if (rc != 0) os_fail("setgroups", err);
            return V_UNDEF;
        }
        case M_OS_GETLOGIN: {
            const char *login = getlogin();
            return login ? os_str_value(login) : V_UNDEF;
        }

        // ---- system information ----
        case M_OS_UNAME: return os_uname_object();
        case M_OS_HOSTNAME: return os_hostname_value();
        case M_OS_SETHOSTNAME: {
            os_need(argc, 1, "os.sethostname");
            const char *n = os_arg_string(a0, "os.sethostname name");
            if (sethostname(n, strlen(n)) != 0) os_fail("sethostname", errno);
            return V_UNDEF;
        }
        case M_OS_CWD: {
            char *cwd = getcwd(NULL, 0);
            if (!cwd) os_fail("getcwd", errno);
            Value s = os_str_value(cwd);
            free(cwd);
            return s;
        }
        case M_OS_CHDIR:
            os_need(argc, 1, "os.chdir");
            if (chdir(os_arg_string(a0, "os.chdir path")) != 0)
                os_fail("chdir", errno);
            return V_UNDEF;
        case M_OS_UMASK: {
            if (argc > 0) {
                mode_t mask = (mode_t)os_arg_int(a0, "os.umask mask", 0, 07777);
                return from_double((double)umask(mask));
            }
            mode_t old = umask(0);
            umask(old);
            return from_double((double)old);
        }
        case M_OS_NICE: {
            os_need(argc, 1, "os.nice");
            int inc = os_arg_int(a0, "os.nice increment", INT_MIN, INT_MAX);
            errno = 0;
            int r = nice(inc);
            if (r == -1 && errno != 0) os_fail("nice", errno);
            return from_double((double)r);
        }
        case M_OS_GETPRIORITY: {
            os_need(argc, 2, "os.getpriority");
            int which = os_arg_int(a0, "os.getpriority which", 0, 2);
            int who = os_arg_int(a1, "os.getpriority who", INT_MIN, INT_MAX);
            errno = 0;
            int r = getpriority(which, who);
            if (r == -1 && errno != 0) os_fail("getpriority", errno);
            return from_double((double)r);
        }
        case M_OS_SETPRIORITY: {
            os_need(argc, 3, "os.setpriority");
            int which = os_arg_int(a0, "os.setpriority which", 0, 2);
            int who = os_arg_int(a1, "os.setpriority who", INT_MIN, INT_MAX);
            int prio = os_arg_int(a2, "os.setpriority priority", -20, 19);
            if (setpriority(which, who, prio) != 0)
                os_fail("setpriority", errno);
            return V_UNDEF;
        }
        case M_OS_UPTIME: return os_uptime_value();
        case M_OS_LOADAVG: return os_loadavg_value();
        case M_OS_TOTALMEM: return from_double(os_totalmem_value());
        case M_OS_FREEMEM: return from_double(os_freemem_value());
        case M_OS_CPUS: return os_cpus_value();
        case M_OS_AVAILABLE_PARALLELISM: {
            long n = sysconf(_SC_NPROCESSORS_ONLN);
            return from_double(n > 0 ? (double)n : 1);
        }
        case M_OS_CPU_USAGE:
            return os_cpu_usage_value(argc > 0 ? a0 : V_UNDEF);
        case M_OS_MEMORY_USAGE: return os_memory_usage_value();
        case M_OS_RESOURCE_USAGE:
            return os_resource_usage_value(
                argc > 0 ? os_arg_int(a0, "os.resourceUsage who", 0, INT_MAX)
                         : RUSAGE_SELF);
        case M_OS_TIMES: return os_times_value();
        case M_OS_USER_INFO: return os_user_info_value();
        case M_OS_NETWORK_INTERFACES: return os_network_interfaces_value();
        case M_OS_HRTIME: return os_hrtime_value();
        case M_OS_HRTIME_BIGINT: return os_hrtime_bigint_value();
        case M_OS_ENDIANNESS: {
            uint16_t probe = 1;
            return os_str_value(*(uint8_t *)&probe ? "LE" : "BE");
        }
        case M_OS_TYPE: {
            struct utsname u;
            if (uname(&u) != 0) os_fail("uname", errno);
            return os_str_value(u.sysname);
        }
        case M_OS_MACHINE: {
            struct utsname u;
            if (uname(&u) != 0) os_fail("uname", errno);
            return os_str_value(u.machine);
        }
        case M_OS_KERNEL_RELEASE: {
            struct utsname u;
            if (uname(&u) != 0) os_fail("uname", errno);
            return os_str_value(u.release);
        }
        case M_OS_KERNEL_VERSION: {
            struct utsname u;
            if (uname(&u) != 0) os_fail("uname", errno);
            return os_str_value(u.version);
        }
        case M_OS_SYSCONF:
            os_need(argc, 1, "os.sysconf");
            return os_sysconf_value(a0);
        case M_OS_GETRLIMIT:
            os_need(argc, 1, "os.getrlimit");
            return os_rlimit_value(
                os_arg_int(a0, "os.getrlimit resource", 0, INT_MAX));
        case M_OS_SETRLIMIT:
            os_need(argc, 1, "os.setrlimit");
            os_setrlimit_value(
                os_arg_int(a0, "os.setrlimit resource", 0, INT_MAX),
                argc > 1 ? a1 : V_UNDEF, argc > 2 ? a2 : V_UNDEF);
            return V_UNDEF;
        case M_OS_GETRUSAGE:
            return os_resource_usage_value(
                argc > 0 ? os_arg_int(a0, "os.getrusage who", 0, INT_MAX)
                         : RUSAGE_SELF);

        // ---- process control ----
        case M_OS_EXIT: {
            int code = argc > 0 ? os_arg_int(a0, "os.exit code", 0, 255) : 0;
            tandem_os_run_exit_handlers();
            fflush(NULL);
            exit(code);
        }
        case M_OS_ABORT:
            fflush(NULL);
            abort();
        case M_OS_KILL: {
            os_need(argc, 2, "os.kill");
            pid_t pid = (pid_t)os_arg_int(a0, "os.kill pid", INT_MIN, INT_MAX);
            int sig = os_signal_from_value(a1, "os.kill signal", true);
            if (kill(pid, sig) != 0) os_fail("kill", errno);
            return V_UNDEF;
        }
        case M_OS_RAISE: {
            os_need(argc, 1, "os.raise");
            if (raise(os_signal_from_value(a0, "os.raise signal", false)) != 0)
                os_fail("raise", errno);
            return V_UNDEF;
        }
        case M_OS_SIGNAL: {
            os_need(argc, 2, "os.signal");
            return os_signal_value(os_signal_from_value(a0, "os.signal signal", false),
                                   a1);
        }
        case M_OS_ON_SIGNAL:
            os_need(argc, 2, "os.onSignal");
            return os_on_signal_value(
                os_signal_from_value(a0, "os.onSignal signal", false), a1);
        case M_OS_OFF_SIGNAL:
            os_need(argc, 1, "os.offSignal");
            return os_off_signal_value(
                os_signal_from_value(a0, "os.offSignal signal", false));
        case M_OS_PENDING_SIGNALS: {
            sigset_t set;
            if (sigpending(&set) != 0) os_fail("sigpending", errno);
            Value arr = tandem_array_new(4);
            for (int s = 1; s < NSIG; s++)
                if (sigismember(&set, s) == 1)
                    tandem_array_push(arr, from_double((double)s));
            return arr;
        }
        case M_OS_SIGPROCMASK:
            os_need(argc, 1, "os.sigprocmask");
            return os_sigprocmask_value(a0, argc > 1 ? a1 : V_UNDEF);
        case M_OS_ALARM:
            os_need(argc, 1, "os.alarm");
            return from_double((double)alarm(
                (unsigned int)os_arg_int(a0, "os.alarm seconds", 0, INT_MAX)));
        case M_OS_PAUSE:
            pause();
            return V_UNDEF;
        case M_OS_SET_EXIT_CODE:
            os_need(argc, 1, "os.setExitCode");
            os_exit_status = os_arg_int(a0, "os.setExitCode code", 0, 255);
            return V_UNDEF;

        // ---- environment ----
        case M_OS_GETENV: {
            os_need(argc, 1, "os.getenv");
            const char *name = os_arg_string(a0, "os.getenv name");
            const char *v = getenv(name);
            return v ? os_str_value(v) : V_UNDEF;
        }
        case M_OS_SETENV: {
            os_need(argc, 2, "os.setenv");
            const char *name = os_arg_string(a0, "os.setenv name");
            const char *value = os_arg_string(a1, "os.setenv value");
            bool overwrite = argc > 2 ? tandem_truthy(a2) : true;
            if (setenv(name, value, overwrite ? 1 : 0) != 0)
                os_fail("setenv", errno);
            return V_TRUE;
        }
        case M_OS_UNSETENV: {
            os_need(argc, 1, "os.unsetenv");
            if (unsetenv(os_arg_string(a0, "os.unsetenv name")) != 0)
                os_fail("unsetenv", errno);
            return V_UNDEF;
        }
        case M_OS_CLEARENV:
            if (os_clearenv() != 0) os_fail("clearenv", errno);
            return V_UNDEF;
        case M_OS_ENVIRON: return os_env_object();

        // ---- commands ----
        case M_OS_SYSTEM: {
            os_need(argc, 1, "os.system");
            const char *cmd = os_arg_string(a0, "os.system command");
            fflush(NULL);
            int r = system(cmd);
            if (r == -1) os_fail("system", errno);
            return from_double((double)r);
        }
        case M_OS_POPEN: {
            os_need(argc, 1, "os.popen");
            const char *cmd = os_arg_string(a0, "os.popen command");
            const char *mode =
                argc > 1 && a1 != V_UNDEF ? os_arg_string(a1, "os.popen mode")
                                         : "r";
            return os_popen_value(cmd, mode);
        }
        case M_OS_PCLOSE:
            os_need(argc, 1, "os.pclose");
            return os_pclose_value(
                os_arg_int(a0, "os.pclose fd", 0, INT_MAX));
        case M_OS_EXEC_SYNC: {
            os_need(argc, 1, "os.execSync");
            OsJob *j = os_job_new(M_OS_EXEC_SYNC);
            os_job_setup(j, a0, V_UNDEF, argc > 1 ? a1 : V_UNDEF, true);
            Value r = os_command_sync(j);
            return tandem_objmap_get(r, "stdout", 0, 0);
        }
        case M_OS_EXEC_FILE_SYNC: {
            os_need(argc, 1, "os.execFileSync");
            OsJob *j = os_job_new(M_OS_EXEC_FILE_SYNC);
            os_job_setup(j, a0, argc > 1 ? a1 : V_UNDEF,
                         argc > 2 ? a2 : V_UNDEF, false);
            Value r = os_command_sync(j);
            return tandem_objmap_get(r, "stdout", 0, 0);
        }
        case M_OS_SPAWN_SYNC: {
            os_need(argc, 1, "os.spawnSync");
            OsJob *j = os_job_new(M_OS_SPAWN_SYNC);
            os_job_setup(j, a0, argc > 1 ? a1 : V_UNDEF,
                         argc > 2 ? a2 : V_UNDEF, false);
            return os_command_sync_spawn(j);
        }
        case M_OS_SPAWN_ATTACHED: {
            os_need(argc, 1, "os.spawnAttached");
            OsJob *j = os_job_new(M_OS_SPAWN_ATTACHED);
            os_job_setup(j, a0, argc > 1 ? a1 : V_UNDEF,
                         argc > 2 ? a2 : V_UNDEF, false);
            j->inherit = true;
            return os_command_sync_spawn(j);
        }
        case M_OS_FORK: {
            fflush(NULL);
            pid_t pid = fork();
            if (pid < 0) os_fail("fork", errno);
            if (pid == 0) tandem_pool_atfork_child();
            return from_double((double)pid);
        }
        case M_OS_EXECV:
            return os_execv_value(false, false, argc, a, "os.execv");
        case M_OS_EXECVE:
            return os_execv_value(false, true, argc, a, "os.execve");
        case M_OS_EXECVP:
            return os_execv_value(true, false, argc, a, "os.execvp");
        case M_OS_EXECVPE:
            return os_execv_value(true, true, argc, a, "os.execvpe");
        case M_OS_EXECL:
            return os_execl_value(false, argc < 6 ? argc : 6, a, "os.execl");
        case M_OS_EXECLP:
            return os_execl_value(true, argc < 6 ? argc : 6, a, "os.execlp");
        case M_OS_WAIT: {
            int status = 0;
            pid_t p;
            do {
                p = wait(&status);
            } while (p < 0 && errno == EINTR);
            if (p < 0) os_fail("wait", errno);
            Value o = tandem_objmap_new();
            os_obj_num(o, "pid", (double)p);
            os_status_fields(o, status);
            os_obj_num(o, "rawStatus", (double)status);
            return o;
        }
        case M_OS_WAITPID: {
            os_need(argc, 1, "os.waitpid");
            pid_t pid = (pid_t)os_arg_int(a0, "os.waitpid pid", INT_MIN, INT_MAX);
            int options =
                argc > 1 ? os_arg_int(a1, "os.waitpid options", 0, INT_MAX) : 0;
            int status = 0;
            pid_t p;
            do {
                p = waitpid(pid, &status, options);
            } while (p < 0 && errno == EINTR);
            if (p < 0) os_fail("waitpid", errno);
            Value o = tandem_objmap_new();
            os_obj_num(o, "pid", (double)p);
            os_obj_bool(o, "changed", p != 0);
            os_obj_num(o, "rawStatus", (double)status);
            if (p != 0) {
                os_status_fields(o, status);
            } else {
                os_obj_null(o, "status");
                os_obj_null(o, "signal");
            }
            return o;
        }
        case M_OS_PIPE: {
            int fds[2];
            if (pipe(fds) != 0) os_fail("pipe", errno);
            Value arr = tandem_array_new(2);
            tandem_array_push(arr, from_double((double)fds[0]));
            tandem_array_push(arr, from_double((double)fds[1]));
            return arr;
        }
        case M_OS_DUP: {
            os_need(argc, 1, "os.dup");
            int fd = dup(os_arg_int(a0, "os.dup fd", 0, INT_MAX));
            if (fd < 0) os_fail("dup", errno);
            return from_double((double)fd);
        }
        case M_OS_DUP2: {
            os_need(argc, 2, "os.dup2");
            int oldfd = os_arg_int(a0, "os.dup2 oldfd", 0, INT_MAX);
            int newfd = os_arg_int(a1, "os.dup2 newfd", 0, INT_MAX);
            if (dup2(oldfd, newfd) < 0) os_fail("dup2", errno);
            return from_double((double)newfd);
        }
        case M_OS_CLOSE: {
            os_need(argc, 1, "os.close");
            if (close(os_arg_int(a0, "os.close fd", 0, INT_MAX)) != 0)
                os_fail("close", errno);
            return V_UNDEF;
        }

        // ---- helpers ----
        case M_OS_DECODE_STATUS: {
            os_need(argc, 1, "os.decodeStatus");
            return os_status_value(
                os_arg_int(a0, "os.decodeStatus status", 0, INT_MAX));
        }
        case M_OS_SET_TITLE: {
            os_need(argc, 1, "os.setTitle");
            const char *title = os_arg_string(a0, "os.setTitle title");
            size_t n = strlen(title);
            if (n > 15) n = 15; // Linux keeps 15 bytes of comm
            memcpy(os_title, title, n);
            os_title[n] = 0;
            os_set_proc_name(os_title);
            return V_UNDEF;
        }
        case M_OS_EMIT_WARNING: {
            os_need(argc, 1, "os.emitWarning");
            const char *msg = os_arg_string(a0, "os.emitWarning message");
            const char *type =
                argc > 1 && a1 != V_UNDEF
                    ? os_arg_string(a1, "os.emitWarning type")
                    : "Warning";
            fprintf(stderr, "%s: %s\n", type, msg);
            fflush(stderr);
            return V_UNDEF;
        }
        case M_OS_NEXT_TICK: {
            os_need(argc, 1, "os.nextTick");
            if (!os_callable(a0))
                os_raise_msg("Type error: os.nextTick expects a function");
            Value none[1] = {V_UNDEF};
            tandem_async_newv(a0, 0, none);
            return V_UNDEF;
        }
        case M_OS_ON_EXIT: {
            os_need(argc, 1, "os.onExit");
            if (!os_callable(a0))
                os_raise_msg("Type error: os.onExit expects a function");
            if (os_exit_handler_count >= OS_MAX_EXIT_HANDLERS)
                os_raise_msg("Range error: too many exit handlers");
            if (!os_exit_roots) {
                tandem_gc_add_root_range(os_exit_handlers, OS_MAX_EXIT_HANDLERS);
                os_exit_roots = true;
            }
            os_exit_handlers[os_exit_handler_count++] = a0;
            return V_UNDEF;
        }
        case M_OS_ISATTY: {
            os_need(argc, 1, "os.isatty");
            return isatty(os_arg_int(a0, "os.isatty fd", 0, INT_MAX)) ? V_TRUE
                                                                     : V_FALSE;
        }
        case M_OS_TTYNAME: {
            os_need(argc, 1, "os.ttyname");
            char *n = ttyname(os_arg_int(a0, "os.ttyname fd", 0, INT_MAX));
            return n ? os_str_value(n) : V_UNDEF;
        }
        case M_OS_GETPWNAM: {
            os_need(argc, 1, "os.getpwnam");
            struct passwd *pw =
                getpwnam(os_arg_string(a0, "os.getpwnam name"));
            return pw ? os_passwd_object(pw) : V_UNDEF;
        }
        case M_OS_GETPWUID: {
            os_need(argc, 1, "os.getpwuid");
            struct passwd *pw =
                getpwuid((uid_t)os_arg_int(a0, "os.getpwuid uid", 0, INT_MAX));
            return pw ? os_passwd_object(pw) : V_UNDEF;
        }
        case M_OS_GETGRNAM: {
            os_need(argc, 1, "os.getgrnam");
            struct group *gr =
                getgrnam(os_arg_string(a0, "os.getgrnam name"));
            return gr ? os_group_object(gr) : V_UNDEF;
        }
        case M_OS_GETGRGID: {
            os_need(argc, 1, "os.getgrgid");
            struct group *gr =
                getgrgid((gid_t)os_arg_int(a0, "os.getgrgid gid", 0, INT_MAX));
            return gr ? os_group_object(gr) : V_UNDEF;
        }
        case M_OS_CONSTRAINED_MEMORY:
            return os_totalmem_value();
        case M_OS_AVAILABLE_MEMORY:
            return os_freemem_value();
        case M_OS_HOMEDIR:
            return os_str_value(os_home_dir());
        case M_OS_TMPDIR:
            return os_str_value(os_tmp_dir());
        case M_OS_LOAD_ENV_FILE: {
            const char *path =
                argc > 0 && a0 != V_UNDEF
                    ? os_arg_string(a0, "os.loadEnvFile path")
                    : ".env";
            char *text = os_slurp(path);
            if (!text) {
                char buf[OS_PATH_MAX + 64];
                snprintf(buf, sizeof buf, "Error: cannot read env file '%s'", path);
                os_raise_msg(buf);
            }
            char *line = text;
            while (line && *line) {
                char *nl = strchr(line, '\n');
                if (nl) *nl = 0;
                char *p = line;
                while (*p == ' ' || *p == '\t') p++;
                if (*p && *p != '#') {
                    if (!strncmp(p, "export ", 7)) p += 7;
                    char *eq = strchr(p, '=');
                    if (eq) {
                        *eq = 0;
                        char *key = p;
                        char *val = eq + 1;
                        char *end = key + strlen(key);
                        while (end > key &&
                               (end[-1] == ' ' || end[-1] == '\t'))
                            *--end = 0;
                        while (*val == ' ' || *val == '\t') val++;
                        size_t vlen = strlen(val);
                        while (vlen &&
                               (val[vlen - 1] == ' ' || val[vlen - 1] == '\t'))
                            val[--vlen] = 0;
                        if (vlen >= 2 &&
                            ((val[0] == '"' && val[vlen - 1] == '"') ||
                             (val[0] == '\'' && val[vlen - 1] == '\''))) {
                            val[vlen - 1] = 0;
                            val++;
                        }
                        if (*key && setenv(key, val, 1) != 0) {
                            int err = errno;
                            free(text);
                            os_fail("setenv", err);
                        }
                    }
                }
                line = nl ? nl + 1 : NULL;
            }
            free(text);
            return V_UNDEF;
        }

        default:
            tandem_panic("Type error: unknown os method", 0, 0);
            return V_UNDEF;
    }
}

static Value os_async_method(uint32_t id, int argc, Value a0, Value a1,
                             Value a2, Value a3, Value a4, Value a5) {
    OsJob *j = (OsJob *)calloc(1, sizeof *j);
    if (!j) return tandem_promise_rejected(os_str_value("Error: ENOMEM"));
    j->op = (int)id;
    j->max_buffer = OS_CAPTURE_DEFAULT;

    jmp_buf buf;
    jmp_buf *prev = os_jmp;
    os_jmp = &buf;
    if (setjmp(buf) != 0) {
        os_jmp = prev;
        Value err = tandem_exception_take();
        os_job_free(j);
        return tandem_promise_rejected(err);
    }
    if (id == M_OS_EXEC) {
        os_need(argc, 1, "os.exec");
        os_job_setup(j, a0, V_UNDEF, argc > 1 ? a1 : V_UNDEF, true);
    } else if (id == M_OS_EXEC_FILE) {
        os_need(argc, 1, "os.execFile");
        os_job_setup(j, a0, argc > 1 ? a1 : V_UNDEF, argc > 2 ? a2 : V_UNDEF,
                     false);
    } else {
        os_need(argc, 1, "os.spawn");
        os_job_setup(j, a0, argc > 1 ? a1 : V_UNDEF, argc > 2 ? a2 : V_UNDEF,
                     false);
    }
    os_jmp = prev;
    return os_command_async(j);
}

// `os.execl` and `os.execlp` take any number of arguments in the reference, and
// the six slots this dispatch is written in could not carry more: a seventh was
// dropped, so the child ran a command line the caller never wrote. A call wider
// than six slots arrives here with the whole argv and returns V_UNDEF for every
// other method.
Value tandem_os_method_many(uint32_t id, int argc, Value *argv) {
    if (id == M_OS_EXECL) return os_execl_value(false, argc, argv, "os.execl");
    if (id == M_OS_EXECLP) return os_execl_value(true, argc, argv, "os.execlp");
    return V_UNDEF;
}

Value tandem_os_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5) {
    Value tdm_out = V_UNDEF;
    if (tandem_tdm_try("os", id, argc, a0, a1, a2, a3, a4, a5, &tdm_out))
        return tdm_out;
    if (id == M_OS_EXEC || id == M_OS_EXEC_FILE || id == M_OS_SPAWN)
        return os_async_method(id, argc, a0, a1, a2, a3, a4, a5);

    // The host-method boundary is also the exception boundary: errors raised
    // anywhere below it are parked as a Tandem exception and return here.
    jmp_buf buf;
    jmp_buf *prev = os_jmp;
    os_jmp = &buf;
    if (setjmp(buf) != 0) {
        os_jmp = prev;
        return V_UNDEF;
    }
    Value out = os_dispatch(id, argc, a0, a1, a2, a3, a4, a5);
    os_jmp = prev;
    return out;
}
