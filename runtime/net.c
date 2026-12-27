// Tandem runtime: TCP sockets and the HTTP client and server.
//
// Sockets are plain file descriptors exposed as numbers, so a program can
// hand one to anything else that speaks descriptors. They are non-blocking:
// when an operation cannot make progress the calling coroutine parks on the
// descriptor (tandem_wait_fd) and the scheduler polls, which is what lets a
// server and a client run in the same program without threads.
//
// HTTPS uses the system OpenSSL, loaded with dlopen at the first https
// request. That keeps the build free of a TLS dependency: a machine without
// OpenSSL still builds and runs plain HTTP programs.

#define _GNU_SOURCE
#include "tandem.h"
#include "crypto.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

// ---- argument helpers ----------------------------------------------------

static Str *str_arg(Value v) { return str_view(tandem_str_from_value(v)); }

static double num_arg(Value v, double dflt) {
    return is_num(v) ? to_double(v) : dflt;
}

static void net_panic(const char *what, const char *detail) {
    char buf[512];
    snprintf(buf, sizeof buf, "%s: %s", what, detail);
    tandem_panic(buf, 0, 0);
}

static void net_errno(const char *what) {
    net_panic(what, strerror(errno));
}

// ---- growable byte buffer ------------------------------------------------

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} Buf;

static void buf_init(Buf *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void buf_free(Buf *b) {
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

static void buf_add(Buf *b, const void *data, size_t n) {
    if (n == 0) return;
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 64;
        while (cap < b->len + n + 1) cap *= 2;
        char *grown = (char *)realloc(b->data, cap);
        if (!grown) {
            tandem_panic("out of memory", 0, 0);
            return;
        }
        b->data = grown;
        b->cap = cap;
    }
    memcpy(b->data + b->len, data, n);
    b->len += n;
    b->data[b->len] = 0;
}

static void buf_str(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }

static void buf_printf(Buf *b, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n < sizeof tmp) {
        buf_add(b, tmp, (size_t)n);
        return;
    }
    char *big = (char *)malloc((size_t)n + 1);
    if (!big) tandem_panic("out of memory", 0, 0);
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    buf_add(b, big, (size_t)n);
    free(big);
}

// ---- per-descriptor timeouts --------------------------------------------

typedef struct {
    bool used;
    double ms;
    bool explicit; // set by the program, so a timeout is an error
} FdTimeout;

// Indexed by descriptor, so lookups are O(1) instead of a linear scan.
static FdTimeout *timeouts = NULL;
static size_t timeouts_cap = 0;

static FdTimeout *timeout_slot(int fd, bool create) {
    if (fd < 0) return NULL;
    if ((size_t)fd >= timeouts_cap) {
        if (!create) return NULL;
        size_t cap = timeouts_cap ? timeouts_cap : 16;
        while (cap <= (size_t)fd) cap *= 2;
        FdTimeout *grown = (FdTimeout *)realloc(timeouts, cap * sizeof *grown);
        if (!grown) tandem_panic("out of memory", 0, 0);
        memset(grown + timeouts_cap, 0, (cap - timeouts_cap) * sizeof *grown);
        timeouts = grown;
        timeouts_cap = cap;
    }
    return &timeouts[fd];
}

static double timeout_for(int fd) {
    FdTimeout *t = timeout_slot(fd, false);
    return t && t->used ? t->ms : -1;
}

static bool timeout_explicit(int fd) {
    FdTimeout *t = timeout_slot(fd, false);
    return t && t->used && t->explicit;
}

static void timeout_put(int fd, double ms, bool explicit) {
    FdTimeout *t = timeout_slot(fd, true);
    if (!t) return;
    t->used = true;
    t->ms = ms;
    t->explicit = explicit;
}

static void timeout_set(int fd, double ms) { timeout_put(fd, ms, true); }

// The default bound on a connection: expiring it just means the peer is gone.
static void timeout_set_default(int fd, double ms) { timeout_put(fd, ms, false); }

static void timeout_forget(int fd) {
    FdTimeout *t = timeout_slot(fd, false);
    if (t) t->used = false;
}

// Waits for I/O, returning false when the descriptor's timeout expired. A
// read or write on an established connection treats that as a dead peer; a
// connect or accept treats it as an error.
static bool wait_io_ms(int fd, int events) {
    double ms = timeout_for(fd);
    return tandem_wait_fd_ms(fd, events, ms);
}

static void wait_io(int fd, int events) {
    if (!wait_io_ms(fd, events)) net_panic("net", "operation timed out");
}

// A connection that stops making progress is closed after this long. Programs
// override it per descriptor with net.setTimeout; 0 waits forever.
#define NET_DEFAULT_TIMEOUT_MS 30000.0

// ---- name resolution off the event loop ----------------------------------
//
// getaddrinfo can spend seconds in the resolver, and while it runs on the
// event-loop thread no timer, socket or coroutine makes progress. Copy the
// inputs into plain C strings, run it on the BLOCKING pool, and park the
// coroutine until the result is ready: the loop keeps serving everything else.
// The result itself is plain libc memory, freed by freeaddrinfo on the loop.
// A blocking pool job cannot be cancelled once a worker runs it, but the
// waiting coroutine need not wait forever: race the job's promise with a
// timer. Job state is heap-owned and refcounted so it outlives an abandoned
// wait; the worker keeps running until libc returns.
#define NET_JOB_TIMEOUT_MS 30000.0

static int job_timeout_ms(void) {
    // Test hook: a short timeout makes the race deterministic to test.
    const char *v = getenv("TANDEM_TEST_POOL_TIMEOUT_MS");
    if (v && *v) {
        int ms = atoi(v);
        if (ms > 0) return ms;
    }
    return (int)NET_JOB_TIMEOUT_MS;
}

// True when the job finished first (its done callback resolved V_TRUE),
// false when the timer won.
static bool await_job(Value promise) {
    Value timer = tandem_promise_delay((double)job_timeout_ms());
    Value raced = tandem_promise_race_pair(promise, timer);
    return tandem_await(raced, 0, 0) == V_TRUE;
}

typedef struct {
    char *host;
    char *service;
    struct addrinfo hints;
    int rc;
    struct addrinfo *res;
    Value promise;
    int refs;
    bool finished;
    bool abandoned;
} ResolveJob;

static void resolve_job_release(ResolveJob *r) {
    if (--r->refs > 0) return;
    free(r->host);
    free(r->service);
    free(r);
}

static void resolve_job_run(void *arg) {
    ResolveJob *r = (ResolveJob *)arg;
    // Test hook: makes "a slow lookup does not delay a timer" deterministic
    // without depending on a real resolver's timing. Never set in normal use.
    const char *delay = getenv("TANDEM_TEST_DNS_DELAY_MS");
    if (delay && *delay) {
        long ms = strtol(delay, NULL, 10);
        if (ms > 0) {
            struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
            nanosleep(&ts, NULL);
        }
    }
    r->rc = getaddrinfo(r->host, r->service, &r->hints, &r->res);
}

static void resolve_job_done(void *arg) {
    ResolveJob *r = (ResolveJob *)arg;
    r->finished = true;
    if (r->abandoned) {
        // The waiter gave up: nobody will read the result.
        if (r->res) freeaddrinfo(r->res);
        r->res = NULL;
    } else {
        tandem_promise_resolve(r->promise, V_TRUE);
    }
    resolve_job_release(r);
}

static int net_getaddrinfo(const char *host, const char *service,
                           const struct addrinfo *hints,
                           struct addrinfo **res) {
    // A NULL host means "any address" (AI_PASSIVE) and a numeric literal
    // needs no resolver, so both stay inline: no thread hand-off for the
    // common 127.0.0.1 / ::1 cases.
    if (!host) {
        struct addrinfo direct;
        if (hints) direct = *hints;
        else memset(&direct, 0, sizeof direct);
        return getaddrinfo(NULL, service, &direct, res);
    }
    struct in_addr a4;
    struct in6_addr a6;
    if (inet_pton(AF_INET, host, &a4) == 1 ||
        inet_pton(AF_INET6, host, &a6) == 1) {
        struct addrinfo direct;
        if (hints) direct = *hints;
        else memset(&direct, 0, sizeof direct);
        direct.ai_flags |= AI_NUMERICHOST;
        return getaddrinfo(host, service, &direct, res);
    }

    ResolveJob *r = (ResolveJob *)calloc(1, sizeof *r);
    if (!r) tandem_panic("out of memory", 0, 0);
    r->refs = 2; // this frame and the completion callback
    if (host) {
        r->host = strdup(host);
        if (!r->host) tandem_panic("out of memory", 0, 0);
    }
    if (service) {
        r->service = strdup(service);
        if (!r->service) tandem_panic("out of memory", 0, 0);
    }
    if (hints) r->hints = *hints;
    r->promise = tandem_promise_new();
    TandemPoolJob job = {resolve_job_run, resolve_job_done, r, r->promise};
    tandem_pool_submit_wait(TANDEM_POOL_BLOCKING, &job);

    bool done_in_time = await_job(r->promise);
    if (!done_in_time && !r->finished) r->abandoned = true;
    int rc;
    struct addrinfo *answer;
    if (r->finished && !r->abandoned) {
        rc = r->rc;
        answer = r->res;
    } else {
        rc = EAI_AGAIN;
        answer = NULL;
    }
    resolve_job_release(r);
    *res = answer;
    return rc;
}

// ---- TCP sockets --------------------------------------------------------

static void set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
        net_errno("net");
}

static void set_nodelay(int fd) {
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
}

static int resolve_port(Value v) {
    double port = num_arg(v, -1);
    if (port < 0 || port > 65535 || port != (double)(int)port)
        tandem_panic("net: port must be an integer from 0 to 65535", 0, 0);
    return (int)port;
}

static int tcp_listen(const char *host, int port, const char *who) {
    char service[16];
    snprintf(service, sizeof service, "%d", port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    int rc = net_getaddrinfo(host, service, &hints, &res);
    if (rc != 0) net_panic(who, gai_strerror(rc));

    int fd = -1, err = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            err = errno;
            continue;
        }
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(fd, ai->ai_addr, ai->ai_addrlen) == 0 && listen(fd, 128) == 0)
            break;
        err = errno;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        errno = err;
        net_errno(who);
    }
    set_nonblocking(fd);
    return fd;
}

static int tcp_connect(const char *host, int port, const char *who) {
    char service[16];
    snprintf(service, sizeof service, "%d", port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int rc = net_getaddrinfo(host, service, &hints, &res);
    if (rc != 0) net_panic(who, gai_strerror(rc));

    int fd = -1, err = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            err = errno;
            continue;
        }
        set_nonblocking(fd);
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        if (errno == EINPROGRESS) {
            wait_io(fd, TANDEM_WAIT_WRITE);
            int soerr = 0;
            socklen_t len = sizeof soerr;
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &len) == 0 &&
                soerr == 0)
                break;
            err = soerr ? soerr : errno;
        } else {
            err = errno;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        errno = err;
        net_errno(who);
    }
    set_nodelay(fd);
    timeout_set_default(fd, NET_DEFAULT_TIMEOUT_MS);
    return fd;
}

static int tcp_accept(int fd) {
    for (;;) {
        int conn = accept(fd, NULL, NULL);
        if (conn >= 0) {
            set_nonblocking(conn);
            set_nodelay(conn);
            // A silent peer must not park the serving coroutine forever.
            timeout_set_default(conn, NET_DEFAULT_TIMEOUT_MS);
            return conn;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            wait_io(fd, TANDEM_WAIT_READ);
            continue;
        }
        if (errno == EINTR) continue;
        net_errno("net.accept");
    }
}

// Advisory writes (a flow-control update, a close frame) may race with the
// peer closing; they set this so a broken pipe is not an error.
static bool soft_io = false;

// A transport error on an established connection (peer reset, timed out,
// already shut down) is a dead connection, not a reason to abort the process.
static bool dead_connection(int err) {
    return err == ECONNRESET || err == ECONNABORTED || err == ETIMEDOUT ||
           err == ENOTCONN || err == EPIPE;
}

static size_t tcp_send_all(int fd, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, data + off, len - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (!wait_io_ms(fd, TANDEM_WAIT_WRITE)) {
                if (timeout_explicit(fd)) net_panic("net", "operation timed out");
                return off;
            }
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (soft_io || dead_connection(errno))) return off;
        net_errno("net.send");
    }
    return off;
}

static long tcp_recv_named(int fd, char *buf, size_t want, const char *who) {
    for (;;) {
        ssize_t n = recv(fd, buf, want, 0);
        if (n >= 0) return (long)n;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            // The default timeout reads as end of stream; an explicit one is
            // still the error the program asked for.
            if (!wait_io_ms(fd, TANDEM_WAIT_READ)) {
                if (timeout_explicit(fd)) net_panic("net", "operation timed out");
                return 0;
            }
            continue;
        }
        if (errno == EINTR) continue;
        if (dead_connection(errno)) return 0;
        net_errno(who);
    }
}

static long tcp_recv(int fd, char *buf, size_t want) {
    return tcp_recv_named(fd, buf, want, "net.recv");
}

// ---- unix domain sockets ------------------------------------------------
//
// A path, not a port: AF_UNIX sockets share the descriptor surface with the
// TCP ones, so net.send / net.recv / net.accept work on them unchanged. The
// path is the program's to remove; nothing here unlinks a file it did not make.

static socklen_t unix_addr(struct sockaddr_un *addr, const char *path,
                           const char *who) {
    memset(addr, 0, sizeof *addr);
    addr->sun_family = AF_UNIX;
    if (strlen(path) >= sizeof addr->sun_path)
        net_panic(who, "the path is too long for a unix socket");
    memcpy(addr->sun_path, path, strlen(path) + 1);
    return (socklen_t)(sizeof addr->sun_family + strlen(path) + 1);
}

static int unix_listen(const char *path, int backlog, const char *who) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) net_errno(who);
    struct sockaddr_un addr;
    socklen_t len = unix_addr(&addr, path, who);
    if (bind(fd, (struct sockaddr *)&addr, len) != 0) {
        int err = errno;
        close(fd);
        errno = err;
        net_errno(who);
    }
    if (listen(fd, backlog) != 0) {
        int err = errno;
        close(fd);
        errno = err;
        net_errno(who);
    }
    set_nonblocking(fd);
    return fd;
}

// ---- UDP sockets --------------------------------------------------------
//
// Datagrams are atomic: a send either goes out whole or fails. A bound
// socket can reply to a sender using the address udpRecv reports, while a
// connected one talks to its peer through net.send / net.recv.

static int unix_connect(const char *path, const char *who) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) net_errno(who);
    struct sockaddr_un addr;
    socklen_t len = unix_addr(&addr, path, who);
    set_nonblocking(fd);
    for (;;) {
        if (connect(fd, (struct sockaddr *)&addr, len) == 0) return fd;
        if (errno == EINPROGRESS) {
            // A full backlog reports progress and answers later: the wait is
            // the same one a TCP connect does, SO_ERROR included.
            int soerr = 0;
            socklen_t slen = sizeof soerr;
            if (!wait_io_ms(fd, TANDEM_WAIT_WRITE) ||
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) != 0 ||
                soerr != 0) {
                close(fd);
                errno = soerr ? soerr : ETIMEDOUT;
                net_errno(who);
            }
            return fd;
        }
        if (errno == EAGAIN) {
            wait_io(fd, TANDEM_WAIT_WRITE);
            continue;
        }
        int err = errno;
        close(fd);
        errno = err;
        net_errno(who);
    }
}

static int udp_bind(const char *host, int port, const char *who) {
    char service[16];
    snprintf(service, sizeof service, "%d", port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_PASSIVE;
    int rc = net_getaddrinfo(host, service, &hints, &res);
    if (rc != 0) net_panic(who, gai_strerror(rc));

    int fd = -1, err = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            err = errno;
            continue;
        }
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        err = errno;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        errno = err;
        net_errno(who);
    }
    set_nonblocking(fd);
    return fd;
}

static int udp_connect(const char *host, int port, const char *who) {
    char service[16];
    snprintf(service, sizeof service, "%d", port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    int rc = net_getaddrinfo(host, service, &hints, &res);
    if (rc != 0) net_panic(who, gai_strerror(rc));

    int fd = -1, err = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            err = errno;
            continue;
        }
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        err = errno;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        errno = err;
        net_errno(who);
    }
    set_nonblocking(fd);
    return fd;
}

static long udp_send_to(int fd, const char *host, int port, const char *data,
                        size_t len) {
    char service[16];
    snprintf(service, sizeof service, "%d", port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    int rc = net_getaddrinfo(host, service, &hints, &res);
    if (rc != 0) net_panic("net.udpSend", gai_strerror(rc));

    long sent = -1;
    int err = 0;
    for (struct addrinfo *ai = res; ai && sent < 0; ai = ai->ai_next) {
        for (;;) {
            ssize_t n = sendto(fd, data, len, MSG_NOSIGNAL, ai->ai_addr,
                               ai->ai_addrlen);
            if (n >= 0) {
                sent = (long)n;
                break;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                wait_io(fd, TANDEM_WAIT_WRITE);
                continue;
            }
            if (errno == EINTR) continue;
            err = errno;
            break;
        }
    }
    freeaddrinfo(res);
    if (sent < 0) {
        errno = err ? err : EIO;
        net_errno("net.udpSend");
    }
    return sent;
}

static Value udp_recv_from(int fd, size_t want, bool as_bytes) {
    char *buf = (char *)malloc(want ? want : 1);
    if (!buf) tandem_panic("out of memory", 0, 0);
    for (;;) {
        struct sockaddr_storage ss;
        memset(&ss, 0, sizeof ss);
        socklen_t slen = sizeof ss;
        ssize_t n = recvfrom(fd, buf, want, 0, (struct sockaddr *)&ss, &slen);
        if (n >= 0) {
            char host[INET6_ADDRSTRLEN] = "unknown";
            char service[16] = "0";
            getnameinfo((struct sockaddr *)&ss, slen, host, sizeof host, service,
                        sizeof service, NI_NUMERICHOST | NI_NUMERICSERV);
            Value out = tandem_objmap_new();
            if (as_bytes) {
                Value bytes = tandem_array_new((size_t)n);
                for (long i = 0; i < (long)n; i++)
                    tandem_array_push(bytes,
                                      from_double((double)(unsigned char)buf[i]));
                tandem_objmap_set(out, "data", bytes);
            } else {
                tandem_objmap_set(out, "data", tandem_str_new(buf, (size_t)n));
            }
            tandem_objmap_set(out, "host", tandem_str_new(host, strlen(host)));
            tandem_objmap_set(out, "port", from_double((double)atoi(service)));
            free(buf);
            return out;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            wait_io(fd, TANDEM_WAIT_READ);
            continue;
        }
        if (errno == EINTR) continue;
        free(buf);
        net_errno("net.udpRecv");
    }
}

static int tcp_local_port(int fd) {
    struct sockaddr_storage ss;
    memset(&ss, 0, sizeof ss);
    socklen_t len = sizeof ss;
    if (getsockname(fd, (struct sockaddr *)&ss, &len) != 0)
        net_errno("net.localPort");
    if (ss.ss_family == AF_INET)
        return (int)ntohs(((struct sockaddr_in *)&ss)->sin_port);
    if (ss.ss_family == AF_INET6)
        return (int)ntohs(((struct sockaddr_in6 *)&ss)->sin6_port);
    tandem_panic("net.localPort: unsupported address family", 0, 0);
    return 0;
}

// The peer or local address of a socket, as { host, port }.
static Value address_of(int fd, bool peer) {
    struct sockaddr_storage ss;
    memset(&ss, 0, sizeof ss);
    socklen_t len = sizeof ss;
    int rc = peer ? getpeername(fd, (struct sockaddr *)&ss, &len)
                  : getsockname(fd, (struct sockaddr *)&ss, &len);
    if (rc != 0) net_errno(peer ? "net.peerAddress" : "net.localAddress");
    char host[INET6_ADDRSTRLEN] = "unknown";
    char service[16] = "0";
    getnameinfo((struct sockaddr *)&ss, len, host, sizeof host, service,
                sizeof service, NI_NUMERICHOST | NI_NUMERICSERV);
    Value out = tandem_objmap_new();
    tandem_objmap_set(out, "host", tandem_str_new(host, strlen(host)));
    tandem_objmap_set(out, "port", from_double((double)atoi(service)));
    return out;
}

// Every numeric address a name resolves to, in the resolver's order.
static Value resolve_host(Value hostv) {
    Str *host = str_arg(hostv);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int rc = net_getaddrinfo(host->data, NULL, &hints, &res);
    if (rc != 0) net_panic("net.resolve", gai_strerror(rc));
    Value out = tandem_array_new(4);
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        char text[INET6_ADDRSTRLEN];
        if (getnameinfo(ai->ai_addr, ai->ai_addrlen, text, sizeof text, NULL, 0,
                        NI_NUMERICHOST) == 0)
            tandem_array_push(out, tandem_str_new(text, strlen(text)));
    }
    freeaddrinfo(res);
    return out;
}

// ---- DNS records --------------------------------------------------------
//
// getaddrinfo only answers A/AAAA queries. MX, TXT and SRV records come from
// the resolver library (libresolv), loaded at run time like OpenSSL, and the
// answer section is parsed here.

typedef struct {
    void *lib;
    int (*res_query)(const char *, int, int, unsigned char *, int);
} ResolverApi;

static ResolverApi dns;
static bool dns_tried = false, dns_ready = false;

static bool dns_load(void) {
    if (dns_tried) return dns_ready;
    dns_tried = true;
    static const char *const names[] = {"libresolv.so.2", "libresolv.so",
#ifdef __APPLE__
                                        "libresolv.dylib", "/usr/lib/libresolv.dylib",
#endif
                                        NULL};
    for (int i = 0; names[i]; i++) {
        dns.lib = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
        if (dns.lib) break;
    }
    if (!dns.lib) return dns_ready = false;
    void *sym = dlsym(dns.lib, "res_query");
    if (!sym) {
        dlclose(dns.lib);
        dns.lib = NULL;
        return dns_ready = false;
    }
    memcpy(&dns.res_query, &sym, sizeof sym);
    return dns_ready = true;
}

// Reads a possibly compressed name at `off`. Returns the bytes the name
// occupies there, or 0 when the message is malformed.
static size_t dns_name(const unsigned char *msg, size_t len, size_t off, char *out,
                       size_t cap) {
    size_t pos = off, used = 0, written = 0;
    bool jumped = false;
    for (int guard = 0; guard < 128; guard++) {
        if (pos >= len) return 0;
        unsigned char c = msg[pos];
        if ((c & 0xC0) == 0xC0) {
            if (pos + 1 >= len) return 0;
            if (!jumped) used = pos + 2 - off;
            jumped = true;
            pos = ((size_t)(c & 0x3F) << 8) | msg[pos + 1];
            continue;
        }
        if (c == 0) {
            if (!jumped) used = pos + 1 - off;
            break;
        }
        if (pos + c + 1 > len || written + c + 2 > cap) return 0;
        memcpy(out + written, msg + pos + 1, c);
        written += c;
        out[written++] = '.';
        pos += c + 1;
    }
    if (written) written--;
    out[written] = 0;
    return used;
}

static uint16_t dns_u16(const unsigned char *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

// res_query blocks on the resolver, so it runs on the worker pool like
// getaddrinfo: the answer buffer travels back as plain C data.
typedef struct {
    char *name;
    int type;
    int n;
    unsigned char msg[4096];
    Value promise;
    int refs;
} DnsJob;

static void dns_job_release(DnsJob *r) {
    if (--r->refs > 0) return;
    free(r->name);
    free(r);
}

static void dns_job_run(void *arg) {
    DnsJob *r = (DnsJob *)arg;
    // Test hook, as for getaddrinfo: makes the lookup slow deterministically.
    const char *delay = getenv("TANDEM_TEST_DNS_DELAY_MS");
    if (delay && *delay) {
        long ms = strtol(delay, NULL, 10);
        if (ms > 0) {
            struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
            nanosleep(&ts, NULL);
        }
    }
    r->n = dns.res_query(r->name, 1 /* IN */, r->type, r->msg, (int)sizeof r->msg);
}

static void dns_job_done(void *arg) {
    DnsJob *r = (DnsJob *)arg;
    tandem_promise_resolve(r->promise, V_TRUE);
    dns_job_release(r);
}

static int dns_hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Test hook: a hex-encoded DNS response, so the answer parser can be driven
// without a network. Never set in normal use.
static int test_dns_answer(unsigned char *msg, int cap) {
    const char *hex = getenv("TANDEM_TEST_DNS_ANSWER");
    if (!hex || !*hex) return -1;
    int n = 0;
    for (const char *p = hex; p[0] && p[1] && n < cap; p += 2) {
        int hi = dns_hex(p[0]), lo = dns_hex(p[1]);
        if (hi < 0 || lo < 0) break;
        msg[n++] = (unsigned char)(hi * 16 + lo);
    }
    return n;
}

static Value dns_lookup(Value namev, int type) {
    Str *name = str_arg(namev);
    DnsJob *r = (DnsJob *)calloc(1, sizeof *r);
    if (!r) tandem_panic("out of memory", 0, 0);
    r->type = type;
    r->refs = 2; // this frame and the completion callback
    bool finished = true;
    int injected = test_dns_answer(r->msg, (int)sizeof r->msg);
    if (injected >= 0) {
        r->n = injected;
        r->refs = 1; // no worker will touch it
    } else {
        if (!dns_load())
            tandem_panic("net: the system resolver library is not available", 0, 0);
        r->name = strdup(name->data);
        if (!r->name) tandem_panic("out of memory", 0, 0);
        r->promise = tandem_promise_new();
        TandemPoolJob job = {dns_job_run, dns_job_done, r, r->promise};
        tandem_pool_submit_wait(TANDEM_POOL_BLOCKING, &job);
        finished = await_job(r->promise);
    }
    unsigned char answer[4096];
    int n = -1;
    if (finished) {
        // The worker is done (or never ran), so reading its buffer is safe.
        memcpy(answer, r->msg, sizeof answer);
        n = r->n;
    }
    dns_job_release(r);
    Value out = tandem_array_new(4);
    if (n < 12) return out; // no answer, timed out, or the name does not exist
    const unsigned char *msg = answer;
    if (n < 12) return out; // no answer, or the name does not exist
    int questions = dns_u16(msg + 4);
    int answers = dns_u16(msg + 6);
    size_t off = 12;
    char owner[256];
    for (int i = 0; i < questions; i++) {
        size_t used = dns_name(msg, (size_t)n, off, owner, sizeof owner);
        if (!used) return out;
        off += used + 4;
    }
    for (int i = 0; i < answers && off + 10 <= (size_t)n; i++) {
        size_t used = dns_name(msg, (size_t)n, off, owner, sizeof owner);
        if (!used) break;
        off += used;
        int rtype = dns_u16(msg + off);
        int rdlen = dns_u16(msg + off + 8);
        off += 10;
        if (off + (size_t)rdlen > (size_t)n) break;
        if (rtype == type) {
            if (type == 15 && rdlen >= 3) { // MX: preference, exchange
                char target[256];
                if (dns_name(msg, (size_t)n, off + 2, target, sizeof target)) {
                    Value rec = tandem_objmap_new();
                    tandem_objmap_set(rec, "priority",
                                      from_double((double)dns_u16(msg + off)));
                    tandem_objmap_set(rec, "host",
                                      tandem_str_new(target, strlen(target)));
                    tandem_array_push(out, rec);
                }
            } else if (type == 16) { // TXT: one or more length-prefixed strings
                Buf text;
                buf_init(&text);
                size_t at = off, end = off + (size_t)rdlen;
                while (at < end) {
                    unsigned clen = msg[at++];
                    if (at + clen > end) break;
                    buf_add(&text, msg + at, clen);
                    at += clen;
                }
                tandem_array_push(out, tandem_str_new(text.data ? text.data : "",
                                                      text.len));
                buf_free(&text);
            } else if (type == 33 && rdlen >= 7) { // SRV: priority, weight, port, target
                char target[256];
                if (dns_name(msg, (size_t)n, off + 6, target, sizeof target)) {
                    Value rec = tandem_objmap_new();
                    tandem_objmap_set(rec, "priority",
                                      from_double((double)dns_u16(msg + off)));
                    tandem_objmap_set(rec, "weight",
                                      from_double((double)dns_u16(msg + off + 2)));
                    tandem_objmap_set(rec, "port",
                                      from_double((double)dns_u16(msg + off + 4)));
                    tandem_objmap_set(rec, "target",
                                      tandem_str_new(target, strlen(target)));
                    tandem_array_push(out, rec);
                }
            }
        }
        off += (size_t)rdlen;
    }
    return out;
}

// ---- the dns namespace ---------------------------------------------------
//
// dns.lookup turns a name into every address the resolver knows for it, and
// dns.reverse turns an address back into names. Both run on the worker pool,
// as the MX/TXT/SRV lookups above do: a resolver can spend seconds on one
// query, and the event loop keeps running while it does. The blocking form
// waits for the same job the promise form returns, so each query is written
// once.

#define DNS_MAX_ANSWERS 32

typedef struct {
    char *query;
    bool reverse;
    Value promise;
    int refs;
    int rc;                     // 0, or the getaddrinfo/getnameinfo code
    int count;
    bool finished;              // the callback ran, so the fields above are set
    char *found[DNS_MAX_ANSWERS];
} HostJob;

static void host_job_release(HostJob *r) {
    if (--r->refs > 0) return;
    for (int i = 0; i < r->count; i++) free(r->found[i]);
    free(r->query);
    free(r);
}

static void host_job_lookup(HostJob *r) {
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int rc = getaddrinfo(r->query, NULL, &hints, &res);
    if (rc != 0) {
        r->rc = rc;
        return;
    }
    for (struct addrinfo *ai = res; ai && r->count < DNS_MAX_ANSWERS;
         ai = ai->ai_next) {
        char text[INET6_ADDRSTRLEN];
        if (getnameinfo(ai->ai_addr, ai->ai_addrlen, text, sizeof text, NULL, 0,
                        NI_NUMERICHOST) == 0)
            r->found[r->count++] = strdup(text);
    }
    freeaddrinfo(res);
}

static void host_job_reverse(HostJob *r) {
    struct sockaddr_in in4;
    struct sockaddr_in6 in6;
    struct sockaddr *sa = NULL;
    socklen_t len = 0;
    memset(&in4, 0, sizeof in4);
    memset(&in6, 0, sizeof in6);
    if (inet_pton(AF_INET, r->query, &in4.sin_addr) == 1) {
        in4.sin_family = AF_INET;
        sa = (struct sockaddr *)&in4;
        len = sizeof in4;
    } else if (inet_pton(AF_INET6, r->query, &in6.sin6_addr) == 1) {
        in6.sin6_family = AF_INET6;
        sa = (struct sockaddr *)&in6;
        len = sizeof in6;
    } else {
        // Not an address at all: getnameinfo has no way to say that.
        r->rc = EAI_NONAME;
        return;
    }
    char host[NI_MAXHOST];
    int rc = getnameinfo(sa, len, host, sizeof host, NULL, 0, NI_NAMEREQD);
    if (rc != 0) {
        r->rc = rc;
        return;
    }
    r->found[r->count++] = strdup(host);
}

static const char *host_error_name(int rc);

static void host_job_run(void *arg) {
    HostJob *r = (HostJob *)arg;
    // Test hook, as for the record lookups: makes the query slow on purpose
    // so a program can prove it kept running while the resolver worked.
    const char *delay = getenv("TANDEM_TEST_DNS_DELAY_MS");
    if (delay && *delay) {
        long ms = strtol(delay, NULL, 10);
        if (ms > 0) {
            struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
            nanosleep(&ts, NULL);
        }
    }
    if (r->reverse) host_job_reverse(r);
    else host_job_lookup(r);
}

// The failure text both forms report: the resolver's code, the locale's
// description of it, and the name that failed. The code is the part that does
// not change with LANG, so it leads.
static void host_job_message(HostJob *r, const char *what, char *out, size_t cap) {
    snprintf(out, cap, "%s: %s: %s, %.200s", what, host_error_name(r->rc),
             gai_strerror(r->rc), r->query);
}

// Runs on the event-loop thread, so building the array here is what lets the
// promise form resolve with the addresses themselves.
// The order `dns.setDefaultResultOrder` asks for. "verbatim" keeps the
// resolver's own order; the two family orders put one family first and keep the
// resolver's order inside each family, which is what the reference means by them.
static int dns_order = 0; // 0 verbatim, 1 ipv4first, 2 ipv6first

static const char *dns_order_name(void) {
    return dns_order == 1 ? "ipv4first" : dns_order == 2 ? "ipv6first" : "verbatim";
}

static void dns_push_addresses(Value out, char **found, int count) {
    if (dns_order == 0) {
        for (int i = 0; i < count; i++)
            tandem_array_push(out, tandem_str_new(found[i], strlen(found[i])));
        return;
    }
    for (int pass = 0; pass < 2; pass++) {
        bool want_v4 = (dns_order == 1) == (pass == 0);
        for (int i = 0; i < count; i++) {
            bool v4 = strchr(found[i], ':') == NULL;
            if (v4 != want_v4) continue;
            tandem_array_push(out, tandem_str_new(found[i], strlen(found[i])));
        }
    }
}

static void host_job_done(void *arg) {
    HostJob *r = (HostJob *)arg;
    r->finished = true;
    if (r->rc != 0) {
        char message[460];
        host_job_message(r, r->reverse ? "dns.reverse" : "dns.lookup", message,
                         sizeof message);
        tandem_promise_reject(r->promise, tandem_error_new(message));
    } else {
        Value out = tandem_array_new(4);
        dns_push_addresses(out, r->found, r->count);
        tandem_promise_resolve(r->promise, out);
    }
    host_job_release(r);
}

// The name for a resolver failure. The codes are the EAI_* ones, which the
// C library reports as small negative numbers on Linux; naming them keeps the
// error readable across locales, where the text is translated.
static const char *host_error_name(int rc) {
    switch (rc) {
#ifdef EAI_NONAME
        case EAI_NONAME: return "EAI_NONAME";
#endif
#ifdef EAI_AGAIN
        case EAI_AGAIN: return "EAI_AGAIN";
#endif
#ifdef EAI_FAIL
        case EAI_FAIL: return "EAI_FAIL";
#endif
#ifdef EAI_NODATA
        case EAI_NODATA: return "EAI_NODATA";
#endif
#ifdef EAI_MEMORY
        case EAI_MEMORY: return "EAI_MEMORY";
#endif
#ifdef EAI_SYSTEM
        case EAI_SYSTEM: return "EAI_SYSTEM";
#endif
        default: return "EAI_FAIL";
    }
}

static Value dns_query(Value namev, bool reverse, bool as_promise) {
    const char *what = reverse ? "dns.reverse" : "dns.lookup";
    Str *name = str_arg(namev);
    HostJob *r = (HostJob *)calloc(1, sizeof *r);
    if (!r) tandem_panic("out of memory", 0, 0);
    r->query = strdup(name->data);
    if (!r->query) {
        free(r);
        tandem_panic("out of memory", 0, 0);
    }
    r->reverse = reverse;
    r->refs = 2; // this frame and the completion callback
    r->promise = tandem_promise_new();
    TandemPoolJob job = {host_job_run, host_job_done, r, r->promise};
    tandem_pool_submit_wait(TANDEM_POOL_BLOCKING, &job);
    if (as_promise) return r->promise;

    // The promise form resolves with the addresses themselves, so the wait's
    // own result says nothing here; the job records whether it ran.
    Value out = tandem_array_new(4);
    (void)await_job(r->promise);
    if (!r->finished) {
        host_job_release(r);
        net_panic(what, "the resolver did not answer in time");
    }
    if (r->rc != 0) {
        // Reached only if the rejection above did not raise for this caller;
        // the message is the same one the promise form carries.
        char message[460];
        host_job_message(r, what, message, sizeof message);
        host_job_release(r);
        tandem_panic(message, 0, 0);
    }
    dns_push_addresses(out, r->found, r->count);
    host_job_release(r);
    return out;
}

Value tandem_dns_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5) {
    (void)a1;
    (void)a2;
    (void)a3;
    (void)a4;
    (void)a5;
    switch (id) {
        case M_DNS_LOOKUP:
        case M_DNS_LOOKUP_ASYNC:
        case M_DNS_REVERSE:
        case M_DNS_REVERSE_ASYNC:
            if (argc < 1)
                tandem_arity_error(id == M_DNS_REVERSE || id == M_DNS_REVERSE_ASYNC
                                       ? "dns.reverse"
                                       : "dns.lookup",
                                   1, 1, argc, 0, 0);
            return dns_query(a0, id == M_DNS_REVERSE || id == M_DNS_REVERSE_ASYNC,
                             id == M_DNS_LOOKUP_ASYNC || id == M_DNS_REVERSE_ASYNC);
        // The nameservers the system resolver is using, read from the file the
        // resolver itself reads. This runtime resolves through getaddrinfo, so
        // there is no list of its own to answer with and none to set: a
        // `setServers` here could only pretend.
        case M_DNS_GET_SERVERS: {
            Value out = tandem_array_new(4);
            FILE *f = fopen("/etc/resolv.conf", "r");
            if (!f) return out;
            char line[512];
            while (fgets(line, sizeof line, f)) {
                char *p = line;
                while (*p == ' ' || *p == '\t') p++;
                if (strncmp(p, "nameserver", 10) != 0) continue;
                p += 10;
                while (*p == ' ' || *p == '\t') p++;
                size_t len = strcspn(p, " \t\r\n");
                if (len) tandem_array_push(out, tandem_str_new(p, len));
            }
            fclose(f);
            return out;
        }

        case M_DNS_GET_RESULT_ORDER:
            return tandem_str_new(dns_order_name(), strlen(dns_order_name()));

        case M_DNS_SET_RESULT_ORDER: {
            Str *want = str_arg(a0);
            if (!strcmp(want->data, "verbatim")) dns_order = 0;
            else if (!strcmp(want->data, "ipv4first")) dns_order = 1;
            else if (!strcmp(want->data, "ipv6first")) dns_order = 2;
            else {
                // A value the call cannot use is thrown rather than panicked, so a
                // program that reads its order from a configuration file can catch
                // it and keep the default -- the way `crypto.pbkdf2` reports a bad
                // parameter, and unlike a broken type, which ends the program.
                char buf[200];
                snprintf(buf, sizeof buf,
                         "Range error: dns.setDefaultResultOrder expects 'verbatim', "
                         "'ipv4first' or 'ipv6first' but got '%s'",
                         want->data);
                tandem_throw(tandem_error_new(buf));
                return V_UNDEF;
            }
            return V_UNDEF;
        }

        // The service name for an address and port, through getnameinfo -- the
        // same system call `dns.lookup` uses in the other direction. It answers
        // both names at once, so it answers an object; the reference hands them
        // to a callback instead, and this runtime has no callbacks.
        case M_DNS_LOOKUP_SERVICE: {
            Str *addr = str_arg(a0);
            double portd = tandem_to_number(a1, "dns.lookupService port", 0, 0);
            char host[256];
            char service[64];
            struct sockaddr_storage ss;
            socklen_t sslen = 0;
            memset(&ss, 0, sizeof ss);
            if (strchr(addr->data, ':')) {
                struct sockaddr_in6 *a = (struct sockaddr_in6 *)&ss;
                a->sin6_family = AF_INET6;
                a->sin6_port = htons((unsigned short)portd);
                if (inet_pton(AF_INET6, addr->data, &a->sin6_addr) != 1) {
                    tandem_throw(tandem_error_new(
                        "Range error: dns.lookupService: the address is not an IP address"));
                    return V_UNDEF;
                }
                sslen = sizeof *a;
            } else {
                struct sockaddr_in *a = (struct sockaddr_in *)&ss;
                a->sin_family = AF_INET;
                a->sin_port = htons((unsigned short)portd);
                if (inet_pton(AF_INET, addr->data, &a->sin_addr) != 1) {
                    tandem_throw(tandem_error_new(
                        "Range error: dns.lookupService: the address is not an IP address"));
                    return V_UNDEF;
                }
                sslen = sizeof *a;
            }
            host[0] = '\0';
            service[0] = '\0';
            if (getnameinfo((struct sockaddr *)&ss, sslen, host, sizeof host, service,
                            sizeof service, 0) != 0)
                net_panic("dns.lookupService", "the address has no name");
            Value o = tandem_objmap_new();
            tandem_objmap_set(o, "hostname", tandem_str_new(host, strlen(host)));
            tandem_objmap_set(o, "service", tandem_str_new(service, strlen(service)));
            return o;
        }

        default:
            tandem_panic("Type error: unknown dns method", 0, 0);
            return V_UNDEF;
    }
}

// ---- TLS through the system OpenSSL --------------------------------------
//
// HTTPS requests verify the peer certificate against the system trust store
// and check that it matches the host name; servers present a certificate and
// key given as PEM paths. The library is loaded on first use so no build
// dependency is added.

typedef struct {
    void *lib;
    const void *(*client_method)(void);
    const void *(*server_method)(void);
    void *(*ctx_new)(const void *);
    void (*ctx_free)(void *);
    int (*ctx_default_verify_paths)(void *);
    void (*ctx_set_verify)(void *, int, void *);
    uint64_t (*ctx_set_options)(void *, uint64_t); // optional
    int (*ctx_use_certificate_file)(void *, const char *, int);
    int (*ctx_use_private_key_file)(void *, const char *, int);
    int (*ctx_check_private_key)(const void *);
    int (*ssl_accept)(void *);
    int (*ctx_set_cipher_list)(void *, const char *);
    int (*ctx_set_ciphersuites)(void *, const char *);
    int (*ctx_set_alpn_protos)(void *, const unsigned char *, unsigned int);
    void (*ctx_set_alpn_select_cb)(void *,
                                   int (*)(void *, const unsigned char **,
                                           unsigned char *, const unsigned char *,
                                           unsigned int, void *),
                                   void *);
    void (*get0_alpn_selected)(const void *, const unsigned char **, unsigned int *);
    int (*select_next_proto)(unsigned char **, unsigned char *,
                             const unsigned char *, unsigned int,
                             const unsigned char *, int);
    int (*ctx_load_verify_locations)(void *, const char *, const char *);
    void *(*ssl_new)(void *);
    void (*ssl_free)(void *);
    int (*ssl_set_fd)(void *, int);
    long (*ssl_ctrl)(void *, int, long, void *);
    int (*ssl_set1_host)(void *, const char *);
    int (*ssl_connect)(void *);
    int (*ssl_read)(void *, void *, int);
    int (*ssl_write)(void *, const void *, int);
    int (*ssl_get_error)(const void *, int);
    int (*ssl_shutdown)(void *);
    long (*ssl_get_verify_result)(const void *);
    unsigned long (*err_get_error)(void);
    void (*err_error_string_n)(unsigned long, char *, size_t);
} SslApi;

static SslApi ssl;
static bool ssl_tried = false;
static bool ssl_ready = false;

#define SSL_SYM(field, name)                                                  \
    do {                                                                      \
        void *sym = dlsym(ssl.lib, name);                                       \
        if (!sym) {                                                            \
            dlclose(ssl.lib);                                                  \
            ssl.lib = NULL;                                                    \
            return false;                                                      \
        }                                                                      \
        memcpy(&ssl.field, &sym, sizeof sym);                                   \
    } while (0)

static bool ssl_load(void) {
    if (ssl_tried) return ssl_ready;
    ssl_tried = true;
    static const char *const names[] = {
        "libssl.so", "libssl.so.3", "libssl.so.4", "libssl.so.1.1",
#ifdef __APPLE__
        // Prefer the keg-only Homebrew library: the system stub of the
        // same name refuses dlopen from a third-party binary.
        "/opt/homebrew/opt/openssl@3/lib/libssl.3.dylib",
        "/usr/local/opt/openssl@3/lib/libssl.3.dylib",
        "/opt/homebrew/lib/libssl.3.dylib",
        "/usr/local/lib/libssl.3.dylib",
        "libssl.3.dylib", "libssl.dylib",
#endif
        NULL};
    for (int i = 0; names[i]; i++) {
        ssl.lib = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
        if (ssl.lib) break;
    }
    if (!ssl.lib) return ssl_ready = false;

    SSL_SYM(client_method, "TLS_client_method");
    SSL_SYM(server_method, "TLS_server_method");
    SSL_SYM(ctx_new, "SSL_CTX_new");
    SSL_SYM(ctx_free, "SSL_CTX_free");
    SSL_SYM(ctx_default_verify_paths, "SSL_CTX_set_default_verify_paths");
    SSL_SYM(ctx_set_verify, "SSL_CTX_set_verify");
    SSL_SYM(ctx_use_certificate_file, "SSL_CTX_use_certificate_file");
    SSL_SYM(ctx_use_private_key_file, "SSL_CTX_use_PrivateKey_file");
    SSL_SYM(ctx_check_private_key, "SSL_CTX_check_private_key");
    SSL_SYM(ssl_accept, "SSL_accept");
    SSL_SYM(ctx_set_cipher_list, "SSL_CTX_set_cipher_list");
    SSL_SYM(ctx_set_ciphersuites, "SSL_CTX_set_ciphersuites");
    SSL_SYM(ctx_set_alpn_protos, "SSL_CTX_set_alpn_protos");
    SSL_SYM(ctx_set_alpn_select_cb, "SSL_CTX_set_alpn_select_cb");
    SSL_SYM(get0_alpn_selected, "SSL_get0_alpn_selected");
    SSL_SYM(select_next_proto, "SSL_select_next_proto");
    SSL_SYM(ctx_load_verify_locations, "SSL_CTX_load_verify_locations");
    SSL_SYM(ssl_new, "SSL_new");
    SSL_SYM(ssl_free, "SSL_free");
    SSL_SYM(ssl_set_fd, "SSL_set_fd");
    SSL_SYM(ssl_ctrl, "SSL_ctrl");
    SSL_SYM(ssl_set1_host, "SSL_set1_host");
    SSL_SYM(ssl_connect, "SSL_connect");
    SSL_SYM(ssl_read, "SSL_read");
    SSL_SYM(ssl_write, "SSL_write");
    SSL_SYM(ssl_get_error, "SSL_get_error");
    SSL_SYM(ssl_shutdown, "SSL_shutdown");
    SSL_SYM(ssl_get_verify_result, "SSL_get_verify_result");
    SSL_SYM(err_get_error, "ERR_get_error");
    SSL_SYM(err_error_string_n, "ERR_error_string_n");

    // Optional: in OpenSSL 1.1 this was a macro. Tolerating a peer that
    // closes without close_notify is what a client wants when it reads a
    // body until end of stream.
    void *set_options = dlsym(ssl.lib, "SSL_CTX_set_options");
    if (set_options) memcpy(&ssl.ctx_set_options, &set_options, sizeof set_options);

    // OpenSSL writes through plain write(2), which raises SIGPIPE when the
    // peer is gone. Plain sockets use MSG_NOSIGNAL instead; for TLS the
    // signal is ignored once, only in programs that actually use it.
    signal(SIGPIPE, SIG_IGN);
    return ssl_ready = true;
}

#undef SSL_SYM

// Constants from OpenSSL's public headers.
#define SSL_VERIFY_PEER 1
#define SSL_ERROR_WANT_READ 2
#define SSL_ERROR_WANT_WRITE 3
#define SSL_ERROR_SYSCALL 5
#define SSL_ERROR_ZERO_RETURN 6
#define SSL_CTRL_SET_TLSEXT_HOSTNAME 55
#define TLSEXT_NAMETYPE_HOST_NAME 0
#define SSL_OP_IGNORE_UNEXPECTED_EOF ((uint64_t)1 << 7)
#define SSL_VERIFY_FAIL_IF_NO_PEER_CERT 2

static bool alpn_is_h2(void *s) {
    const unsigned char *proto = NULL;
    unsigned int len = 0;
    ssl.get0_alpn_selected(s, &proto, &len);
    return proto && len == 2 && proto[0] == 'h' && proto[1] == '2';
}

// The ALPN protocol the handshake selected, as a Tandem string.
static Value alpn_value(void *s) {
    const unsigned char *proto = NULL;
    unsigned int len = 0;
    ssl.get0_alpn_selected(s, &proto, &len);
    if (!proto) return tandem_str_new("", 0);
    return tandem_str_new((const char *)proto, len);
}

static void tls_fail(const char *what) {
    char detail[256];
    unsigned long e = ssl.err_get_error();
    if (e)
        ssl.err_error_string_n(e, detail, sizeof detail);
    else
        snprintf(detail, sizeof detail, "%s", strerror(errno));
    char msg[400];
    snprintf(msg, sizeof msg, "https %s: %s", what, detail);
    tandem_panic(msg, 0, 0);
}

// ---- per-call options ----------------------------------------------------
//
// One optional object at the end of a call. Every field is optional:
//   redirect     how many redirects to follow (default 5)
//   jar          cookie jar object (see the cookie section)
//   cert, key    client certificate and private key, PEM paths
//   ciphers      TLS 1.2-and-below cipher list
//   ciphersuites TLS 1.3 ciphersuites
//   alpn         protocol names to offer (client) or accept (server)
//   http2        allow HTTP/2 when the server agrees (client)
//   gzip         send Accept-Encoding and inflate gzip bodies (default true)

typedef struct {
    int redirects;
    Value jar; // cookie jar (an object), or V_UNDEF
    const char *cert;
    const char *key;
    const char *ciphers;
    const char *ciphersuites;
    const char *client_ca; // server: CA bundle for client certificates
    Value alpn; // string[], or V_UNDEF
    bool http2;
    bool gzip;
} HttpOptions;

static const char *option_string(Value v, const char *key) {
    if (!is_objmap(v) || !tandem_objmap_has(v, key)) return NULL;
    return str_view(tandem_str_from_value(tandem_objmap_get(v, key, 0, 0)))->data;
}

static HttpOptions http_options(Value v) {
    HttpOptions o;
    memset(&o, 0, sizeof o);
    o.redirects = 5;
    o.jar = V_UNDEF;
    o.alpn = V_UNDEF;
    o.gzip = true;
    if (!is_objmap(v)) return o;
    if (tandem_objmap_has(v, "redirect")) {
        Value r = tandem_objmap_get(v, "redirect", 0, 0);
        if (is_num(r)) o.redirects = to_double(r) < 0 ? 0 : (int)to_double(r);
    }
    if (tandem_objmap_has(v, "jar")) o.jar = tandem_objmap_get(v, "jar", 0, 0);
    o.cert = option_string(v, "cert");
    o.key = option_string(v, "key");
    o.ciphers = option_string(v, "ciphers");
    o.ciphersuites = option_string(v, "ciphersuites");
    o.client_ca = option_string(v, "clientCa");
    if (tandem_objmap_has(v, "alpn")) o.alpn = tandem_objmap_get(v, "alpn", 0, 0);
    if (tandem_objmap_has(v, "http2"))
        o.http2 = tandem_truthy(tandem_objmap_get(v, "http2", 0, 0));
    if (tandem_objmap_has(v, "gzip"))
        o.gzip = tandem_truthy(tandem_objmap_get(v, "gzip", 0, 0));
    return o;
}

// ---- ALPN ---------------------------------------------------------------

// ["h2", "http/1.1"] becomes the wire format: length byte, name, ...
static void alpn_wire(Value protocols, Buf *out) {
    if (!is_arr(protocols)) return;
    Arr *a = as_arr(protocols);
    for (uint32_t i = 0; i < a->len; i++) {
        Str *p = str_view(tandem_str_from_value(a->data[i]));
        unsigned char n = (unsigned char)(p->len > 255 ? 255 : p->len);
        buf_add(out, &n, 1);
        buf_add(out, p->data, n);
    }
}

// Server callback: the first server protocol the client also offers wins.
static int alpn_select(void *ssl_ptr, const unsigned char **out,
                       unsigned char *outlen, const unsigned char *in,
                       unsigned int inlen, void *arg) {
    (void)ssl_ptr;
    const Buf *server = (const Buf *)arg;
    unsigned char *chosen = NULL;
    if (ssl.select_next_proto(&chosen, outlen, (const unsigned char *)server->data,
                              (unsigned int)server->len, in, (int)inlen) != 1)
        return 3; // SSL_TLSEXT_ERR_NOACK: no overlap, continue without ALPN
    *out = chosen;
    return 0; // SSL_TLSEXT_ERR_OK
}

static void tls_configure(void *ctx, HttpOptions *opts) {
    if (!opts) return;
    if (opts->ciphers && ssl.ctx_set_cipher_list(ctx, opts->ciphers) != 1)
        tls_fail("no usable cipher in the configured list");
    if (opts->ciphersuites &&
        ssl.ctx_set_ciphersuites(ctx, opts->ciphersuites) != 1)
        tls_fail("no usable TLS 1.3 ciphersuite in the configured list");
}

// Client TLS contexts are expensive to build and immutable once configured,
// so identical options share one. The cache is capped; evicting a context is
// safe because every SSL object holds its own reference.
typedef struct TlsCtx {
    char *key;
    void *ctx;
    struct TlsCtx *next;
} TlsCtx;

static TlsCtx *tls_ctxs = NULL;
static int tls_ctx_count = 0;
#define TLS_CTX_MAX 8

static void *tls_client_ctx(HttpOptions *opts, const Buf *alpn) {
    Buf key;
    buf_init(&key);
    buf_printf(&key, "%s|%s|%s|%s|",
               opts && opts->cert ? opts->cert : "",
               opts && opts->key ? opts->key : "",
               opts && opts->ciphers ? opts->ciphers : "",
               opts && opts->ciphersuites ? opts->ciphersuites : "");
    if (alpn->len) buf_add(&key, alpn->data, alpn->len);
    for (TlsCtx *c = tls_ctxs; c; c = c->next) {
        if (strcmp(c->key, key.data ? key.data : "") == 0) {
            buf_free(&key);
            return c->ctx;
        }
    }

    void *ctx = ssl.ctx_new(ssl.client_method());
    if (!ctx) tls_fail("cannot create a TLS context");
    ssl.ctx_default_verify_paths(ctx);
    ssl.ctx_set_verify(ctx, SSL_VERIFY_PEER, NULL);
    if (ssl.ctx_set_options)
        ssl.ctx_set_options(ctx, SSL_OP_IGNORE_UNEXPECTED_EOF);
    tls_configure(ctx, opts);
    if (opts && opts->cert) {
        if (!opts->key) {
            ssl.ctx_free(ctx);
            tandem_panic("tls: a client certificate needs a private key", 0, 0);
        }
        if (ssl.ctx_use_certificate_file(ctx, opts->cert, 1 /* PEM */) != 1 ||
            ssl.ctx_use_private_key_file(ctx, opts->key, 1 /* PEM */) != 1 ||
            ssl.ctx_check_private_key(ctx) != 1) {
            ssl.ctx_free(ctx);
            tls_fail("cannot load the client certificate and key");
        }
    }
    if (alpn->len &&
        ssl.ctx_set_alpn_protos(ctx, (const unsigned char *)alpn->data,
                               (unsigned int)alpn->len) != 0) {
        ssl.ctx_free(ctx);
        tls_fail("cannot set the ALPN protocols");
    }

    if (tls_ctx_count >= TLS_CTX_MAX) {
        // Evict the oldest entry; live SSL objects keep their own reference.
        TlsCtx **link = &tls_ctxs;
        while ((*link)->next) link = &(*link)->next;
        TlsCtx *old = *link;
        *link = NULL;
        ssl.ctx_free(old->ctx);
        free(old->key);
        free(old);
        tls_ctx_count--;
    }
    TlsCtx *c = (TlsCtx *)malloc(sizeof *c);
    if (!c) tandem_panic("out of memory", 0, 0);
    c->key = key.data ? strdup(key.data) : strdup("");
    if (!c->key) tandem_panic("out of memory", 0, 0);
    c->ctx = ctx;
    c->next = tls_ctxs;
    tls_ctxs = c;
    tls_ctx_count++;
    buf_free(&key);
    return ctx;
}

static void *tls_open(int fd, const char *host, HttpOptions *opts) {
    if (!ssl_load())
        tandem_panic("https: the system OpenSSL library is not available", 0, 0);
    Buf alpn;
    buf_init(&alpn);
    if (opts && is_arr(opts->alpn)) alpn_wire(opts->alpn, &alpn);
    void *ctx = tls_client_ctx(opts, &alpn);
    void *s = ssl.ssl_new(ctx);
    if (!s) tls_fail("cannot create a TLS connection");
    ssl.ssl_set_fd(s, fd);
    ssl.ssl_ctrl(s, SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_HOST_NAME,
                 (void *)host);
    ssl.ssl_set1_host(s, host);

    for (;;) {
        int r = ssl.ssl_connect(s);
        if (r == 1) break;
        int err = ssl.ssl_get_error(s, r);
        if (err == SSL_ERROR_WANT_READ) {
            wait_io(fd, TANDEM_WAIT_READ);
        } else if (err == SSL_ERROR_WANT_WRITE) {
            wait_io(fd, TANDEM_WAIT_WRITE);
        } else if (err == SSL_ERROR_SYSCALL && errno == EINTR) {
            continue;
        } else {
            tls_fail("handshake failed");
        }
    }
    if (ssl.ssl_get_verify_result(s) != 0)
        tandem_panic("https: the server certificate could not be verified", 0, 0);
    buf_free(&alpn);
    return s;
}

// Server side: complete a handshake on a connection that was just accepted,
// presenting the certificate and key read from PEM files.
static void *tls_accept(int fd, const char *cert, const char *key,
                       HttpOptions *opts) {
    if (!ssl_load())
        tandem_panic("https: the system OpenSSL library is not available", 0, 0);
    void *ctx = ssl.ctx_new(ssl.server_method());
    if (!ctx) tls_fail("cannot create a TLS context");
    if (ssl.ctx_use_certificate_file(ctx, cert, 1 /* PEM */) != 1) {
        ssl.ctx_free(ctx);
        tls_fail("cannot load the certificate");
    }
    if (ssl.ctx_use_private_key_file(ctx, key, 1 /* PEM */) != 1) {
        ssl.ctx_free(ctx);
        tls_fail("cannot load the private key");
    }
    if (ssl.ctx_check_private_key(ctx) != 1) {
        ssl.ctx_free(ctx);
        tls_fail("the certificate and the private key do not match");
    }
    tls_configure(ctx, opts);
    if (opts && opts->client_ca) {
        if (ssl.ctx_load_verify_locations(ctx, opts->client_ca, NULL) != 1) {
            ssl.ctx_free(ctx);
            tls_fail("cannot load the client CA file");
        }
        ssl.ctx_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT,
                           NULL);
    }
    Buf alpn;
    buf_init(&alpn);
    if (opts && is_arr(opts->alpn)) {
        alpn_wire(opts->alpn, &alpn);
        if (alpn.len) ssl.ctx_set_alpn_select_cb(ctx, alpn_select, &alpn);
    }
    void *s = ssl.ssl_new(ctx);
    ssl.ctx_free(ctx); // the SSL object holds its own reference
    if (!s) tls_fail("cannot create a TLS connection");
    ssl.ssl_set_fd(s, fd);

    for (;;) {
        int r = ssl.ssl_accept(s);
        if (r == 1) break;
        int err = ssl.ssl_get_error(s, r);
        if (err == SSL_ERROR_WANT_READ) {
            if (!wait_io_ms(fd, TANDEM_WAIT_READ)) goto failed;
        } else if (err == SSL_ERROR_WANT_WRITE) {
            if (!wait_io_ms(fd, TANDEM_WAIT_WRITE)) goto failed;
        } else if (err == SSL_ERROR_SYSCALL && errno == EINTR) {
            continue;
        } else {
            goto failed;
        }
    }
    buf_free(&alpn);
    return s;

failed:
    // A peer that sends nothing or speaks the wrong protocol is one dead
    // connection, not a reason to stop the server.
    ssl.ssl_free(s);
    buf_free(&alpn);
    return NULL;
}

// ---- connection ---------------------------------------------------------

typedef struct {
    int fd;
    void *ssl; // SSL *, or NULL for plain HTTP
} Conn;

static long conn_read(Conn *c, char *buf, size_t want) {
    if (!c->ssl) return tcp_recv(c->fd, buf, want);
    for (;;) {
        int r = ssl.ssl_read(c->ssl, buf, (int)(want > INT_MAX ? INT_MAX : want));
        if (r > 0) return r;
        int err = ssl.ssl_get_error(c->ssl, r);
        if (err == SSL_ERROR_WANT_READ) {
            if (!wait_io_ms(c->fd, TANDEM_WAIT_READ)) {
                if (timeout_explicit(c->fd)) net_panic("net", "operation timed out");
                return 0;
            }
        } else if (err == SSL_ERROR_WANT_WRITE) {
            if (!wait_io_ms(c->fd, TANDEM_WAIT_WRITE)) {
                if (timeout_explicit(c->fd)) net_panic("net", "operation timed out");
                return 0;
            }
        } else if (err == SSL_ERROR_ZERO_RETURN) {
            return 0;
        } else if (err == SSL_ERROR_SYSCALL && errno == EINTR) {
            continue;
        } else if (err == SSL_ERROR_SYSCALL && (r == 0 || dead_connection(errno))) {
            return 0; // peer closed or reset
        } else {
            tls_fail("read failed");
        }
    }
}

static void conn_write_all(Conn *c, const char *data, size_t len) {
    if (!c->ssl) {
        tcp_send_all(c->fd, data, len);
        return;
    }
    size_t off = 0;
    while (off < len) {
        int r = ssl.ssl_write(c->ssl, data + off,
                             (int)(len - off > INT_MAX ? INT_MAX : len - off));
        if (r > 0) {
            off += (size_t)r;
            continue;
        }
        int err = ssl.ssl_get_error(c->ssl, r);
        if (err == SSL_ERROR_WANT_READ) {
            if (!wait_io_ms(c->fd, TANDEM_WAIT_READ)) {
                if (timeout_explicit(c->fd)) net_panic("net", "operation timed out");
                return;
            }
        } else if (err == SSL_ERROR_WANT_WRITE) {
            if (!wait_io_ms(c->fd, TANDEM_WAIT_WRITE)) {
                if (timeout_explicit(c->fd)) net_panic("net", "operation timed out");
                return;
            }
        } else if (err == SSL_ERROR_SYSCALL && errno == EINTR) {
            continue;
        } else if (soft_io || (err == SSL_ERROR_SYSCALL && dead_connection(errno))) {
            return;
        } else {
            tls_fail("write failed");
        }
    }
}

static void conn_close(Conn *c) {
    if (c->ssl) {
        ssl.ssl_shutdown(c->ssl);
        ssl.ssl_free(c->ssl);
        c->ssl = NULL;
    }
    if (c->fd >= 0) {
        timeout_forget(c->fd);
        close(c->fd);
        c->fd = -1;
    }
}

// ---- buffered reader ----------------------------------------------------

typedef struct {
    Conn *conn;
    Buf buf;
    size_t pos;
} Reader;

static bool reader_fill(Reader *r) {
    char tmp[8192];
    long n = conn_read(r->conn, tmp, sizeof tmp);
    if (n <= 0) return false;
    if (r->pos > 0) {
        memmove(r->buf.data, r->buf.data + r->pos, r->buf.len - r->pos);
        r->buf.len -= r->pos;
        if (r->buf.data) r->buf.data[r->buf.len] = 0;
        r->pos = 0;
    }
    buf_add(&r->buf, tmp, (size_t)n);
    return true;
}

// Limits for untrusted HTTP/1 input: one line, the whole header block, and
// the body. Generous for real traffic, bounded for a hostile peer.
#define HTTP_MAX_LINE (64u * 1024)
#define HTTP_MAX_HEAD (256u * 1024)
#define HTTP_MAX_BODY (64u * 1024 * 1024)

// Reads one line, without the trailing CR LF. False at end of stream or when
// the line outgrows the limit (the caller then closes the connection).
static bool reader_line(Reader *r, Buf *line) {
    for (;;) {
        char *start = r->buf.data ? r->buf.data + r->pos : NULL;
        size_t have = r->buf.len - r->pos;
        char *nl = start ? memchr(start, '\n', have) : NULL;
        if (nl) {
            size_t n = (size_t)(nl - start);
            if (line->len + n > HTTP_MAX_LINE) return false;
            if (n > 0 && start[n - 1] == '\r') n--;
            buf_add(line, start, n);
            r->pos += (size_t)(nl - start) + 1;
            return true;
        }
        // The line is only copied out once its newline is found, so count
        // what is buffered but not consumed yet as well.
        if (line->len + (r->buf.len - r->pos) > HTTP_MAX_LINE) return false;
        if (!reader_fill(r)) return false;
    }
}

static bool reader_exact(Reader *r, size_t n, Buf *out) {
    while (n > 0) {
        if (r->pos == r->buf.len && !reader_fill(r)) return false;
        size_t take = r->buf.len - r->pos;
        if (take > n) take = n;
        buf_add(out, r->buf.data + r->pos, take);
        r->pos += take;
        n -= take;
    }
    return true;
}

static void reader_all(Reader *r, Buf *out) {
    while (r->pos < r->buf.len) {
        buf_add(out, r->buf.data + r->pos, r->buf.len - r->pos);
        r->pos = r->buf.len;
    }
    char tmp[8192];
    for (;;) {
        long n = conn_read(r->conn, tmp, sizeof tmp);
        if (n <= 0) break;
        if (out->len + (size_t)n > HTTP_MAX_BODY)
            tandem_panic("http: body too large", 0, 0);
        buf_add(out, tmp, (size_t)n);
    }
}

static void reader_free(Reader *r) {
    buf_free(&r->buf);
    r->pos = 0;
}

// ---- URL parsing --------------------------------------------------------

typedef struct {
    bool tls;
    char host[256];
    int port;
    char *path; // request target: path plus query
} Url;

static bool parse_url(const char *url, Url *u) {
    memset(u, 0, sizeof *u);
    const char *scheme_end = strstr(url, "://");
    if (!scheme_end) return false;
    size_t scheme_len = (size_t)(scheme_end - url);
    if ((scheme_len == 4 && strncmp(url, "http", 4) == 0) ||
        (scheme_len == 2 && strncmp(url, "ws", 2) == 0)) {
        u->tls = false;
    } else if ((scheme_len == 5 && strncmp(url, "https", 5) == 0) ||
               (scheme_len == 3 && strncmp(url, "wss", 3) == 0)) {
        u->tls = true;
    } else {
        return false;
    }
    const char *p = scheme_end + 3;
    const char *authority_end = p + strcspn(p, "/?#");
    const char *userinfo = memchr(p, '@', (size_t)(authority_end - p));
    if (userinfo) p = userinfo + 1; // credentials are ignored

    const char *host_start = p, *host_end;
    if (p < authority_end && *p == '[') {
        host_start = p + 1;
        const char *close = memchr(host_start, ']', (size_t)(authority_end - host_start));
        if (!close) return false;
        host_end = close;
        p = close + 1;
    } else {
        const char *colon = memchr(p, ':', (size_t)(authority_end - p));
        host_end = colon ? colon : authority_end;
        p = host_end;
    }
    size_t hlen = (size_t)(host_end - host_start);
    if (hlen == 0 || hlen >= sizeof u->host) return false;
    memcpy(u->host, host_start, hlen);
    u->host[hlen] = 0;

    u->port = u->tls ? 443 : 80;
    if (p < authority_end && *p == ':') {
        p++;
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (end != authority_end || v < 1 || v > 65535) return false;
        u->port = (int)v;
    }
    const char *path = authority_end;
    size_t n = path[0] ? strcspn(path, "#") : 0;
    bool query_only = n > 0 && path[0] == '?';
    u->path = (char *)malloc(n + (query_only ? 2 : 1));
    if (!u->path) return false;
    size_t off = 0;
    if (n == 0 || query_only) u->path[off++] = '/';
    memcpy(u->path + off, path, n);
    u->path[off + n] = 0;
    return true;
}

// Resolves a Location value against an absolute URL (RFC 3986, the cases
// that occur in practice) and returns a malloc'd absolute URL. Dot segments
// are left for the server to normalise.
static char *url_join(const char *base, const char *location) {
    if (strstr(location, "://")) return strdup(location);

    const char *scheme_end = strstr(base, "://");
    if (!scheme_end) return strdup(location);
    const char *authority = scheme_end + 3;
    const char *path = authority + strcspn(authority, "/?#");
    size_t origin_len = (size_t)(path - base);

    Buf out;
    buf_init(&out);
    if (location[0] == '/' && location[1] == '/') {
        buf_add(&out, base, (size_t)(scheme_end - base) + 1); // "scheme:"
    } else if (location[0] == '/') {
        buf_add(&out, base, origin_len);
    } else {
        buf_add(&out, base, origin_len);
        size_t path_len = strcspn(path, "?#");
        if (location[0] == '?' || location[0] == '#') {
            buf_add(&out, path, path_len);
        } else {
            size_t dir_len = path_len;
            while (dir_len > 0 && path[dir_len - 1] != '/') dir_len--;
            buf_add(&out, path, dir_len);
        }
    }
    buf_str(&out, location);
    return out.data ? out.data : strdup(location);
}

// Header names are tokens (RFC 9110 section 5.6.2) and header values may carry
// field-content only: no CR, LF, NUL or other control character. Both checks are
// the reference's, down to the message it throws, so a program validating input
// before building a request gets the same answer from both.

static bool header_token_char(unsigned char c) {
    if (isalnum(c)) return true;
    return c != 0 && strchr("!#$%&'*+-.^_`|~", (int)c) != NULL;
}

// The question `validateHeaderName` raises for and `isValidHeaderName` answers:
// a non-empty run of HTTP token characters.
static bool header_name_is_valid(Str *name) {
    bool ok = name->len > 0;
    for (size_t i = 0; ok && i < name->len; i++)
        ok = header_token_char((unsigned char)name->data[i]);
    return ok;
}

static void check_header_name(Str *name) {
    bool ok = header_name_is_valid(name);
    if (!ok) {
        char quoted[400];
        snprintf(quoted, sizeof quoted, "%.*s", (int)(name->len > 380 ? 380 : name->len),
                 name->data);
        char msg[512];
        snprintf(msg, sizeof msg, "TypeError: Header name must be a valid HTTP token [\"%s\"]",
                 quoted);
        tandem_throw(tandem_error_new(msg));
    }
}

// A header value carries field-content: HTAB, visible ASCII and opaque bytes
// above 0x7f, and no CR, LF, NUL or other control character. A number is a
// value the reference accepts too, and anything else it refuses as a value.
// A value is field-content: HTAB, visible ASCII and opaque bytes above 0x7f, and
// no CR, LF, NUL or other control character. A number is a value the reference
// accepts too, and anything else it refuses as a value. This is the question both
// spellings ask, so the predicate and the throwing validator cannot drift.
static bool header_value_is_valid(Value value) {
    if (is_num(value)) return true;
    if (!is_str(value)) return false;
    Str *s = str_view(value);
    for (size_t i = 0; i < s->len; i++) {
        unsigned char c = (unsigned char)s->data[i];
        if (c == '\t' || (c >= 0x20 && c != 0x7f)) continue;
        return false;
    }
    return true;
}

static void check_header_value(Str *name, Value value) {
    if (header_value_is_valid(value)) return;
    char msg[512];
    // Two sentences, because the two refusals are different mistakes: a value
    // that is not text at all, and text carrying a character a header cannot.
    if (!is_str(value) && !is_num(value))
        snprintf(msg, sizeof msg, "TypeError: Invalid value for header \"%s\"",
                 name->data);
    else
        snprintf(msg, sizeof msg,
                 "TypeError: Invalid character in header content [\"%s\"]",
                 name->data);
    tandem_throw(tandem_error_new(msg));
}

// A date a message may carry, in the one format a sender writes (RFC 9110
// section 5.6.7's IMF-fixdate). The month and day names are spelled here rather
// than through strftime, whose %a and %b follow the locale and would write a
// header no other machine can read.
static void format_http_date(double ms, char out[32]) {
    static const char *const days[] = {"Sun", "Mon", "Tue", "Wed", "Thu",
                                       "Fri", "Sat"};
    static const char *const months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    time_t secs = (time_t)floor(ms / 1000.0);
    struct tm tm;
    if (!gmtime_r(&secs, &tm)) {
        snprintf(out, 32, "Thu, 01 Jan 1970 00:00:00 GMT");
        return;
    }
    snprintf(out, 32, "%s, %02d %s %04d %02d:%02d:%02d GMT",
             days[tm.tm_wday % 7], tm.tm_mday, months[tm.tm_mon % 12],
             tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec);
}

// The inverse: an IMF-fixdate back to milliseconds since the epoch. Anything
// that is not that form, or carries a day or month name the format does not
// have, is NaN — the answer the reference's date parser gives for text it
// cannot read.
static double parse_http_date(const char *text) {
    static const char *const months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    int day = 0, year = 0, hour = 0, min = 0, sec = 0;
    char weekday[8] = {0}, mon[8] = {0}, zone[8] = {0};
    int fields = sscanf(text, "%7[A-Za-z], %2d %7[A-Za-z] %4d %2d:%2d:%2d %7s",
                        weekday, &day, mon, &year, &hour, &min, &sec, zone);
    if (fields != 8 || strcmp(zone, "GMT") != 0) return NAN;
    int month = -1;
    for (int i = 0; i < 12; i++)
        if (strcmp(mon, months[i]) == 0) month = i;
    if (month < 0 || day < 1 || day > 31 || year < 1970) return NAN;
    if (hour > 23 || min > 59 || sec > 60) return NAN;
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    tm.tm_year = year - 1900;
    tm.tm_mon = month;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = min;
    tm.tm_sec = sec;
    time_t when = timegm(&tm);
    if (when == (time_t)-1) return NAN;
    // timegm accepts a day past the end of the month and rolls over; the
    // weekday field is the cheapest way to refuse that instead.
    struct tm back;
    if (!gmtime_r(&when, &back) || back.tm_mday != day || back.tm_mon != month)
        return NAN;
    return (double)when * 1000.0;
}

// A Cookie header is a list of name=value pairs separated by semicolons. The
// pairs go into one object: a name that appears twice keeps its first value,
// which is what a browser sends and what the reference's parsers keep, and a
// part with no '=' is not a pair and is skipped.
static Value parse_cookie_header(Str *header) {
    Value out = tandem_objmap_new();
    const char *p = header->data;
    while (*p) {
        while (*p == ';' || *p == ' ' || *p == '\t') p++;
        if (!*p) break;
        const char *end = strchr(p, ';');
        if (!end) end = p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(end - p));
        if (eq) {
            const char *name_end = eq;
            while (name_end > p && (name_end[-1] == ' ' || name_end[-1] == '\t'))
                name_end--;
            if (name_end > p) {
                char *name = (char *)malloc((size_t)(name_end - p) + 1);
                if (!name) tandem_panic("out of memory", 0, 0);
                memcpy(name, p, (size_t)(name_end - p));
                name[name_end - p] = 0;
                if (!tandem_objmap_has(out, name)) {
                    const char *value = eq + 1;
                    while (*value == ' ' || *value == '\t') value++;
                    const char *value_end = end;
                    while (value_end > value &&
                           (value_end[-1] == ' ' || value_end[-1] == '\t'))
                        value_end--;
                    tandem_objmap_set(out, name,
                                      tandem_str_new(value, (size_t)(value_end - value)));
                }
                free(name);
            }
        }
        p = *end ? end + 1 : end;
    }
    return out;
}

// Field names are case-insensitive (RFC 9110 section 5.1), and a header object
// keeps the case the sender used, so a lookup by the name a program knows asks
// the object, not the table.
static Value header_get(Value headers, Str *name) {
    if (!is_objmap(headers)) return V_UNDEF;
    ObjMap *m = (ObjMap *)to_ptr(headers);
    for (uint32_t i = 0; i < m->len; i++)
        if (strcasecmp(m->keys[i], name->data) == 0)
            return tandem_str_from_value(m->vals[i]);
    return V_UNDEF;
}

// A Set-Cookie header carries one cookie and its attributes. The object keeps
// the fields the header actually named: an attribute that was not sent is
// absent (undefined), so `cookie.secure === true` is the test, and `expires`
// stays the text the header carried — http.parseDateHeader reads it.
static Value parse_set_cookie_header(Str *header) {
    Value out = tandem_objmap_new();
    const char *p = header->data;
    bool first = true;
    while (*p) {
        while (*p == ';' || *p == ' ' || *p == '\t') p++;
        if (!*p) break;
        const char *end = strchr(p, ';');
        if (!end) end = p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(end - p));
        const char *name_end = eq ? eq : end;
        while (name_end > p && (name_end[-1] == ' ' || name_end[-1] == '\t'))
            name_end--;
        char *name = (char *)malloc((size_t)(name_end - p) + 1);
        if (!name) tandem_panic("out of memory", 0, 0);
        memcpy(name, p, (size_t)(name_end - p));
        name[name_end - p] = 0;
        if (eq) {
            const char *value = eq + 1;
            while (*value == ' ' || *value == '\t') value++;
            const char *value_end = end;
            while (value_end > value &&
                   (value_end[-1] == ' ' || value_end[-1] == '\t'))
                value_end--;
            size_t value_len = (size_t)(value_end - value);
            if (first) {
                tandem_objmap_set(out, "name", tandem_str_new(name, strlen(name)));
                tandem_objmap_set(out, "value", tandem_str_new(value, value_len));
                first = false;
            } else if (strcasecmp(name, "path") == 0 ||
                       strcasecmp(name, "domain") == 0 ||
                       strcasecmp(name, "expires") == 0 ||
                       strcasecmp(name, "samesite") == 0) {
                const char *key = strcasecmp(name, "path") == 0 ? "path"
                                 : strcasecmp(name, "domain") == 0 ? "domain"
                                 : strcasecmp(name, "expires") == 0 ? "expires"
                                 : "sameSite";
                tandem_objmap_set(out, key, tandem_str_new(value, value_len));
            } else if (strcasecmp(name, "max-age") == 0) {
                tandem_objmap_set(out, "maxAge", from_double(strtod(value, NULL)));
            } else if (strcasecmp(name, "secure") == 0) {
                tandem_objmap_set(out, "secure", V_TRUE);
            } else if (strcasecmp(name, "httponly") == 0) {
                tandem_objmap_set(out, "httpOnly", V_TRUE);
            } else {
                tandem_objmap_set(out, name, tandem_str_new(value, value_len));
            }
        } else if (first) {
            // A Set-Cookie with no '=' is a malformed one; the name is all it
            // has and the value is empty.
            tandem_objmap_set(out, "name", tandem_str_new(name, strlen(name)));
            tandem_objmap_set(out, "value", tandem_str_new("", 0));
            first = false;
        } else if (strcasecmp(name, "secure") == 0) {
            tandem_objmap_set(out, "secure", V_TRUE);
        } else if (strcasecmp(name, "httponly") == 0) {
            tandem_objmap_set(out, "httpOnly", V_TRUE);
        }
        free(name);
        p = *end ? end + 1 : end;
    }
    return out;
}

// ---- HTTP messages ------------------------------------------------------

static bool header_has(Value headers, const char *name) {
    if (!is_objmap(headers)) return false;
    ObjMap *m = (ObjMap *)to_ptr(headers);
    for (uint32_t i = 0; i < m->len; i++)
        if (strcasecmp(m->keys[i], name) == 0) return true;
    return false;
}

static const char *objmap_string(Value obj, const char *key) {
    if (!tandem_objmap_has(obj, key)) return NULL;
    Value v = tandem_objmap_get(obj, key, 0, 0);
    return is_str(v) ? str_view(v)->data : NULL;
}

static void write_headers(Buf *out, Value headers, bool keep_framing) {
    if (!is_objmap(headers)) return;
    ObjMap *m = (ObjMap *)to_ptr(headers);
    for (uint32_t i = 0; i < m->len; i++) {
        if (!keep_framing && (strcasecmp(m->keys[i], "content-length") == 0 ||
                              strcasecmp(m->keys[i], "connection") == 0 ||
                              strcasecmp(m->keys[i], "transfer-encoding") == 0))
            continue;
        Value hv = tandem_str_from_value(m->vals[i]);
        buf_printf(out, "%s: %s\r\n", m->keys[i], str_view(hv)->data);
    }
}

// The reason phrase a status line carries, for the codes the reference's
// STATUS_CODES table names and with its text. A code outside the table has no
// phrase: the server writes an empty one, and http.statusText answers undefined.
typedef struct {
    int code;
    const char *text;
} StatusReason;

static const StatusReason status_reasons[] = {
    {100, "Continue"},
    {101, "Switching Protocols"},
    {102, "Processing"},
    {103, "Early Hints"},
    {200, "OK"},
    {201, "Created"},
    {202, "Accepted"},
    {203, "Non-Authoritative Information"},
    {204, "No Content"},
    {205, "Reset Content"},
    {206, "Partial Content"},
    {207, "Multi-Status"},
    {208, "Already Reported"},
    {226, "IM Used"},
    {300, "Multiple Choices"},
    {301, "Moved Permanently"},
    {302, "Found"},
    {303, "See Other"},
    {304, "Not Modified"},
    {305, "Use Proxy"},
    {307, "Temporary Redirect"},
    {308, "Permanent Redirect"},
    {400, "Bad Request"},
    {401, "Unauthorized"},
    {402, "Payment Required"},
    {403, "Forbidden"},
    {404, "Not Found"},
    {405, "Method Not Allowed"},
    {406, "Not Acceptable"},
    {407, "Proxy Authentication Required"},
    {408, "Request Timeout"},
    {409, "Conflict"},
    {410, "Gone"},
    {411, "Length Required"},
    {412, "Precondition Failed"},
    {413, "Payload Too Large"},
    {414, "URI Too Long"},
    {415, "Unsupported Media Type"},
    {416, "Range Not Satisfiable"},
    {417, "Expectation Failed"},
    {418, "I'm a Teapot"},
    {421, "Misdirected Request"},
    {422, "Unprocessable Entity"},
    {423, "Locked"},
    {424, "Failed Dependency"},
    {425, "Too Early"},
    {426, "Upgrade Required"},
    {428, "Precondition Required"},
    {429, "Too Many Requests"},
    {431, "Request Header Fields Too Large"},
    {451, "Unavailable For Legal Reasons"},
    {500, "Internal Server Error"},
    {501, "Not Implemented"},
    {502, "Bad Gateway"},
    {503, "Service Unavailable"},
    {504, "Gateway Timeout"},
    {505, "HTTP Version Not Supported"},
    {506, "Variant Also Negotiates"},
    {507, "Insufficient Storage"},
    {508, "Loop Detected"},
    {509, "Bandwidth Limit Exceeded"},
    {510, "Not Extended"},
    {511, "Network Authentication Required"},
};

static const char *status_reason(int status) {
    for (size_t i = 0; i < sizeof status_reasons / sizeof status_reasons[0]; i++)
        if (status_reasons[i].code == status) return status_reasons[i].text;
    return NULL;
}

static const char *status_text(int status) {
    const char *text = status_reason(status);
    return text ? text : "";
}

// Decodes a chunked body (with its trailer section) into `out`.
static void read_chunked(Reader *r, Buf *out) {
    for (;;) {
        Buf size_line;
        buf_init(&size_line);
        if (!reader_line(r, &size_line)) {
            buf_free(&size_line);
            tandem_panic("http: truncated chunked body", 0, 0);
        }
        unsigned long size = strtoul(size_line.data ? size_line.data : "", NULL, 16);
        buf_free(&size_line);
        if (size == 0) {
            for (;;) {
                Buf trailer;
                buf_init(&trailer);
                bool ok = reader_line(r, &trailer);
                size_t n = trailer.len;
                buf_free(&trailer);
                if (!ok || n == 0) break;
            }
            return;
        }
        if (size > HTTP_MAX_BODY || out->len > HTTP_MAX_BODY - size)
            tandem_panic("http: body too large", 0, 0);
        if (!reader_exact(r, size, out))
            tandem_panic("http: truncated chunked body", 0, 0);
        Buf crlf;
        buf_init(&crlf);
        reader_line(r, &crlf); // the CRLF after each chunk
        buf_free(&crlf);
    }
}

// Reads a start line plus the header block. Header names are lower-cased and
// repeated headers are joined with ", " (like most HTTP tools). Returns false
// at end of stream; `headers` is set only on success.
static bool read_head(Reader *r, Buf *first, Value *headers) {
    if (!reader_line(r, first)) return false;
    size_t total = first->len;
    int nheaders = 0;
    Value map = tandem_objmap_new();
    for (;;) {
        Buf h;
        buf_init(&h);
        if (!reader_line(r, &h)) {
            buf_free(&h);
            return false;
        }
        total += h.len;
        if (total > HTTP_MAX_HEAD || ++nheaders > 1000) {
            buf_free(&h);
            return false;
        }
        if (h.len == 0) {
            buf_free(&h);
            *headers = map;
            return true;
        }
        char *colon = strchr(h.data, ':');
        if (colon) {
            *colon = 0;
            char *name = h.data;
            char *value = colon + 1;
            while (*value == ' ' || *value == '\t') value++;
            char *end = value + strlen(value);
            while (end > value && (end[-1] == ' ' || end[-1] == '\t')) end--;
            *end = 0;
            for (char *p = name; *p; p++) *p = (char)tolower((unsigned char)*p);
            if (tandem_objmap_has(map, name)) {
                // Repeated headers are comma-joined, except Set-Cookie: its
                // values contain commas (Expires) and are newline-joined.
                const char *sep = strcmp(name, "set-cookie") == 0 ? "\n" : ", ";
                Value old = tandem_objmap_get(map, name, 0, 0);
                Value joined = tandem_str_concat(old, tandem_str_new(sep, strlen(sep)));
                joined = tandem_str_concat(
                    joined, tandem_str_new(value, strlen(value)));
                tandem_objmap_set(map, name, joined);
            } else {
                tandem_objmap_set(map, name,
                                  tandem_str_new(value, strlen(value)));
            }
        }
        buf_free(&h);
    }
}

// Reads a response (skipping 1xx interim responses) from a connection.
static Value read_response(Conn *conn, const char *method, bool soft_eof) {
    Reader r = {conn, {NULL, 0, 0}, 0};
    for (;;) {
        Buf line;
        buf_init(&line);
        Value headers = V_UNDEF;
        if (!read_head(&r, &line, &headers)) {
            buf_free(&line);
            reader_free(&r);
            // A pooled connection may have been closed while idle.
            if (soft_eof) return V_UNDEF;
            tandem_panic("http: the server closed the connection without a response",
                         0, 0);
        }
        int status = 0;
        char version[16] = "";
        if (sscanf(line.data ? line.data : "", "%15s %d", version, &status) != 2 ||
            strncmp(version, "HTTP/", 5) != 0) {
            buf_free(&line);
            buf_free(&r.buf);
            tandem_panic("http: malformed response status line", 0, 0);
        }
        const char *text = line.data ? strchr(line.data, ' ') : NULL;
        text = text ? strchr(text + 1, ' ') : NULL;
        text = text ? text + 1 : "";
        Value status_text_v = tandem_str_new(text, strlen(text));
        buf_free(&line);

        if (status >= 100 && status < 200 && status != 101) continue; // interim

        Buf body;
        buf_init(&body);
        const char *te = objmap_string(headers, "transfer-encoding");
        const char *cl = objmap_string(headers, "content-length");
        bool bodiless = strcmp(method, "HEAD") == 0 || status == 204 ||
                        status == 304 || status == 101;
        if (bodiless) {
            // No body follows, whatever the headers claim.
        } else if (te && strstr(te, "chunked")) {
            read_chunked(&r, &body);
        } else if (cl) {
            size_t want = (size_t)strtoull(cl, NULL, 10);
            if (want > HTTP_MAX_BODY) tandem_panic("http: body too large", 0, 0);
            if (!reader_exact(&r, want, &body))
                tandem_panic("http: truncated response body", 0, 0);
        } else {
            reader_all(&r, &body);
        }

        Value result = tandem_objmap_new();
        tandem_objmap_set(result, "status", from_double((double)status));
        tandem_objmap_set(result, "statusText", status_text_v);
        tandem_objmap_set(result, "headers", headers);
        tandem_objmap_set(result, "body",
                          tandem_str_new(body.data ? body.data : "", body.len));
        buf_free(&body);
        reader_free(&r);
        return result;
    }
}

// ---- idle keep-alive connections ----------------------------------------
//
// Plain HTTP connections whose response was framed and keep-alive are kept
// for the next request to the same origin, one per origin and capped. TLS
// connections are not pooled yet (their sessions benefit from the context
// cache instead); the liveness peek below is only valid for plaintext.

typedef struct IdleConn {
    Conn conn;
    char *origin;
    struct IdleConn *next;
} IdleConn;

static IdleConn *idle_conns = NULL;
static int idle_count = 0;
#define HTTP_MAX_IDLE 8

static void origin_of(const Url *u, char *out, size_t cap) {
    snprintf(out, cap, "%s://%s:%d", u->tls ? "https" : "http", u->host, u->port);
}

// True when the peer has not closed. Unexpected buffered data is left for the
// response reader.
static bool conn_peek_alive(Conn *c) {
    char b;
    ssize_t n = recv(c->fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
    if (n == 0) return false;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return true;
    if (n < 0) return false;
    return true;
}

static Conn pool_take(const char *origin) {
    IdleConn **link = &idle_conns;
    while (*link) {
        IdleConn *e = *link;
        if (strcmp(e->origin, origin) == 0) {
            *link = e->next;
            idle_count--;
            Conn out = e->conn;
            free(e->origin);
            free(e);
            if (!conn_peek_alive(&out)) {
                conn_close(&out);
                return (Conn){-1, NULL};
            }
            return out;
        }
        link = &e->next;
    }
    return (Conn){-1, NULL};
}

static void pool_put(const char *origin, Conn conn) {
    for (IdleConn **link = &idle_conns; *link; link = &(*link)->next) {
        if (strcmp((*link)->origin, origin) != 0) continue;
        IdleConn *old = *link;
        *link = old->next;
        conn_close(&old->conn);
        free(old->origin);
        free(old);
        idle_count--;
        break;
    }
    if (idle_count >= HTTP_MAX_IDLE) {
        IdleConn **tail = &idle_conns;
        while ((*tail)->next) tail = &(*tail)->next;
        IdleConn *old = *tail;
        *tail = NULL;
        conn_close(&old->conn);
        free(old->origin);
        free(old);
        idle_count--;
    }
    IdleConn *e = (IdleConn *)malloc(sizeof *e);
    if (!e) {
        conn_close(&conn);
        return;
    }
    e->origin = strdup(origin);
    if (!e->origin) {
        free(e);
        conn_close(&conn);
        return;
    }
    e->conn = conn;
    e->next = idle_conns;
    idle_conns = e;
    idle_count++;
}

// A response leaves the connection reusable when it is framed and the peer
// did not ask to close.
static bool response_reusable(Value response, const char *method) {
    if (!is_objmap(response) || !tandem_objmap_has(response, "headers"))
        return false;
    Value headers = tandem_objmap_get(response, "headers", 0, 0);
    const char *conn_hdr = objmap_string(headers, "connection");
    if (conn_hdr && strcasestr(conn_hdr, "close")) return false;
    if (conn_hdr && strcasestr(conn_hdr, "keep-alive")) return true;
    if (strcmp(method, "HEAD") == 0) return true;
    if (tandem_objmap_has(headers, "content-length")) return true;
    const char *te = objmap_string(headers, "transfer-encoding");
    return te && strstr(te, "chunked");
}

// ---- cookies ------------------------------------------------------------
//
// A jar is an ordinary object the caller owns: each entry is keyed by
// name@domain/path and holds { name, value, domain, path, expires, secure,
// httpOnly }, so it can be inspected or serialised with JSON like anything
// else. The runtime reads and writes it around each request.

static double wall_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static bool domain_matches(const char *host, const char *domain) {
    size_t h = strlen(host), d = strlen(domain);
    if (d == 0 || h < d) return false;
    if (strcasecmp(host + h - d, domain) != 0) return false;
    return h == d || host[h - d - 1] == '.';
}

static bool path_matches(const char *path, const char *prefix) {
    size_t p = strlen(path), c = strlen(prefix);
    if (c == 0 || p < c || strncmp(path, prefix, c) != 0) return false;
    return p == c || prefix[c - 1] == '/' || path[c] == '/';
}

// Copies [start, end) trimmed into out; false when it does not fit. A cookie
// field that is too long is rejected, not silently truncated.
static bool attr_value(const char *start, const char *end, char *out, size_t cap) {
    while (start < end && (*start == ' ' || *start == '\t')) start++;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
    size_t n = (size_t)(end - start);
    if (n >= cap) return false;
    memcpy(out, start, n);
    out[n] = 0;
    return true;
}

// RFC 6265 default-path: the directory of the request path, "/" when none.
static void cookie_default_path(const char *req, char *out, size_t cap) {
    if (!req || req[0] != '/') {
        snprintf(out, cap, "/");
        return;
    }
    const char *last = strrchr(req, '/');
    if (!last || last == req) {
        snprintf(out, cap, "/");
        return;
    }
    size_t n = (size_t)(last - req);
    if (n >= cap) n = cap - 1;
    memcpy(out, req, n);
    out[n] = 0;
}

// A tiny subset of the public suffix list: a Domain attribute that is a TLD
// or a common second-level suffix is rejected. The real list is data we do not
// ship; this covers the common cases conservatively.
static bool public_suffix(const char *domain) {
    const char *dot = strchr(domain, '.');
    if (!dot) return true; // a bare TLD
    static const char *const known[] = {
        "co.uk", "org.uk", "ac.uk", "gov.uk", "com.au", "net.au", "org.au",
        "co.jp", "co.nz", "com.br", "com.cn", "com.mx", "co.in", "co.za",
        "com.tr", "com.sg", "co.kr", "com.ar", "com.pl", "co.il", NULL};
    for (int i = 0; known[i]; i++)
        if (strcasecmp(domain, known[i]) == 0) return true;
    // A country-code TLD directly under a common second-level label.
    const char *tld = dot + 1;
    if (strlen(tld) == 2 && !strchr(tld, '.')) {
        static const char *const common[] = {
            "co", "com", "net", "org", "gov", "ac", "edu", "ne", "or", "go",
            "mil", "sch", NULL};
        size_t n = (size_t)(dot - domain);
        for (int i = 0; common[i]; i++)
            if (strlen(common[i]) == n && strncasecmp(domain, common[i], n) == 0)
                return true;
    }
    return false;
}

static void jar_store(Value jar, const char *host, const char *req_path,
                      bool tls, const char *set_cookie) {
    const char *semi = strchr(set_cookie, ';');
    const char *pair_end = semi ? semi : set_cookie + strlen(set_cookie);
    const char *eq = memchr(set_cookie, '=', (size_t)(pair_end - set_cookie));
    if (!eq) return;
    char name[256], value[8192];
    if (!attr_value(set_cookie, eq, name, sizeof name) ||
        !attr_value(eq + 1, pair_end, value, sizeof value))
        return;
    if (!name[0]) return;

    char domain[256];
    snprintf(domain, sizeof domain, "%s", host);
    char path[512] = "";
    double expires = 0;
    bool secure = false, http_only = false, has_domain = false;
    for (const char *p = semi; p && *p;) {
        p++; // skip ';'
        const char *end = strchr(p, ';');
        if (!end) end = p + strlen(p);
        const char *eq2 = memchr(p, '=', (size_t)(end - p));
        char attr[512], aval[1024];
        if (eq2) {
            if (!attr_value(p, eq2, attr, sizeof attr) ||
                !attr_value(eq2 + 1, end, aval, sizeof aval))
                return;
        } else {
            if (!attr_value(p, end, attr, sizeof attr)) return;
            aval[0] = 0;
        }
        if (strcasecmp(attr, "domain") == 0 && aval[0]) {
            const char *d = aval;
            while (*d == '.') d++;
            if (strlen(d) >= sizeof domain) return;
            snprintf(domain, sizeof domain, "%s", d);
            has_domain = true;
        } else if (strcasecmp(attr, "path") == 0 && aval[0] == '/') {
            if (strlen(aval) >= sizeof path) return;
            snprintf(path, sizeof path, "%s", aval);
        } else if (strcasecmp(attr, "max-age") == 0) {
            expires = wall_now_ms() + (double)strtoll(aval, NULL, 10) * 1000.0;
        } else if (strcasecmp(attr, "expires") == 0 && expires == 0) {
            struct tm tm;
            memset(&tm, 0, sizeof tm);
            if (strptime(aval, "%a, %d %b %Y %H:%M:%S", &tm))
                expires = (double)timegm(&tm) * 1000.0;
        } else if (strcasecmp(attr, "secure") == 0) {
            secure = true;
        } else if (strcasecmp(attr, "httponly") == 0) {
            http_only = true;
        }
        p = end;
    }
    if (path[0] == 0) cookie_default_path(req_path, path, sizeof path);
    // A server may only set cookies for its own domain, and never for a
    // public suffix it merely sits under.
    if (!domain_matches(host, domain)) return;
    if (has_domain && public_suffix(domain)) return;
    // A Secure cookie must not be created over plaintext.
    if (secure && !tls) return;

    // An expired cookie stays in the jar but is never sent again, which is
    // how a deletion (Max-Age=0) works without a delete operation.
    char key[1024];
    snprintf(key, sizeof key, "%s@%s%s", name, domain, path);
    Value cookie = tandem_objmap_new();
    tandem_objmap_set(cookie, "name", tandem_str_new(name, strlen(name)));
    tandem_objmap_set(cookie, "value", tandem_str_new(value, strlen(value)));
    tandem_objmap_set(cookie, "domain", tandem_str_new(domain, strlen(domain)));
    tandem_objmap_set(cookie, "path", tandem_str_new(path, strlen(path)));
    tandem_objmap_set(cookie, "expires", from_double(expires));
    tandem_objmap_set(cookie, "secure", secure ? V_TRUE : V_FALSE);
    tandem_objmap_set(cookie, "httpOnly", http_only ? V_TRUE : V_FALSE);
    tandem_objmap_set(cookie, "hostOnly", has_domain ? V_FALSE : V_TRUE);
    tandem_objmap_set(jar, key, cookie);
}

// Builds "name=value; name=value" for the cookies that apply to a request.
static void jar_cookie_value(Value jar, const char *host, const char *path,
                             bool tls, Buf *cookies) {
    if (!is_objmap(jar)) return;
    ObjMap *m = (ObjMap *)to_ptr(jar);
    double now = wall_now_ms();
    for (uint32_t i = 0; i < m->len; i++) {
        Value c = m->vals[i];
        if (!is_objmap(c)) continue;
        const char *domain = objmap_string(c, "domain");
        const char *cpath = objmap_string(c, "path");
        const char *name = objmap_string(c, "name");
        const char *value = objmap_string(c, "value");
        if (!domain || !cpath || !name) continue;
        double expires = 0;
        if (tandem_objmap_has(c, "expires")) {
            Value e = tandem_objmap_get(c, "expires", 0, 0);
            if (is_num(e)) expires = to_double(e);
        }
        if (expires != 0 && expires <= now) continue;
        bool host_only = tandem_objmap_has(c, "hostOnly") &&
                         tandem_truthy(tandem_objmap_get(c, "hostOnly", 0, 0));
        bool matches = host_only ? strcasecmp(host, domain) == 0
                                 : domain_matches(host, domain);
        if (!matches || !path_matches(path, cpath)) continue;
        if (tandem_objmap_has(c, "secure") &&
            tandem_truthy(tandem_objmap_get(c, "secure", 0, 0)) && !tls)
            continue;
        if (cookies->len) buf_str(cookies, "; ");
        buf_printf(cookies, "%s=%s", name, value ? value : "");
    }
}

static void jar_cookie_header(Buf *req, Value jar, const char *host,
                              const char *path, bool tls) {
    Buf cookies;
    buf_init(&cookies);
    jar_cookie_value(jar, host, path, tls, &cookies);
    if (cookies.len) buf_printf(req, "Cookie: %s\r\n", cookies.data);
    buf_free(&cookies);
}

// Inflates a gzip response body in place and marks the encoding as identity.
static void decode_gzip(Value response) {
    if (!is_objmap(response) || !tandem_objmap_has(response, "headers") ||
        !tandem_objmap_has(response, "body"))
        return;
    Value headers_map = tandem_objmap_get(response, "headers", 0, 0);
    const char *encoding = objmap_string(headers_map, "content-encoding");
    if (!encoding || !strcasestr(encoding, "gzip")) return;
    Str *body = str_view(tandem_objmap_get(response, "body", 0, 0));
    unsigned char *plain = NULL;
    size_t plain_len = 0;
    if (!tandem_gzip_inflate((const unsigned char *)body->data, body->len, &plain,
                             &plain_len))
        tandem_panic("http: cannot decode the gzip response body", 0, 0);
    Value decoded = tandem_str_new((const char *)plain, plain_len);
    free(plain);
    tandem_objmap_set(response, "body", decoded);
    tandem_objmap_set(headers_map, "content-encoding",
                      tandem_str_new("identity", 8));
}

static Value h2_request(Conn *conn, const char *method, const char *host,
                        const char *path, Value headers, Value body,
                        HttpOptions *opts);
static Value h2_serve_connection(Conn *conn, Value handler);

// Stores every Set-Cookie line of a response in the jar.
static void jar_take_response(Value jar, const char *host, const char *req_path,
                              bool tls, Value response) {
    if (!is_objmap(jar) || !is_objmap(response)) return;
    if (!tandem_objmap_has(response, "headers")) return;
    Value headers = tandem_objmap_get(response, "headers", 0, 0);
    const char *set_cookie = objmap_string(headers, "set-cookie");
    if (!set_cookie) return;
    char *copy = strdup(set_cookie);
    if (!copy) return;
    for (char *line = strtok(copy, "\n"); line; line = strtok(NULL, "\n"))
        jar_store(jar, host, req_path, tls, line);
    free(copy);
}

// One request/response exchange over a fresh connection.
static Value http_exchange(const char *method, const char *url, Value headers,
                           Value body, HttpOptions *opts) {
    Url u;
    if (!parse_url(url, &u))
        tandem_panic("http: malformed URL (expected http:// or https://host/path)",
                     0, 0);

    // Plain HTTP connections are pooled; a TLS session gets a cached context
    // but is not reused yet.
    char origin[512] = "";
    bool can_pool = !u.tls;
    Conn conn = {-1, NULL};
    bool pooled = false;
    if (can_pool) {
        origin_of(&u, origin, sizeof origin);
        conn = pool_take(origin);
        pooled = conn.fd >= 0;
    }
    if (!pooled) {
        conn.fd = tcp_connect(u.host, u.port, "http");
        conn.ssl = NULL;
        if (u.tls) conn.ssl = tls_open(conn.fd, u.host, opts);
    }

    if (conn.ssl && opts->http2 && alpn_is_h2(conn.ssl)) {
        Value response =
            h2_request(&conn, method, u.host, u.path, headers, body, opts);
        if (opts->gzip) decode_gzip(response);
        jar_take_response(opts->jar, u.host, u.path, u.tls, response);
        conn_close(&conn);
        free(u.path);
        return response;
    }

    Buf req;
    buf_init(&req);
    buf_printf(&req, "%s %s HTTP/1.1\r\n", method, u.path);
    if (!header_has(headers, "host")) {
        buf_printf(&req, "Host: %s", u.host);
        if (u.port != (u.tls ? 443 : 80)) buf_printf(&req, ":%d", u.port);
        buf_str(&req, "\r\n");
    }
    write_headers(&req, headers, true);
    if (!header_has(headers, "cookie"))
        jar_cookie_header(&req, opts->jar, u.host, u.path, u.tls);
    if (!header_has(headers, "user-agent"))
        buf_str(&req, "User-Agent: tandem\r\n");
    if (!header_has(headers, "accept")) buf_str(&req, "Accept: */*\r\n");
    if (opts->gzip && !header_has(headers, "accept-encoding"))
        buf_str(&req, "Accept-Encoding: gzip\r\n");
    if (!header_has(headers, "connection"))
        buf_str(&req, can_pool ? "Connection: keep-alive\r\n"
                               : "Connection: close\r\n");
    Value text = V_UNDEF;
    if (body != V_UNDEF && body != V_NULL) text = tandem_str_from_value(body);
    bool sends_body = strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0 &&
                      strcmp(method, "DELETE") != 0 && strcmp(method, "OPTIONS") != 0;
    if (text != V_UNDEF && !header_has(headers, "content-length"))
        buf_printf(&req, "Content-Length: %u\r\n", str_view(text)->len);
    else if (text == V_UNDEF && sends_body &&
             !header_has(headers, "content-length"))
        buf_str(&req, "Content-Length: 0\r\n");
    buf_str(&req, "\r\n");
    if (text != V_UNDEF) buf_add(&req, str_view(text)->data, str_view(text)->len);

    conn_write_all(&conn, req.data ? req.data : "", req.len);
    Value response = read_response(&conn, method, pooled);
    if (pooled && response == V_UNDEF) {
        // The idle connection died before the request: retry once, fresh.
        conn_close(&conn);
        conn.fd = tcp_connect(u.host, u.port, "http");
        conn.ssl = NULL;
        conn_write_all(&conn, req.data ? req.data : "", req.len);
        response = read_response(&conn, method, false);
    }
    buf_free(&req);
    if (opts->gzip) decode_gzip(response);
    if (conn.ssl) tandem_objmap_set(response, "alpn", alpn_value(conn.ssl));
    jar_take_response(opts->jar, u.host, u.path, u.tls, response);
    if (can_pool && response_reusable(response, method))
        pool_put(origin, conn);
    else
        conn_close(&conn);
    free(u.path);
    return response;
}

// Runs one logical request, following redirects up to the option's limit.
static Value http_request(const char *method, const char *url, Value headers,
                          Value body, Value options) {
    HttpOptions opts = http_options(options);
    char *current = strdup(url);
    if (!current) tandem_panic("out of memory", 0, 0);
    for (;;) {
        Value response = http_exchange(method, current, headers, body, &opts);
        double status = 0;
        const char *location = NULL;
        if (is_objmap(response)) {
            if (tandem_objmap_has(response, "status")) {
                Value s = tandem_objmap_get(response, "status", 0, 0);
                if (is_num(s)) status = to_double(s);
            }
            if (tandem_objmap_has(response, "headers"))
                location = objmap_string(tandem_objmap_get(response, "headers", 0, 0),
                                         "location");
        }
        bool is_redirect = status == 301 || status == 302 || status == 303 ||
                           status == 307 || status == 308;
        if (!is_redirect || !location || !location[0] || opts.redirects <= 0) {
            tandem_objmap_set(response, "url",
                              tandem_str_new(current, strlen(current)));
            free(current);
            return response;
        }

        // The method survives 307/308; a 303 (or a 301/302 that is not
        // GET/HEAD) becomes a GET without a body.
        if (status == 303 || ((status == 301 || status == 302) &&
                              strcmp(method, "GET") != 0 &&
                              strcmp(method, "HEAD") != 0)) {
            method = "GET";
            body = V_UNDEF;
        }

        char *next = url_join(current, location);
        // Credentials must not follow a redirect to another origin.
        if (is_objmap(headers)) {
            Url from, to;
            bool ok_from = parse_url(current, &from);
            bool ok_to = parse_url(next, &to);
            if (ok_from && ok_to &&
                (from.port != to.port || from.tls != to.tls ||
                 strcasecmp(from.host, to.host) != 0)) {
                Value filtered = tandem_objmap_new();
                ObjMap *m = (ObjMap *)to_ptr(headers);
                for (uint32_t i = 0; i < m->len; i++) {
                    if (strcasecmp(m->keys[i], "authorization") == 0 ||
                        strcasecmp(m->keys[i], "cookie") == 0)
                        continue;
                    tandem_objmap_set(filtered, m->keys[i], m->vals[i]);
                }
                headers = filtered;
            }
            if (ok_from) free(from.path);
            if (ok_to) free(to.path);
        }
        free(current);
        current = next;
        opts.redirects--;
    }
}

// ---- HTTP server --------------------------------------------------------

// Reads one request from a connection: {method, path, query, version,
// headers, body}.
static Value read_request(Conn *conn) {
    Reader r = {conn, {NULL, 0, 0}, 0};
    Buf line;
    buf_init(&line);
    Value headers = V_UNDEF;
    if (!read_head(&r, &line, &headers)) {
        buf_free(&line);
        reader_free(&r);
        return V_UNDEF; // the peer connected and left
    }
    char method[32] = "", target[2048] = "", version[16] = "";
    if (sscanf(line.data ? line.data : "", "%31s %2047s %15s", method, target,
               version) != 3) {
        // A malformed request is one dead connection, not a fatal error.
        buf_free(&line);
        reader_free(&r);
        return V_UNDEF;
    }
    buf_free(&line);

    Buf body;
    buf_init(&body);
    const char *expect = objmap_string(headers, "expect");
    if (expect && strcasestr(expect, "100-continue")) {
        static const char cont[] = "HTTP/1.1 100 Continue\r\n\r\n";
        conn_write_all(conn, cont, sizeof cont - 1);
    }
    const char *te = objmap_string(headers, "transfer-encoding");
    const char *cl = objmap_string(headers, "content-length");
    if (te && strstr(te, "chunked")) {
        read_chunked(&r, &body);
    } else if (cl) {
        size_t want = (size_t)strtoull(cl, NULL, 10);
        if (want > HTTP_MAX_BODY) tandem_panic("http: body too large", 0, 0);
        if (!reader_exact(&r, want, &body))
            tandem_panic("http: truncated request body", 0, 0);
    }
    reader_free(&r);

    char *query = strchr(target, '?');
    char *path = target;
    if (query) {
        *query = 0;
        query++;
    }
    Value req = tandem_objmap_new();
    tandem_objmap_set(req, "method", tandem_str_new(method, strlen(method)));
    tandem_objmap_set(req, "path", tandem_str_new(path, strlen(path)));
    tandem_objmap_set(req, "query",
                      tandem_str_new(query ? query : "", query ? strlen(query) : 0));
    tandem_objmap_set(req, "version", tandem_str_new(version, strlen(version)));
    tandem_objmap_set(req, "alpn",
                      conn->ssl ? alpn_value(conn->ssl) : tandem_str_new("", 0));
    tandem_objmap_set(req, "headers", headers);
    tandem_objmap_set(req, "body",
                      tandem_str_new(body.data ? body.data : "", body.len));
    buf_free(&body);
    return req;
}

static int response_status(Value res) {
    if (is_objmap(res) && tandem_objmap_has(res, "status")) {
        Value v = tandem_objmap_get(res, "status", 0, 0);
        if (is_num(v)) return (int)to_double(v);
    }
    return is_str(res) ? 200 : (res == V_UNDEF || res == V_NULL ? 204 : 200);
}

// A body at least this large is worth the gzip frame: below it the header
// overhead and the CPU outweigh the saving.
#define GZIP_MIN_BODY 1024u

// Whether the request's Accept-Encoding admits gzip. `gzip;q=0` is a refusal;
// a bare `*` is not taken as consent, since the runtime only speaks gzip.
static bool accepts_gzip(Value headers) {
    const char *ae = objmap_string(headers, "accept-encoding");
    if (!ae) return false;
    for (const char *p = ae; *p;) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        const char *end = p;
        while (*end && *end != ',') end++;
        if ((size_t)(end - p) >= 4 && strncasecmp(p, "gzip", 4) == 0 &&
            (end - p == 4 || p[4] == ';' || p[4] == ' ' || p[4] == '\t')) {
            bool refused = false;
            for (const char *q = p + 4; q + 1 < end; q++) {
                if ((q[0] == 'q' || q[0] == 'Q') && q[1] == '=') {
                    refused = strtod(q + 2, NULL) <= 0.0;
                    break;
                }
            }
            if (!refused) return true;
        }
        p = end;
    }
    return false;
}

// Writes the handler's return value as a response. A string is a 200 with a
// text body; an object may carry status, headers and body.
static Value write_response(Conn *conn, Value res, Value req) {
    const char *method = objmap_string(req, "method");
    int status = response_status(res);
    Value headers = V_UNDEF;
    Value body = V_UNDEF;
    if (is_objmap(res)) {
        if (tandem_objmap_has(res, "headers"))
            headers = tandem_objmap_get(res, "headers", 0, 0);
        if (tandem_objmap_has(res, "body"))
            body = tandem_objmap_get(res, "body", 0, 0);
    } else if (is_str(res)) {
        body = res;
    }
    if (body == V_UNDEF) body = tandem_str_new("", 0);
    Value text = tandem_str_from_value(body);
    Str *s = str_view(text);

    // Compress a large body for a client that accepts gzip, unless the handler
    // already named an encoding and asked for its own bytes. A body that does
    // not shrink is sent as it is. A HEAD is framed exactly like the GET it
    // describes, encoding and length included, and only the body bytes differ.
    unsigned char *gz = NULL;
    size_t gz_len = 0;
    bool gzipped = false;
    bool head_only = strcmp(method, "HEAD") == 0;
    bool no_body = status == 204 || status == 304;
    Value req_headers = (is_objmap(req) && tandem_objmap_has(req, "headers"))
                            ? tandem_objmap_get(req, "headers", 0, 0)
                            : V_UNDEF;
    if (!no_body && s->len >= GZIP_MIN_BODY &&
        !header_has(headers, "content-encoding") &&
        accepts_gzip(req_headers) &&
        tandem_gzip_deflate((const unsigned char *)s->data, s->len, &gz, &gz_len) &&
        gz_len < s->len)
        gzipped = true;
    else if (gz) {
        free(gz);
        gz = NULL;
    }

    Buf out;
    buf_init(&out);
    buf_printf(&out, "HTTP/1.1 %d %s\r\n", status, status_text(status));
    if (!header_has(headers, "content-type") && s->len > 0)
        buf_str(&out, "Content-Type: text/plain; charset=utf-8\r\n");
    if (gzipped) {
        buf_str(&out, "Content-Encoding: gzip\r\n");
        if (!header_has(headers, "vary")) buf_str(&out, "Vary: Accept-Encoding\r\n");
    }
    write_headers(&out, headers, false);
    // HEAD keeps the length of the body it would have sent; 204 and 304 have
    // no body and no length.
    if (status != 204 && status != 304)
        buf_printf(&out, "Content-Length: %u\r\n",
                   gzipped ? (unsigned)gz_len : s->len);
    buf_str(&out, "Connection: close\r\n\r\n");
    if (!no_body && !head_only) {
        if (gzipped) buf_add(&out, (const char *)gz, gz_len);
        else buf_add(&out, s->data, s->len);
    }
    conn_write_all(conn, out.data ? out.data : "", out.len);
    buf_free(&out);
    free(gz);

    Value reply = tandem_objmap_new();
    tandem_objmap_set(reply, "status", from_double((double)status));
    tandem_objmap_set(reply, "statusText",
                      tandem_str_new(status_text(status), strlen(status_text(status))));
    tandem_objmap_set(reply, "headers",
                      headers == V_UNDEF ? tandem_objmap_new() : headers);
    tandem_objmap_set(reply, "body", text);
    return reply;
}

static Value http_serve_once(int listen_fd, Value handler, const char *cert,
                             const char *key, HttpOptions *opts) {
    int fd = tcp_accept(listen_fd);
    Conn conn = {fd, NULL};
    if (cert) {
        conn.ssl = tls_accept(fd, cert, key, opts);
        if (!conn.ssl) {
            // The peer did not complete a TLS handshake: drop this
            // connection and let the next serveOnce accept again.
            conn_close(&conn);
            return V_UNDEF;
        }
    }
    if (conn.ssl && alpn_is_h2(conn.ssl)) {
        Value reply = h2_serve_connection(&conn, handler);
        conn_close(&conn);
        return reply;
    }
    Value req = read_request(&conn);
    if (req == V_UNDEF) {
        conn_close(&conn);
        return V_UNDEF;
    }
    Value argv[1] = {req};
    Value res = tandem_call(handler, 1, argv, 0, 0);
    if (!tandem_exception_flag) res = tandem_await(res, 0, 0); // async handler
    if (tandem_exception_flag) {
        // The handler threw: close and let the generated code see the flag.
        conn_close(&conn);
        return V_UNDEF;
    }
    Value reply = write_response(&conn, res, req);
    conn_close(&conn);
    return reply;
}

// ---- percent encoding ---------------------------------------------------

static bool url_unreserved(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
}

static Value url_encode(Value v) {
    Str *s = str_arg(v);
    static const char hex[] = "0123456789ABCDEF";
    char *out = (char *)malloc((size_t)s->len * 3 + 1);
    if (!out) tandem_panic("out of memory", 0, 0);
    size_t at = 0;
    for (uint32_t i = 0; i < s->len; i++) {
        unsigned char c = (unsigned char)s->data[i];
        if (url_unreserved(c)) {
            out[at++] = (char)c;
        } else {
            out[at++] = '%';
            out[at++] = hex[c >> 4];
            out[at++] = hex[c & 15];
        }
    }
    Value r = tandem_str_new(out, at);
    free(out);
    return r;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static Value url_decode(Value v) {
    Str *s = str_arg(v);
    char *out = (char *)malloc(s->len + 1);
    if (!out) tandem_panic("out of memory", 0, 0);
    size_t at = 0;
    for (uint32_t i = 0; i < s->len; i++) {
        char c = s->data[i];
        if (c == '%' && i + 2 < s->len) {
            int hi = hex_digit(s->data[i + 1]), lo = hex_digit(s->data[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out[at++] = (char)(hi * 16 + lo);
                i += 2;
                continue;
            }
        }
        out[at++] = c == '+' ? ' ' : c;
    }
    Value r = tandem_str_new(out, at);
    free(out);
    return r;
}

// ---- WebSocket ----------------------------------------------------------
//
// RFC 6455 over the sockets above, ws:// and wss:// alike. A connection is
// identified by its descriptor and owns its buffered reader, so frames that
// arrive in the same read as the handshake are not lost.

typedef struct WsConn {
    Conn conn;
    bool client; // clients mask outgoing frames, servers do not
    bool closed;
    Reader reader;
    Buf message;      // a fragmented message being assembled
    int message_type; // 0 none, 1 text, 2 binary
    bool permessage_deflate; // RFC 7692 negotiated
    bool message_compressed; // current fragmented message has RSV1 set
    struct WsConn *next;
} WsConn;

static WsConn *ws_conns = NULL;

#define WS_MAX_MESSAGE ((size_t)64 << 20)
#define WS_GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

enum {
    WS_CONT = 0x0,
    WS_TEXT = 0x1,
    WS_BINARY = 0x2,
    WS_CLOSE = 0x8,
    WS_PING = 0x9,
    WS_PONG = 0xA,
};

static WsConn *ws_find(int fd) {
    for (WsConn *w = ws_conns; w; w = w->next)
        if (w->conn.fd == fd) return w;
    return NULL;
}

static void ws_register(WsConn *w) {
    // A descriptor can only be one connection; drop any stale state.
    WsConn **link = &ws_conns;
    while (*link && (*link)->conn.fd != w->conn.fd) link = &(*link)->next;
    if (*link) {
        WsConn *old = *link;
        *link = old->next;
        reader_free(&old->reader);
        buf_free(&old->message);
        if (old->conn.ssl) ssl.ssl_free(old->conn.ssl); // the fd is reused
        free(old);
    }
    w->next = ws_conns;
    ws_conns = w;
}

static void ws_free(WsConn *w, bool close_conn) {
    WsConn **link = &ws_conns;
    while (*link && *link != w) link = &(*link)->next;
    if (*link) *link = w->next;
    reader_free(&w->reader);
    buf_free(&w->message);
    if (close_conn) conn_close(&w->conn);
    free(w);
}

static int reader_byte(Reader *r) {
    if (r->pos == r->buf.len && !reader_fill(r)) return -1;
    return (unsigned char)r->buf.data[r->pos++];
}

static void ws_mask_key(unsigned char key[4]) {
    if (!tandem_random_bytes(key, 4))
        for (int i = 0; i < 4; i++) key[i] = (unsigned char)(rand() & 0xFF);
}

// Strict UTF-8: no overlong forms, no surrogates, nothing above U+10FFFF.
static bool utf8_valid(const unsigned char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned char c = s[i++];
        if (c < 0x80) continue;
        int need;
        uint32_t cp, min;
        if ((c & 0xE0) == 0xC0) {
            need = 1; cp = c & 0x1F; min = 0x80;
        } else if ((c & 0xF0) == 0xE0) {
            need = 2; cp = c & 0x0F; min = 0x800;
        } else if ((c & 0xF8) == 0xF0) {
            need = 3; cp = c & 0x07; min = 0x10000;
        } else {
            return false;
        }
        if (i + (size_t)need > n) return false;
        for (int k = 0; k < need; k++) {
            unsigned char d = s[i++];
            if ((d & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (d & 0x3F);
        }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return false;
    }
    return true;
}

// Codes a peer may put on the wire in a close frame (RFC 6455 7.4).
static bool ws_close_code_valid(int code) {
    if (code >= 1000 && code <= 1003) return true;
    if (code >= 1007 && code <= 1011) return true;
    if (code >= 3000 && code <= 4999) return true;
    return false;
}



// RFC 7692: raw DEFLATE with the four-byte sync-flush tail omitted on the
// wire. A receiver that gets a stream without the tail appends it once.
static bool ws_deflate_message(const unsigned char *in, size_t len,
                               unsigned char **out, size_t *out_len) {
    return tandem_deflate_raw(in, len, 6, out, out_len);
}

static bool ws_inflate_message(const unsigned char *in, size_t len,
                               unsigned char **out, size_t *out_len) {
    if (tandem_inflate_raw(in, len, out, out_len)) return true;
    if (len > WS_MAX_MESSAGE) return false;
    unsigned char *with_tail = (unsigned char *)malloc(len + 4);
    if (!with_tail) tandem_panic("out of memory", 0, 0);
    if (len) memcpy(with_tail, in, len);
    with_tail[len] = 0x00;
    with_tail[len + 1] = 0x00;
    with_tail[len + 2] = 0xFF;
    with_tail[len + 3] = 0xFF;
    bool ok = tandem_inflate_raw(with_tail, len + 4, out, out_len);
    free(with_tail);
    return ok;
}

static size_t ws_write_frame_rsv(WsConn *w, int opcode, const char *data, size_t len, bool rsv1) {
    if (w->closed) tandem_panic("ws: the connection is closed", 0, 0);
    unsigned char head[14];
    size_t n = 0;
    head[n++] = (unsigned char)(0x80 | (rsv1 ? 0x40 : 0) | (opcode & 0x0F)); // FIN (+ RSV1)
    bool mask = w->client;
    unsigned char flag = mask ? 0x80 : 0;
    if (len < 126) {
        head[n++] = (unsigned char)(flag | len);
    } else if (len <= 0xFFFF) {
        head[n++] = (unsigned char)(flag | 126);
        head[n++] = (unsigned char)(len >> 8);
        head[n++] = (unsigned char)(len & 0xFF);
    } else {
        head[n++] = (unsigned char)(flag | 127);
        uint64_t v = (uint64_t)len;
        for (int i = 7; i >= 0; i--)
            head[n++] = (unsigned char)((v >> (i * 8)) & 0xFF);
    }
    unsigned char key[4] = {0, 0, 0, 0};
    if (mask) {
        ws_mask_key(key);
        memcpy(head + n, key, 4);
        n += 4;
    }
    conn_write_all(&w->conn, (const char *)head, n);
    if (len) {
        if (!mask) {
            conn_write_all(&w->conn, data, len);
        } else {
            char *tmp = (char *)malloc(len);
            if (!tmp) tandem_panic("out of memory", 0, 0);
            for (size_t i = 0; i < len; i++) tmp[i] = (char)(data[i] ^ key[i & 3]);
            conn_write_all(&w->conn, tmp, len);
            free(tmp);
        }
    }
    return len;
}

static size_t ws_write_frame(WsConn *w, int opcode, const char *data, size_t len) {
    return ws_write_frame_rsv(w, opcode, data, len, false);
}

// Sends a close frame if the connection still looks open; a peer that is
// already gone turns the write into a no-op.
static void ws_begin_close(WsConn *w, int code) {
    if (w->closed) return;
    unsigned char payload[2] = {(unsigned char)(code >> 8),
                                (unsigned char)(code & 0xFF)};
    ws_write_frame(w, WS_CLOSE, (const char *)payload, 2);
    w->closed = true;
}

// Reads one frame. Returns -1 at end of stream, else fills opcode, fin and
// the unmasked payload.
static int ws_read_frame(WsConn *w, int *opcode, bool *fin, bool *rsv1, Buf *payload) {
    int b0 = reader_byte(&w->reader);
    if (b0 < 0) return -1;
    int b1 = reader_byte(&w->reader);
    if (b1 < 0) return -1;
    bool compressed = (b0 & 0x40) != 0;
    if (b0 & 0x30) {
        tandem_throw(tandem_error_new("ws: reserved frame bits are set"));
        return -1;
    }
    *fin = (b0 & 0x80) != 0;
    *opcode = b0 & 0x0F;
    *rsv1 = compressed;
    if (compressed && (!w->permessage_deflate || *opcode == WS_CONT || (*opcode & 0x8))) {
        tandem_throw(tandem_error_new("ws: RSV1 on a frame that cannot be compressed"));
        return -1;
    }
    bool masked = (b1 & 0x80) != 0;
    uint64_t len = (uint64_t)(b1 & 0x7F);
    if (len == 126) {
        int hi = reader_byte(&w->reader), lo = reader_byte(&w->reader);
        if (hi < 0 || lo < 0) return -1;
        len = ((uint64_t)hi << 8) | (uint64_t)lo;
    } else if (len == 127) {
        len = 0;
        for (int i = 0; i < 8; i++) {
            int b = reader_byte(&w->reader);
            if (b < 0) return -1;
            len = (len << 8) | (uint64_t)b;
        }
    }
    if (w->client && masked) {
        tandem_throw(tandem_error_new("ws: the server sent a masked frame"));
        return -1;
    }
    if (!w->client && !masked) {
        tandem_throw(tandem_error_new("ws: the client sent an unmasked frame"));
        return -1;
    }
    bool control = (*opcode & 0x8) != 0;
    if (control && (!*fin || len > 125)) {
        tandem_throw(tandem_error_new("ws: malformed control frame"));
        return -1;
    }
    if (len > WS_MAX_MESSAGE) {
        tandem_throw(tandem_error_new("ws: frame is too large"));
        return -1;
    }
    unsigned char key[4] = {0, 0, 0, 0};
    if (masked) {
        for (int i = 0; i < 4; i++) {
            int b = reader_byte(&w->reader);
            if (b < 0) return -1;
            key[i] = (unsigned char)b;
        }
    }
    payload->len = 0;
    if (!reader_exact(&w->reader, (size_t)len, payload)) return -1;
    if (masked)
        for (size_t i = 0; i < payload->len; i++) payload->data[i] ^= key[i & 3];
    return 0;
}

// Sec-WebSocket-Accept: base64(SHA1(key + GUID)).
static Value ws_accept_for(Value key) {
    Str *k = str_view(tandem_str_from_value(key));
    size_t guid_len = strlen(WS_GUID);
    size_t n = k->len + guid_len;
    char *joined = (char *)malloc(n);
    if (!joined) tandem_panic("out of memory", 0, 0);
    memcpy(joined, k->data, k->len);
    memcpy(joined + k->len, WS_GUID, guid_len);
    uint8_t digest[20];
    tandem_sha1((const uint8_t *)joined, n, digest);
    free(joined);
    char b64[32];
    long len = tandem_base64_encode(digest, sizeof digest, b64, false);
    return tandem_str_new(b64, (size_t)len);
}

static Value ws_connect(Value urlv, Value headers, Value options) {
    HttpOptions opts = http_options(options);
    Str *url = str_arg(urlv);
    Url u;
    if (!parse_url(url->data, &u))
        tandem_panic("ws.connect: malformed URL (expected ws:// or wss://host/path)",
                     0, 0);
    Conn conn = {tcp_connect(u.host, u.port, "ws.connect"), NULL};
    if (u.tls) conn.ssl = tls_open(conn.fd, u.host, &opts);

    uint8_t raw[16];
    if (!tandem_random_bytes(raw, sizeof raw))
        tandem_panic("ws.connect: no secure random source is available", 0, 0);
    char key64[32];
    long key_len = tandem_base64_encode(raw, sizeof raw, key64, false);
    Value key = tandem_str_new(key64, (size_t)key_len);

    Buf req;
    buf_init(&req);
    buf_printf(&req, "GET %s HTTP/1.1\r\n", u.path);
    buf_printf(&req, "Host: %s", u.host);
    if (u.port != (u.tls ? 443 : 80)) buf_printf(&req, ":%d", u.port);
    buf_str(&req, "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n");
    buf_printf(&req, "Sec-WebSocket-Key: %s\r\n", key64);
    buf_str(&req, "Sec-WebSocket-Version: 13\r\n");
    bool offer_deflate = true;
    if (options != V_UNDEF && options != V_NULL) {
        Value pmd = tandem_objmap_get(options, "permessageDeflate", 0, 0);
        if (pmd == V_FALSE) offer_deflate = false;
    }
    if (offer_deflate) {
        buf_str(&req, "Sec-WebSocket-Extensions: permessage-deflate; "
                      "client_no_context_takeover; server_no_context_takeover\r\n");
    }
    write_headers(&req, headers, true);
    buf_str(&req, "\r\n");
    conn_write_all(&conn, req.data ? req.data : "", req.len);
    buf_free(&req);
    free(u.path);

    WsConn *w = (WsConn *)calloc(1, sizeof *w);
    if (!w) tandem_panic("out of memory", 0, 0);
    w->conn = conn;
    w->client = true;
    w->reader.conn = &w->conn;
    buf_init(&w->message);

    Buf line;
    buf_init(&line);
    Value resp_headers = V_UNDEF;
    if (!read_head(&w->reader, &line, &resp_headers))
        tandem_panic("ws.connect: the connection closed during the handshake", 0, 0);
    int status = 0;
    char version[16] = "";
    sscanf(line.data ? line.data : "", "%15s %d", version, &status);
    buf_free(&line);
    if (status != 101)
        tandem_panic("ws.connect: the server did not switch protocols", 0, 0);
    const char *upgrade = objmap_string(resp_headers, "upgrade");
    if (!upgrade || strcasecmp(upgrade, "websocket") != 0)
        tandem_panic("ws.connect: the response is not a WebSocket upgrade", 0, 0);
    const char *got = objmap_string(resp_headers, "sec-websocket-accept");
    const char *want = str_view(ws_accept_for(key))->data;
    if (!got || strcmp(got, want) != 0)
        tandem_panic("ws.connect: invalid Sec-WebSocket-Accept", 0, 0);
    const char *ext = objmap_string(resp_headers, "sec-websocket-extensions");
    if (ext && strcasestr(ext, "permessage-deflate"))
        w->permessage_deflate = true;

    ws_register(w);
    return from_double((double)w->conn.fd);
}

static Value ws_accept(Value fdv, Value certv, Value keyv, Value options) {
    HttpOptions opts = http_options(options);
    int fd = (int)num_arg(fdv, -1);
    if (fd < 0) tandem_panic("ws.accept: expected a socket descriptor", 0, 0);
    Conn conn = {fd, NULL};
    if (certv != V_UNDEF && certv != V_NULL) {
        if (keyv == V_UNDEF || keyv == V_NULL)
            tandem_panic("ws.accept: a certificate needs a private key", 0, 0);
        conn.ssl = tls_accept(fd, str_arg(certv)->data, str_arg(keyv)->data, &opts);
        if (!conn.ssl) {
            conn_close(&conn);
            return V_UNDEF;
        }
    }
    WsConn *w = (WsConn *)calloc(1, sizeof *w);
    if (!w) tandem_panic("out of memory", 0, 0);
    w->conn = conn;
    w->client = false;
    w->reader.conn = &w->conn;
    buf_init(&w->message);

    Buf line;
    buf_init(&line);
    Value req_headers = V_UNDEF;
    bool got_head = read_head(&w->reader, &line, &req_headers);
    char method[32] = "", target[2048] = "", version[16] = "";
    if (got_head)
        sscanf(line.data ? line.data : "", "%31s %2047s %15s", method, target,
               version);
    buf_free(&line);

    const char *upgrade = got_head ? objmap_string(req_headers, "upgrade") : NULL;
    const char *connection = got_head ? objmap_string(req_headers, "connection") : NULL;
    const char *ws_version = got_head ? objmap_string(req_headers, "sec-websocket-version") : NULL;
    const char *key = got_head ? objmap_string(req_headers, "sec-websocket-key") : NULL;
    bool ok = strcmp(method, "GET") == 0 && upgrade &&
              strcasecmp(upgrade, "websocket") == 0 && connection &&
              strcasestr(connection, "upgrade") && ws_version &&
              strcmp(ws_version, "13") == 0 && key && key[0];
    if (!ok) {
        static const char bad[] =
            "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        conn_write_all(&w->conn, bad, sizeof bad - 1);
        reader_free(&w->reader);
        buf_free(&w->message);
        conn_close(&w->conn);
        free(w);
        tandem_panic("ws.accept: not a WebSocket upgrade request", 0, 0);
    }

    const char *extension = got_head ? objmap_string(req_headers, "sec-websocket-extensions") : NULL;
    bool deflate = extension && strcasestr(extension, "permessage-deflate");
    w->permessage_deflate = deflate;
    Value accept = ws_accept_for(tandem_str_new(key, strlen(key)));
    Buf resp;
    buf_init(&resp);
    buf_str(&resp, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n");
    buf_printf(&resp, "Connection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n",
               str_view(accept)->data);
    if (deflate) {
        buf_str(&resp, "Sec-WebSocket-Extensions: permessage-deflate; "
                       "client_no_context_takeover; server_no_context_takeover\r\n");
    }
    buf_str(&resp, "\r\n");
    conn_write_all(&w->conn, resp.data ? resp.data : "", resp.len);
    buf_free(&resp);

    ws_register(w);
    return from_double((double)fd);
}

static Value ws_send(Value fdv, Value data, int opcode) {
    WsConn *w = ws_find((int)num_arg(fdv, -1));
    if (!w) tandem_panic("ws: not a WebSocket connection", 0, 0);
    Str *s = str_arg(data);
    if (w->permessage_deflate && (opcode == WS_TEXT || opcode == WS_BINARY)) {
        unsigned char *packed = NULL;
        size_t packed_len = 0;
        if (!ws_deflate_message((const unsigned char *)(s->data ? s->data : ""),
                                s->len, &packed, &packed_len))
            tandem_panic("ws.send: compression failed", 0, 0);
        size_t wrote = ws_write_frame_rsv(w, opcode, (const char *)packed, packed_len, true);
        free(packed);
        return from_double((double)wrote);
    }
    return from_double((double)ws_write_frame(w, opcode, s->data, s->len));
}

static Value ws_recv(Value fdv, Value maxv) {
    WsConn *w = ws_find((int)num_arg(fdv, -1));
    if (!w) {
        tandem_throw(tandem_error_new("ws.recv: not a WebSocket connection"));
        return V_UNDEF;
    }
    size_t limit = (size_t)num_arg(maxv, (double)WS_MAX_MESSAGE);
    if (limit == 0 || limit > WS_MAX_MESSAGE) limit = WS_MAX_MESSAGE;
    for (;;) {
        if (w->closed) return tandem_str_new("", 0);
        int opcode = 0;
        bool fin = false;
        bool rsv1 = false;
        Buf frame;
        buf_init(&frame);
        if (ws_read_frame(w, &opcode, &fin, &rsv1, &frame) < 0) {
            w->closed = true;
            buf_free(&frame);
            if (tandem_exception_flag) return V_UNDEF;
            return tandem_str_new("", 0);
        }
        if (opcode == WS_PING) {
            ws_write_frame(w, WS_PONG, frame.data, frame.len);
            buf_free(&frame);
            continue;
        }
        if (opcode == WS_PONG) {
            buf_free(&frame);
            continue;
        }
        if (opcode == WS_CLOSE) {
            // Validate the close payload (RFC 6455 7.1.5) and echo the close
            // handshake. A peer that is already gone makes the echo a no-op.
            int code = 1000;
            bool bad = false;
            if (frame.len == 1) {
                bad = true;
            } else if (frame.len >= 2) {
                code = ((unsigned char)frame.data[0] << 8) |
                       (unsigned char)frame.data[1];
                if (!ws_close_code_valid(code))
                    bad = true;
                else if (frame.len > 2 &&
                         !utf8_valid((const unsigned char *)frame.data + 2,
                                     frame.len - 2))
                    bad = true;
            }
            int reply = bad ? 1002 : (frame.len >= 2 ? code : 1000);
            w->closed = false; // let the echo go out
            ws_begin_close(w, reply);
            buf_free(&frame);
            return tandem_str_new("", 0);
        }
        if (opcode == WS_TEXT || opcode == WS_BINARY) {
            if (w->message_type != 0) {
                buf_free(&frame);
                tandem_throw(tandem_error_new("ws: a message started inside a fragmented one"));
                return V_UNDEF;
            }
            w->message_type = opcode;
            w->message.len = 0;
            w->message_compressed = rsv1;
        } else if (opcode == WS_CONT) {
            if (w->message_type == 0) {
                buf_free(&frame);
                tandem_throw(tandem_error_new("ws: unexpected continuation frame"));
                return V_UNDEF;
            }
        } else {
            buf_free(&frame);
            tandem_throw(tandem_error_new("ws: unknown frame opcode"));
            return V_UNDEF;
        }
        buf_add(&w->message, frame.data, frame.len);
        buf_free(&frame);
        if (w->message.len > limit) {
            w->message.len = 0;
            w->message_type = 0;
            w->message_compressed = false;
            tandem_throw(tandem_error_new("ws: message is too large"));
            return V_UNDEF;
        }
        if (!fin) continue;
        if (w->message_compressed) {
            unsigned char *plain = NULL;
            size_t plain_len = 0;
            bool ok = ws_inflate_message(
                (const unsigned char *)(w->message.data ? w->message.data : ""),
                w->message.len, &plain, &plain_len);
            w->message_compressed = false;
            w->message.len = 0;
            if (!ok) {
                w->message_type = 0;
                tandem_throw(tandem_error_new("ws: compressed message could not be inflated"));
                return V_UNDEF;
            }
            if (plain_len) buf_add(&w->message, (const char *)plain, plain_len);
            free(plain);
            if (w->message.len > limit) {
                w->message.len = 0;
                w->message_type = 0;
                tandem_throw(tandem_error_new("ws: message is too large"));
                return V_UNDEF;
            }
        }
        if (w->message_type == WS_TEXT &&
            !utf8_valid((const unsigned char *)w->message.data, w->message.len)) {
            // 1007: the text payload is not valid UTF-8.
            w->closed = false;
            ws_begin_close(w, 1007);
            w->message.len = 0;
            w->message_type = 0;
            w->message_compressed = false;
            return tandem_str_new("", 0);
        }
        Value out = tandem_str_new(w->message.data ? w->message.data : "",
                                   w->message.len);
        w->message.len = 0;
        w->message_type = 0;
        w->message_compressed = false;
        return out;
    }
}

static Value ws_close(Value fdv, int nopts, Value codev, Value reasonv) {
    WsConn *w = ws_find((int)num_arg(fdv, -1));
    if (!w) return V_UNDEF;
    if (!w->closed) {
        unsigned char payload[125];
        size_t n = 0;
        if (nopts >= 1 && is_num(codev)) {
            int code = (int)to_double(codev);
            payload[0] = (unsigned char)(code >> 8);
            payload[1] = (unsigned char)(code & 0xFF);
            n = 2;
            if (nopts >= 2) {
                Str *reason = str_arg(reasonv);
                size_t take = reason->len;
                if (take > sizeof payload - 2) take = sizeof payload - 2;
                memcpy(payload + 2, reason->data, take);
                n += take;
            }
        }
        ws_write_frame(w, WS_CLOSE, (const char *)payload, n);
        w->closed = true;
    }
    ws_free(w, true);
    return V_UNDEF;
}

// ---- HTTP/2 -------------------------------------------------------------
//
// A compact HTTP/2 (RFC 9113) implementation over TLS, negotiated with ALPN
// "h2": one request per connection, which is enough to interoperate with
// real clients and servers. HPACK (RFC 7541) decodes the full header
// compression format - static and dynamic tables, Huffman strings - while
// encoding uses literal fields without indexing, which every peer accepts.

#include "hpack_tables.h"

enum {
    H2_DATA = 0,
    H2_HEADERS = 1,
    H2_PRIORITY = 2,
    H2_RST_STREAM = 3,
    H2_SETTINGS = 4,
    H2_PUSH_PROMISE = 5,
    H2_PING = 6,
    H2_GOAWAY = 7,
    H2_WINDOW_UPDATE = 8,
    H2_CONTINUATION = 9,
};

enum {
    H2_END_STREAM = 0x1,
    H2_ACK = 0x1,
    H2_END_HEADERS = 0x4,
    H2_PADDED = 0x8,
    H2_PRIORITY_FLAG = 0x20,
};

// ---- HPACK Huffman ------------------------------------------------------

static int huff_child[HPACK_HUFF_NODES][2];
static short huff_symbol[HPACK_HUFF_NODES];
static int huff_nodes = 1;
static bool huff_ready = false;

static void huff_build(void) {
    if (huff_ready) return;
    huff_ready = true;
    for (int i = 0; i < HPACK_HUFF_NODES; i++) {
        huff_child[i][0] = huff_child[i][1] = -1;
        huff_symbol[i] = -1;
    }
    for (int sym = 0; sym < HPACK_HUFF_SYMBOLS; sym++) {
        int node = 0;
        int len = HPACK_HUFF_LEN[sym];
        uint32_t code = HPACK_HUFF_CODE[sym];
        for (int k = len - 1; k >= 0; k--) {
            int bit = (int)((code >> k) & 1);
            if (huff_child[node][bit] < 0) {
                huff_child[node][bit] = huff_nodes;
                huff_symbol[huff_nodes] = -1;
                huff_nodes++;
            }
            node = huff_child[node][bit];
        }
        huff_symbol[node] = (short)sym;
    }
}

// MSB-first bit reader for Huffman-coded strings.
typedef struct {
    const unsigned char *data;
    size_t len, pos;
    unsigned bitbuf;
    int bitcnt;
} HBits;

static int hbits(HBits *b, int need) {
    while (b->bitcnt < need) {
        if (b->pos >= b->len) return -1;
        b->bitbuf = (b->bitbuf << 8) | b->data[b->pos++];
        b->bitcnt += 8;
    }
    int v = (int)((b->bitbuf >> (b->bitcnt - need)) & ((1u << need) - 1));
    b->bitcnt -= need;
    return v;
}

static Value huff_string(const unsigned char *data, size_t len) {
    huff_build();
    Buf out;
    buf_init(&out);
    HBits b = {data, len, 0, 0, 0};
    for (;;) {
        // Padding is a prefix of EOS: fewer than eight bits, all ones.
        if (b.pos == b.len && b.bitcnt < 8) {
            unsigned rest = b.bitbuf & ((1u << b.bitcnt) - 1);
            if (rest == ((1u << b.bitcnt) - 1)) break;
        }
        int node = 0;
        while (huff_symbol[node] < 0) {
            int bit = hbits(&b, 1);
            if (bit < 0) {
                buf_free(&out);
                tandem_panic("hpack: truncated Huffman string", 0, 0);
            }
            node = huff_child[node][bit];
            if (node < 0) {
                buf_free(&out);
                tandem_panic("hpack: invalid Huffman string", 0, 0);
            }
        }
        int sym = huff_symbol[node];
        if (sym == 256) {
            buf_free(&out);
            tandem_panic("hpack: EOS inside a Huffman string", 0, 0);
        }
        unsigned char c = (unsigned char)sym;
        buf_add(&out, &c, 1);
    }
    Value v = tandem_str_new(out.data ? out.data : "", out.len);
    buf_free(&out);
    return v;
}

// Encodes with the same Huffman code. The EOS prefix (all ones) pads the
// last byte, and the stream is only used when it is shorter than the bytes.
static void huff_encode(Buf *out, const char *data, size_t len) {
    huff_build();
    uint64_t bits = 0;
    int nbits = 0;
    for (size_t i = 0; i < len; i++) {
        int sym = (unsigned char)data[i];
        int l = HPACK_HUFF_LEN[sym];
        bits = (bits << l) | HPACK_HUFF_CODE[sym];
        nbits += l;
        while (nbits >= 8) {
            unsigned char c = (unsigned char)(bits >> (nbits - 8));
            buf_add(out, &c, 1);
            nbits -= 8;
        }
    }
    if (nbits > 0) {
        unsigned char c = (unsigned char)((bits << (8 - nbits)) |
                                          ((1u << (8 - nbits)) - 1));
        buf_add(out, &c, 1);
    }
}

// ---- HPACK decoder ------------------------------------------------------

// Limits for HTTP/2 input: the HPACK dynamic table we accept (also what we
// advertise), one decoded header list, one header block (HEADERS plus its
// CONTINUATIONs), the largest frame we accept, the streams one session may
// hold, and one stream body.
#define HPACK_MAX_TABLE 4096u
#define H2_MAX_HEADER_LIST (64u * 1024)
#define H2_MAX_HEADER_BLOCK (64u * 1024)
#define H2_MAX_FRAME (16u * 1024)
#define H2_MAX_STREAMS 100
#define H2_MAX_BODY (64u * 1024 * 1024)

typedef struct {
    char *name;
    char *value;
    size_t size;
} HpackEntry;

typedef struct {
    HpackEntry *entries; // newest first
    size_t count, cap;
    size_t size;
    size_t max;
} Hpack;

static void hpack_init(Hpack *hp) {
    memset(hp, 0, sizeof *hp);
    hp->max = HPACK_MAX_TABLE;
}

static void hpack_clear(Hpack *hp) {
    for (size_t i = 0; i < hp->count; i++) {
        free(hp->entries[i].name);
        free(hp->entries[i].value);
    }
    free(hp->entries);
    memset(hp, 0, sizeof *hp);
}

static void hpack_evict(Hpack *hp) {
    if (hp->count == 0) return;
    HpackEntry *e = &hp->entries[--hp->count];
    hp->size -= e->size;
    free(e->name);
    free(e->value);
}

static void hpack_add(Hpack *hp, const char *name, const char *value) {
    size_t size = strlen(name) + strlen(value) + 32;
    if (size > hp->max) return; // an entry larger than the table is not stored
    while (hp->size + size > hp->max && hp->count > 0) hpack_evict(hp);
    if (hp->count == hp->cap) {
        size_t cap = hp->cap ? hp->cap * 2 : 16;
        HpackEntry *grown =
            (HpackEntry *)realloc(hp->entries, cap * sizeof(HpackEntry));
        if (!grown) tandem_panic("out of memory", 0, 0);
        hp->entries = grown;
        hp->cap = cap;
    }
    memmove(hp->entries + 1, hp->entries, hp->count * sizeof(HpackEntry));
    hp->entries[0].name = strdup(name);
    hp->entries[0].value = strdup(value);
    hp->entries[0].size = size;
    hp->count++;
    hp->size += size;
}

// Looks up a header pair by HPACK index (static table first, then dynamic).
static void hpack_pair(Hpack *hp, size_t index, const char **name,
                       const char **value) {
    if (index >= 1 && index <= HPACK_STATIC_COUNT) {
        *name = HPACK_STATIC_NAME[index];
        *value = HPACK_STATIC_VALUE[index];
        return;
    }
    size_t i = index - HPACK_STATIC_COUNT - 1;
    if (i < hp->count) {
        *name = hp->entries[i].name;
        *value = hp->entries[i].value;
        return;
    }
    *name = NULL;
    *value = NULL;
}

static size_t hpack_int(const unsigned char *data, size_t *pos, size_t len,
                        int prefix) {
    if (*pos >= len) tandem_panic("hpack: truncated integer", 0, 0);
    unsigned mask = (1u << prefix) - 1;
    size_t v = data[*pos] & mask;
    (*pos)++;
    if (v < mask) return v;
    int shift = 0;
    for (;;) {
        if (*pos >= len) tandem_panic("hpack: truncated integer", 0, 0);
        unsigned char b = data[(*pos)++];
        v += (size_t)(b & 0x7F) << shift;
        shift += 7;
        if (!(b & 0x80)) return v;
        if (shift > 63) tandem_panic("hpack: integer overflow", 0, 0);
    }
}

static Value hpack_string(const unsigned char *data, size_t *pos, size_t len) {
    if (*pos >= len) tandem_panic("hpack: truncated string", 0, 0);
    bool huff = (data[*pos] & 0x80) != 0;
    size_t n = hpack_int(data, pos, len, 7);
    if (n > len - *pos) tandem_panic("hpack: truncated string", 0, 0);
    Value out = huff ? huff_string(data + *pos, n)
                     : tandem_str_new((const char *)data + *pos, n);
    *pos += n;
    return out;
}

// Adds a header, joining repeats (Set-Cookie with newlines, the rest with
// commas), matching how the HTTP/1 parser stores them.
static void add_header(Value map, const char *name, const char *value) {
    if (tandem_objmap_has(map, name)) {
        const char *sep = strcmp(name, "set-cookie") == 0 ? "\n" : ", ";
        Value old = tandem_objmap_get(map, name, 0, 0);
        Value joined = tandem_str_concat(old, tandem_str_new(sep, strlen(sep)));
        joined = tandem_str_concat(joined, tandem_str_new(value, strlen(value)));
        tandem_objmap_set(map, name, joined);
    } else {
        tandem_objmap_set(map, name, tandem_str_new(value, strlen(value)));
    }
}

static void hpack_decode(Hpack *hp, const unsigned char *data, size_t len,
                         Value out) {
    size_t pos = 0;
    size_t used = 0; // decoded name + value bytes, against the header-list cap
    int fields = 0;  // repeated headers are joined by copying, so cap the count
    while (pos < len) {
        if (++fields > 1000) tandem_panic("http2: too many header fields", 0, 0);
        unsigned char b = data[pos];
        if (b & 0x80) { // indexed header field
            size_t idx = hpack_int(data, &pos, len, 7);
            const char *name, *value;
            hpack_pair(hp, idx, &name, &value);
            if (!name) tandem_panic("hpack: index out of range", 0, 0);
            used += strlen(name) + strlen(value);
            if (used > H2_MAX_HEADER_LIST)
                tandem_panic("http2: header list too large", 0, 0);
            add_header(out, name, value);
        } else if ((b & 0xE0) == 0x20) { // dynamic table size update
            size_t max = hpack_int(data, &pos, len, 5);
            // The peer chooses this size, so clamp it to what we advertised.
            if (max > HPACK_MAX_TABLE) max = HPACK_MAX_TABLE;
            hp->max = max;
            while (hp->size > hp->max) hpack_evict(hp);
        } else {
            bool incremental = (b & 0xC0) == 0x40;
            int prefix = incremental ? 6 : 4;
            size_t idx = hpack_int(data, &pos, len, prefix);
            Value namev, valuev;
            if (idx) {
                const char *name, *value;
                hpack_pair(hp, idx, &name, &value);
                if (!name) tandem_panic("hpack: index out of range", 0, 0);
                namev = tandem_str_new(name, strlen(name));
            } else {
                namev = hpack_string(data, &pos, len);
            }
            valuev = hpack_string(data, &pos, len);
            used += strlen(str_view(namev)->data) + strlen(str_view(valuev)->data);
            if (used > H2_MAX_HEADER_LIST)
                tandem_panic("http2: header list too large", 0, 0);
            add_header(out, str_view(namev)->data, str_view(valuev)->data);
            if (incremental)
                hpack_add(hp, str_view(namev)->data, str_view(valuev)->data);
        }
    }
}

// ---- HPACK encoder (literal without indexing) ---------------------------

static void hpack_put_int(Buf *out, size_t v, int prefix, unsigned char first) {
    unsigned mask = (1u << prefix) - 1;
    unsigned char c;
    if (v < mask) {
        c = (unsigned char)(first | v);
        buf_add(out, &c, 1);
        return;
    }
    c = (unsigned char)(first | mask);
    buf_add(out, &c, 1);
    v -= mask;
    while (v >= 128) {
        c = (unsigned char)((v & 0x7F) | 0x80);
        buf_add(out, &c, 1);
        v >>= 7;
    }
    c = (unsigned char)v;
    buf_add(out, &c, 1);
}

static void hpack_put_string(Buf *out, const char *s, size_t len) {
    Buf huff;
    buf_init(&huff);
    huff_encode(&huff, s, len);
    if (huff.len < len) {
        hpack_put_int(out, huff.len, 7, 0x80); // the H bit
        buf_add(out, huff.data, huff.len);
    } else {
        hpack_put_int(out, len, 7, 0);
        buf_add(out, s, len);
    }
    buf_free(&huff);
}

static void hpack_put(Buf *out, const char *name, const char *value) {
    unsigned char zero = 0; // literal header field without indexing, new name
    buf_add(out, &zero, 1);
    hpack_put_string(out, name, strlen(name));
    hpack_put_string(out, value, strlen(value));
}

// ---- HTTP/2 framing -----------------------------------------------------
//
// A session owns one connection and a table of streams. Frames are read and
// dispatched as they arrive: control frames are handled here, HEADERS and
// DATA are attached to their stream, and a completed message becomes a
// response object (client) or is handed to the request loop (server). Many
// streams share the connection, so responses may complete out of order.

static void h2_write(Conn *c, int type, int flags, uint32_t stream,
                     const char *payload, size_t len) {
    if (len > 0xFFFFFF) tandem_panic("http2: frame is too large", 0, 0);
    unsigned char head[9];
    head[0] = (unsigned char)(len >> 16);
    head[1] = (unsigned char)(len >> 8);
    head[2] = (unsigned char)len;
    head[3] = (unsigned char)type;
    head[4] = (unsigned char)flags;
    head[5] = (unsigned char)(stream >> 24);
    head[6] = (unsigned char)(stream >> 16);
    head[7] = (unsigned char)(stream >> 8);
    head[8] = (unsigned char)stream;
    conn_write_all(c, (const char *)head, 9);
    if (len) conn_write_all(c, payload, len);
}

typedef struct H2Stream {
    uint32_t id;
    int64_t send_window;
    Value headers; // decoded header map
    Buf body;
    bool remote_end;
    bool handled;  // the server already answered it
    Value response; // client: the completed response object
    bool reset;
    struct H2Stream *next;
} H2Stream;

typedef struct {
    Conn *conn;
    Reader reader;
    Hpack decoder;
    H2Stream *streams;
    int64_t send_window; // connection level
    int64_t initial_window;
    uint32_t max_frame;      // what the peer allows us to send
    uint32_t recv_max_frame; // what we advertised, so what we accept
    uint32_t peer_max_streams;
    int nstreams;
    uint32_t next_stream; // client stream ids: 1, 3, 5, ...
    bool client;
    bool closed;
} H2Session;

static void h2_init(H2Session *h, Conn *conn, bool client) {
    memset(h, 0, sizeof *h);
    h->conn = conn;
    h->reader.conn = conn;
    hpack_init(&h->decoder);
    h->send_window = 65535;
    h->initial_window = 65535;
    h->max_frame = 16384;
    h->recv_max_frame = H2_MAX_FRAME;
    h->peer_max_streams = 0xFFFFFFFFu;
    h->next_stream = 1;
    h->client = client;
}

static void h2_free(H2Session *h) {
    hpack_clear(&h->decoder);
    reader_free(&h->reader);
    H2Stream *st = h->streams;
    while (st) {
        H2Stream *next = st->next;
        buf_free(&st->body);
        free(st);
        st = next;
    }
}

static H2Stream *h2_stream_find(H2Session *h, uint32_t id) {
    for (H2Stream *st = h->streams; st; st = st->next)
        if (st->id == id) return st;
    return NULL;
}

static H2Stream *h2_stream_open(H2Session *h, uint32_t id) {
    H2Stream *st = h2_stream_find(h, id);
    if (st) return st;
    st = (H2Stream *)calloc(1, sizeof *st);
    if (!st) tandem_panic("out of memory", 0, 0);
    st->id = id;
    st->send_window = h->initial_window;
    st->headers = tandem_objmap_new();
    st->response = V_UNDEF;
    buf_init(&st->body);
    st->next = h->streams;
    h->streams = st;
    h->nstreams++;
    return st;
}

static void h2_stream_remove(H2Session *h, H2Stream *st) {
    H2Stream **link = &h->streams;
    while (*link && *link != st) link = &(*link)->next;
    if (*link) *link = st->next;
    h->nstreams--;
    buf_free(&st->body);
    free(st);
}

static uint32_t be32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static void h2_window_update(Conn *conn, uint32_t stream, uint32_t inc) {
    if (inc == 0) return;
    unsigned char p[4] = {(unsigned char)(inc >> 24), (unsigned char)(inc >> 16),
                         (unsigned char)(inc >> 8), (unsigned char)inc};
    // The peer may already be gone; this is advisory.
    bool saved = soft_io;
    soft_io = true;
    h2_write(conn, H2_WINDOW_UPDATE, 0, stream, (const char *)p, 4);
    soft_io = saved;
}

// Splits a decoded header map into pseudo-fields and an ordinary header map.
static Value h2_headers_only(Value decoded) {
    Value out = tandem_objmap_new();
    ObjMap *m = (ObjMap *)to_ptr(decoded);
    for (uint32_t i = 0; i < m->len; i++) {
        if (m->keys[i][0] == ':') continue;
        tandem_objmap_set(out, m->keys[i], m->vals[i]);
    }
    return out;
}

static const char *h2_pseudo(Value decoded, const char *name) {
    return tandem_objmap_has(decoded, name) ? objmap_string(decoded, name) : NULL;
}

static void h2_complete_response(H2Session *h, H2Stream *st) {
    (void)h;
    if (st->response != V_UNDEF) return;
    const char *status_str = h2_pseudo(st->headers, ":status");
    int status = status_str ? atoi(status_str) : 0;
    Value res = tandem_objmap_new();
    tandem_objmap_set(res, "stream", from_double((double)st->id));
    tandem_objmap_set(res, "status", from_double((double)status));
    tandem_objmap_set(res, "statusText",
                      tandem_str_new(status_text(status), strlen(status_text(status))));
    tandem_objmap_set(res, "headers", h2_headers_only(st->headers));
    tandem_objmap_set(res, "body",
                      tandem_str_new(st->body.data ? st->body.data : "", st->body.len));
    tandem_objmap_set(res, "alpn", tandem_str_new("h2", 2));
    st->response = res;
}

static void h2_stream_end(H2Session *h, H2Stream *st) {
    st->remote_end = true;
    if (h->client) h2_complete_response(h, st);
}

static void h2_settings(H2Session *h, int flags, const unsigned char *data,
                        size_t len) {
    if (flags & H2_ACK) return;
    for (size_t i = 0; i + 6 <= len; i += 6) {
        int id = ((int)data[i] << 8) | data[i + 1];
        uint32_t v = be32(data + i + 2);
        if (id == 4) { // INITIAL_WINDOW_SIZE
            if (v > 2147483647u) tandem_panic("http2: invalid window size", 0, 0);
            int64_t delta = (int64_t)v - h->initial_window;
            h->initial_window = v;
            for (H2Stream *st = h->streams; st; st = st->next) st->send_window += delta;
        } else if (id == 3) { // MAX_CONCURRENT_STREAMS
            h->peer_max_streams = v;
        } else if (id == 5) { // MAX_FRAME_SIZE
            if (v < 16384 || v > 16777215)
                tandem_panic("http2: invalid max frame size", 0, 0);
            h->max_frame = v;
        }
    }
    h2_write(h->conn, H2_SETTINGS, H2_ACK, 0, NULL, 0);
}

static bool h2_read_frame(H2Session *h, int *type, int *flags, uint32_t *stream,
                          Buf *payload) {
    int head[9];
    for (int i = 0; i < 9; i++) {
        head[i] = reader_byte(&h->reader);
        if (head[i] < 0) return false;
    }
    size_t len = ((size_t)head[0] << 16) | ((size_t)head[1] << 8) | (size_t)head[2];
    if (len > h->recv_max_frame) tandem_panic("http2: frame is too large", 0, 0);
    *type = head[3];
    *flags = head[4];
    *stream = ((uint32_t)head[5] << 24) | ((uint32_t)head[6] << 16) |
              ((uint32_t)head[7] << 8) | (uint32_t)head[8];
    payload->len = 0;
    return reader_exact(&h->reader, len, payload);
}

// Reads a HEADERS + CONTINUATION sequence into `block`.
static void h2_header_block(H2Session *h, uint32_t expect, int flags,
                            Buf *payload, Buf *block) {
    size_t start = 0, pad = 0;
    if (flags & H2_PADDED) {
        if (payload->len < 1) tandem_panic("http2: malformed headers", 0, 0);
        pad = (unsigned char)payload->data[0];
        start = 1;
    }
    if (flags & H2_PRIORITY_FLAG) start += 5;
    if (start + pad > payload->len) tandem_panic("http2: malformed headers", 0, 0);
    buf_add(block, payload->data + start, payload->len - start - pad);
    if (block->len > H2_MAX_HEADER_BLOCK)
        tandem_panic("http2: header block too large", 0, 0);
    while (!(flags & H2_END_HEADERS)) {
        int type, next_flags;
        uint32_t stream;
        Buf next;
        buf_init(&next);
        if (!h2_read_frame(h, &type, &next_flags, &stream, &next))
            tandem_panic("http2: truncated header block", 0, 0);
        if (type != H2_CONTINUATION || stream != expect) {
            buf_free(&next);
            tandem_panic("http2: truncated header block", 0, 0);
        }
        buf_add(block, next.data, next.len);
        buf_free(&next);
        if (block->len > H2_MAX_HEADER_BLOCK)
            tandem_panic("http2: header block too large", 0, 0);
        flags = next_flags;
    }
}

// Processes one frame, updating the session and its streams. False at end of
// stream.
static bool h2_pump(H2Session *h) {
    int type, flags;
    uint32_t stream;
    Buf payload;
    buf_init(&payload);
    if (!h2_read_frame(h, &type, &flags, &stream, &payload)) return false;

    switch (type) {
        case H2_SETTINGS:
            h2_settings(h, flags, (const unsigned char *)payload.data, payload.len);
            break;
        case H2_WINDOW_UPDATE:
            if (payload.len >= 4) {
                uint32_t inc = be32((const unsigned char *)payload.data) & 0x7FFFFFFFu;
                if (stream == 0) {
                    h->send_window += inc;
                } else {
                    H2Stream *st = h2_stream_find(h, stream);
                    if (st) st->send_window += inc;
                }
            }
            break;
        case H2_PING:
            if (!(flags & H2_ACK))
                h2_write(h->conn, H2_PING, H2_ACK, 0, payload.data, payload.len);
            break;
        case H2_PRIORITY:
            break;
        case H2_GOAWAY:
            h->closed = true;
            break;
        case H2_RST_STREAM: {
            H2Stream *st = h2_stream_find(h, stream);
            if (st) st->reset = true;
            break;
        }
        case H2_PUSH_PROMISE: {
            // Push was never enabled; refuse the promised stream.
            if (payload.len >= 4) {
                uint32_t promised = be32((const unsigned char *)payload.data) & 0x7FFFFFFFu;
                static const char cancel[4] = {0, 0, 0, 8}; // CANCEL
                h2_write(h->conn, H2_RST_STREAM, 0, promised, cancel, 4);
            }
            break;
        }
        case H2_HEADERS: {
            H2Stream *st = h2_stream_find(h, stream);
            Buf block;
            buf_init(&block);
            h2_header_block(h, stream, flags, &payload, &block);
            if (!st) {
                if (h->nstreams >= H2_MAX_STREAMS) {
                    // Refuse the stream, but keep the connection's framing.
                    static const char refuse[4] = {0, 0, 0, 7}; // REFUSED_STREAM
                    h2_write(h->conn, H2_RST_STREAM, 0, stream, refuse, 4);
                    buf_free(&block);
                    break;
                }
                st = h2_stream_open(h, stream);
            }
            hpack_decode(&h->decoder, (const unsigned char *)block.data, block.len,
                         st->headers);
            buf_free(&block);
            if (flags & H2_END_STREAM) h2_stream_end(h, st);
            break;
        }
        case H2_DATA: {
            H2Stream *st = h2_stream_find(h, stream);
            size_t start = 0, pad = 0;
            if (flags & H2_PADDED) {
                if (payload.len < 1) tandem_panic("http2: malformed data", 0, 0);
                pad = (unsigned char)payload.data[0];
                start = 1;
            }
            if (st && start + pad <= payload.len) {
                size_t n = payload.len - start - pad;
                if (st->body.len + n > H2_MAX_BODY)
                    tandem_panic("http2: body too large", 0, 0);
                buf_add(&st->body, payload.data + start, n);
            }
            // Return the flow-control credit as the data is consumed.
            h2_window_update(h->conn, 0, (uint32_t)payload.len);
            if (!(flags & H2_END_STREAM))
                h2_window_update(h->conn, stream, (uint32_t)payload.len);
            if (st && (flags & H2_END_STREAM)) h2_stream_end(h, st);
            break;
        }
        case H2_CONTINUATION:
            break; // consumed by h2_header_block
        default:
            break; // unknown frame types are ignored, as the RFC requires
    }
    buf_free(&payload);
    return true;
}

static void h2_send_headers(H2Session *h, H2Stream *st, Buf *block, bool end) {
    size_t max = h->max_frame ? h->max_frame : 16384;
    size_t off = 0;
    bool first = true;
    do {
        size_t chunk = block->len - off;
        if (chunk > max) chunk = max;
        bool last = off + chunk >= block->len;
        int flags = (last ? H2_END_HEADERS : 0) |
                    (first && end ? H2_END_STREAM : 0);
        h2_write(h->conn, first ? H2_HEADERS : H2_CONTINUATION, flags, st->id,
                 block->data + off, chunk);
        off += chunk;
        first = false;
    } while (off < block->len);
}

static void h2_send_data(H2Session *h, H2Stream *st, const char *data, size_t len,
                         bool end) {
    if (len == 0) {
        if (end) h2_write(h->conn, H2_DATA, H2_END_STREAM, st->id, NULL, 0);
        return;
    }
    size_t off = 0;
    while (off < len) {
        while (h->send_window <= 0 || st->send_window <= 0) {
            if (!h2_pump(h) || h->closed)
                tandem_panic("http2: the connection closed while sending", 0, 0);
        }
        size_t chunk = len - off;
        if ((int64_t)chunk > h->send_window) chunk = (size_t)h->send_window;
        if ((int64_t)chunk > st->send_window) chunk = (size_t)st->send_window;
        if (chunk > h->max_frame) chunk = h->max_frame;
        bool last = off + chunk >= len;
        h2_write(h->conn, H2_DATA, last && end ? H2_END_STREAM : 0, st->id,
                 data + off, chunk);
        h->send_window -= (int64_t)chunk;
        st->send_window -= (int64_t)chunk;
        off += chunk;
    }
}

// Our SETTINGS: the HPACK table size and stream limit this side enforces. A
// client also sends ENABLE_PUSH = 0 (it never accepts a pushed stream); a
// server must not send that setting.
static void h2_send_settings(Conn *conn, bool client) {
    static const unsigned char client_settings[] = {
        0x00, 0x01, 0x00, 0x00, 0x10,       // HEADER_TABLE_SIZE = 4096
        0x00, 0x02, 0x00, 0x00, 0x00,       // ENABLE_PUSH = 0
        0x00, 0x03, 0x00, 0x00, 0x00, 0x64, // MAX_CONCURRENT_STREAMS = 100
    };
    static const unsigned char server_settings[] = {
        0x00, 0x01, 0x00, 0x00, 0x10,       // HEADER_TABLE_SIZE = 4096
        0x00, 0x03, 0x00, 0x00, 0x00, 0x64, // MAX_CONCURRENT_STREAMS = 100
    };
    h2_write(conn, H2_SETTINGS, 0, 0,
             (const char *)(client ? client_settings : server_settings),
             client ? sizeof client_settings : sizeof server_settings);
}

// Writes the client preface and the client SETTINGS frame.
static void h2_start(H2Session *h) {
    static const char preface[] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
    conn_write_all(h->conn, preface, sizeof preface - 1);
    h2_send_settings(h->conn, true);
}

// Opens a stream and sends its request. Returns the stream.
static H2Stream *h2_start_request(H2Session *h, const char *method,
                                 const char *host, const char *path,
                                 Value headers, Value body, Value jar) {
    uint32_t id = h->next_stream;
    h->next_stream += 2;
    H2Stream *st = h2_stream_open(h, id);

    Buf block;
    buf_init(&block);
    hpack_put(&block, ":method", method);
    hpack_put(&block, ":scheme", "https");
    hpack_put(&block, ":authority", host);
    hpack_put(&block, ":path", path);
    if (is_objmap(headers)) {
        ObjMap *m = (ObjMap *)to_ptr(headers);
        for (uint32_t i = 0; i < m->len; i++) {
            const char *k = m->keys[i];
            if (strcasecmp(k, "host") == 0 || strcasecmp(k, "connection") == 0 ||
                strcasecmp(k, "transfer-encoding") == 0 ||
                strcasecmp(k, "upgrade") == 0 || strcasecmp(k, "keep-alive") == 0 ||
                strcasecmp(k, "content-length") == 0 ||
                strcasecmp(k, "proxy-connection") == 0)
                continue;
            hpack_put(&block, k, str_view(tandem_str_from_value(m->vals[i]))->data);
        }
    }
    Buf cookies;
    buf_init(&cookies);
    jar_cookie_value(jar, host, path, true, &cookies);
    if (cookies.len) hpack_put(&block, "cookie", cookies.data);
    buf_free(&cookies);
    Value text = V_UNDEF;
    if (body != V_UNDEF && body != V_NULL) text = tandem_str_from_value(body);
    if (text != V_UNDEF) {
        char lenbuf[32];
        snprintf(lenbuf, sizeof lenbuf, "%u", str_view(text)->len);
        hpack_put(&block, "content-length", lenbuf);
    }
    h2_send_headers(h, st, &block, text == V_UNDEF);
    buf_free(&block);
    if (text != V_UNDEF)
        h2_send_data(h, st, str_view(text)->data, str_view(text)->len, true);
    return st;
}

// Waits until the stream's response is complete.
static Value h2_wait_stream(H2Session *h, H2Stream *st) {
    while (st->response == V_UNDEF) {
        if (st->reset) tandem_panic("http2: the stream was reset by the peer", 0, 0);
        if (!h2_pump(h) || h->closed)
            tandem_panic("http2: the connection closed before the response completed",
                         0, 0);
    }
    return st->response;
}

// One-shot client request, as used by http.get.
static Value h2_request(Conn *conn, const char *method, const char *host,
                        const char *path, Value headers, Value body,
                        HttpOptions *opts) {
    H2Session h;
    h2_init(&h, conn, true);
    h2_start(&h);
    H2Stream *st = h2_start_request(&h, method, host, path, headers, body, opts->jar);
    Value res = h2_wait_stream(&h, st);
    h2_free(&h);
    return res;
}

// ---- HTTP/2 server ------------------------------------------------------

static Value h2_build_request(H2Stream *st) {
    const char *method = h2_pseudo(st->headers, ":method");
    const char *target = h2_pseudo(st->headers, ":path");
    if (!method) method = "GET";
    if (!target) target = "/";
    char path[2048];
    snprintf(path, sizeof path, "%s", target);
    char *query = strchr(path, '?');
    if (query) {
        *query = 0;
        query++;
    }
    Value req = tandem_objmap_new();
    tandem_objmap_set(req, "method", tandem_str_new(method, strlen(method)));
    tandem_objmap_set(req, "path", tandem_str_new(path, strlen(path)));
    tandem_objmap_set(req, "query",
                      tandem_str_new(query ? query : "", query ? strlen(query) : 0));
    tandem_objmap_set(req, "version", tandem_str_new("HTTP/2", 6));
    tandem_objmap_set(req, "alpn", tandem_str_new("h2", 2));
    tandem_objmap_set(req, "headers", h2_headers_only(st->headers));
    tandem_objmap_set(req, "body",
                      tandem_str_new(st->body.data ? st->body.data : "", st->body.len));
    return req;
}

static Value h2_respond(H2Session *h, H2Stream *st, const char *method, Value res) {
    int status = response_status(res);
    Value res_headers = V_UNDEF;
    Value res_body = V_UNDEF;
    if (is_objmap(res)) {
        if (tandem_objmap_has(res, "headers"))
            res_headers = tandem_objmap_get(res, "headers", 0, 0);
        if (tandem_objmap_has(res, "body"))
            res_body = tandem_objmap_get(res, "body", 0, 0);
    } else if (is_str(res)) {
        res_body = res;
    }
    if (res_body == V_UNDEF) res_body = tandem_str_new("", 0);
    Value text = tandem_str_from_value(res_body);
    Str *s = str_view(text);

    char status_buf[8];
    snprintf(status_buf, sizeof status_buf, "%d", status);
    Buf block;
    buf_init(&block);
    hpack_put(&block, ":status", status_buf);
    if (s->len > 0 && !header_has(res_headers, "content-type"))
        hpack_put(&block, "content-type", "text/plain; charset=utf-8");
    if (is_objmap(res_headers)) {
        ObjMap *m = (ObjMap *)to_ptr(res_headers);
        for (uint32_t i = 0; i < m->len; i++) {
            if (strcasecmp(m->keys[i], "connection") == 0 ||
                strcasecmp(m->keys[i], "transfer-encoding") == 0 ||
                strcasecmp(m->keys[i], "content-length") == 0)
                continue;
            hpack_put(&block, m->keys[i],
                      str_view(tandem_str_from_value(m->vals[i]))->data);
        }
    }
    char lenbuf[32];
    snprintf(lenbuf, sizeof lenbuf, "%u", s->len);
    hpack_put(&block, "content-length", lenbuf);
    bool no_body = strcmp(method, "HEAD") == 0 || status == 204 || status == 304;
    h2_send_headers(h, st, &block, no_body);
    buf_free(&block);
    if (!no_body) h2_send_data(h, st, s->data, s->len, true);

    Value reply = tandem_objmap_new();
    tandem_objmap_set(reply, "status", from_double((double)status));
    tandem_objmap_set(reply, "headers",
                      res_headers == V_UNDEF ? tandem_objmap_new() : res_headers);
    tandem_objmap_set(reply, "body", text);
    return reply;
}

// Serves every request the peer sends on one connection, until it closes.
static Value h2_serve_connection(Conn *conn, Value handler) {
    H2Session h;
    h2_init(&h, conn, false);

    Buf preface;
    buf_init(&preface);
    bool got = reader_exact(&h.reader, 24, &preface);
    bool ok = got && preface.len == 24 &&
              memcmp(preface.data, "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n", 24) == 0;
    buf_free(&preface);
    if (!ok) {
        // Not an HTTP/2 client: close this connection and keep serving.
        h2_free(&h);
        return V_UNDEF;
    }
    h2_send_settings(conn, false);

    Value last = V_UNDEF;
    for (;;) {
        // Answer every stream whose request has fully arrived.
        for (H2Stream *st = h.streams; st; st = st->next) {
            if (!st->remote_end || st->handled) continue;
            st->handled = true;
            Value req = h2_build_request(st);
            Value argv[1] = {req};
            Value res = tandem_call(handler, 1, argv, 0, 0);
            if (!tandem_exception_flag) res = tandem_await(res, 0, 0); // async handler
            if (tandem_exception_flag) {
                h2_free(&h);
                return V_UNDEF;
            }
            last = h2_respond(&h, st, str_view(tandem_objmap_get(req, "method", 0, 0))->data,
                              res);
        }
        if (h.closed || !h2_pump(&h)) break;
    }
    h2_free(&h);
    return last;
}

// ---- the h2 host object -------------------------------------------------
//
// Explicit multiplexed sessions for programs that want several concurrent
// streams on one connection: h2.connect(url), h2.request(session, method,
// path, headers?, body?), h2.read(session, streamId?) and h2.close(session).
// A session belongs to the coroutine that uses it.

typedef struct H2Handle {
    Conn conn;
    H2Session session;
    char host[256];
    int port;
    struct H2Handle *next;
} H2Handle;

static H2Handle *h2_handles = NULL;

static H2Handle *h2_handle_find(int fd) {
    for (H2Handle *hh = h2_handles; hh; hh = hh->next)
        if (hh->conn.fd == fd) return hh;
    return NULL;
}

static void h2_handle_free(H2Handle *hh, bool close_conn) {
    H2Handle **link = &h2_handles;
    while (*link && *link != hh) link = &(*link)->next;
    if (*link) *link = hh->next;
    h2_free(&hh->session);
    if (close_conn) conn_close(&hh->conn);
    free(hh);
}

static Value h2_connect(Value urlv, Value options) {
    Str *url = str_arg(urlv);
    Url u;
    if (!parse_url(url->data, &u) || !u.tls)
        tandem_panic("h2.connect: expected an https:// URL", 0, 0);
    HttpOptions opts = http_options(options);
    if (!is_arr(opts.alpn)) {
        Value alpn = tandem_array_new(1);
        tandem_array_push(alpn, tandem_str_new("h2", 2));
        opts.alpn = alpn;
    }
    Conn conn = {tcp_connect(u.host, u.port, "h2.connect"), NULL};
    free(u.path);
    conn.ssl = tls_open(conn.fd, u.host, &opts);
    if (!alpn_is_h2(conn.ssl)) {
        conn_close(&conn);
        tandem_panic("h2.connect: the server did not negotiate h2", 0, 0);
    }

    H2Handle *hh = (H2Handle *)calloc(1, sizeof *hh);
    if (!hh) tandem_panic("out of memory", 0, 0);
    hh->conn = conn;
    snprintf(hh->host, sizeof hh->host, "%s", u.host);
    hh->port = u.port;
    h2_init(&hh->session, &hh->conn, true);
    h2_start(&hh->session);
    hh->next = h2_handles;
    h2_handles = hh;
    return from_double((double)hh->conn.fd);
}

Value tandem_h2_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5) {
    (void)a5;
    switch (id) {
        case M_H2_CONNECT:
            return h2_connect(a0, argc >= 2 ? a1 : V_UNDEF);
        case M_H2_REQUEST: {
            H2Handle *hh = h2_handle_find((int)num_arg(a0, -1));
            if (!hh) tandem_panic("h2.request: not an HTTP/2 session", 0, 0);
            Str *method = str_arg(a1);
            Str *path = str_arg(a2);
            Value headers = argc >= 4 ? a3 : V_UNDEF;
            Value body = argc >= 5 ? a4 : V_UNDEF;
            H2Stream *st = h2_start_request(&hh->session, method->data, hh->host,
                                            path->data, headers, body, V_UNDEF);
            return from_double((double)st->id);
        }
        case M_H2_READ: {
            H2Handle *hh = h2_handle_find((int)num_arg(a0, -1));
            if (!hh) tandem_panic("h2.read: not an HTTP/2 session", 0, 0);
            H2Session *h = &hh->session;
            uint32_t want = argc >= 2 ? (uint32_t)num_arg(a1, 0) : 0;
            if (want && !h2_stream_find(h, want))
                tandem_panic("h2.read: no such stream", 0, 0);
            for (;;) {
                H2Stream *pick = NULL;
                for (H2Stream *st = h->streams; st; st = st->next) {
                    if (want && st->id != want) continue;
                    if (st->response == V_UNDEF) continue;
                    if (!pick || st->id < pick->id) pick = st;
                }
                if (pick) {
                    Value res = pick->response;
                    h2_stream_remove(h, pick);
                    return res;
                }
                if (want) {
                    H2Stream *st = h2_stream_find(h, want);
                    if (st && st->reset)
                        tandem_panic("http2: the stream was reset by the peer", 0, 0);
                }
                if (!h2_pump(h) || h->closed)
                    tandem_panic("http2: the connection closed", 0, 0);
            }
        }
        case M_H2_CLOSE: {
            H2Handle *hh = h2_handle_find((int)num_arg(a0, -1));
            if (!hh) return V_UNDEF;
            uint32_t last = hh->session.next_stream >= 2 ? hh->session.next_stream - 2 : 0;
            unsigned char goaway[8] = {0, 0, 0, 0, 0, 0, 0, 0};
            goaway[0] = (unsigned char)(last >> 24);
            goaway[1] = (unsigned char)(last >> 16);
            goaway[2] = (unsigned char)(last >> 8);
            goaway[3] = (unsigned char)last;
            bool saved = soft_io;
            soft_io = true;
            h2_write(&hh->conn, H2_GOAWAY, 0, 0, (const char *)goaway, sizeof goaway);
            soft_io = saved;
            h2_handle_free(hh, true);
            return V_UNDEF;
        }
        default:
            tandem_panic("Type error: unknown h2 method", 0, 0);
            return V_UNDEF;
    }
}

// The other direction: one cookie as the Set-Cookie line a server sends. The
// attributes come out in one order whatever order the object lists them, so two
// servers that set the same cookie send the same bytes.
static Value format_set_cookie_header(Str *name, Value value, Value opts) {
    Buf out;
    buf_init(&out);
    buf_add(&out, name->data, name->len);
    buf_str(&out, "=");
    Str *text = str_view(tandem_str_from_value(value));
    buf_add(&out, text->data, text->len);
    if (is_objmap(opts)) {
        const char *domain = objmap_string(opts, "domain");
        const char *path = objmap_string(opts, "path");
        const char *same_site = objmap_string(opts, "sameSite");
        if (domain) buf_printf(&out, "; Domain=%s", domain);
        if (path) buf_printf(&out, "; Path=%s", path);
        if (tandem_objmap_has(opts, "expires")) {
            double ms = num_arg(tandem_objmap_get(opts, "expires", 0, 0), 0);
            char when[32];
            format_http_date(ms, when);
            buf_printf(&out, "; Expires=%s", when);
        }
        if (tandem_objmap_has(opts, "maxAge")) {
            double age = num_arg(tandem_objmap_get(opts, "maxAge", 0, 0), 0);
            buf_printf(&out, "; Max-Age=%d", (int)age);
        }
        if (tandem_truthy(tandem_objmap_get(opts, "secure", 0, 0))) buf_str(&out, "; Secure");
        if (tandem_truthy(tandem_objmap_get(opts, "httpOnly", 0, 0)))
            buf_str(&out, "; HttpOnly");
        if (same_site) buf_printf(&out, "; SameSite=%s", same_site);
    }
    Value result = tandem_str_new(out.data ? out.data : "", out.len);
    buf_free(&out);
    return result;
}

// A payload argument: a string contributes its UTF-8 bytes, an array of
// numbers contributes one byte each. Checked before anything is sent, so a bad
// element cannot leave half a message on the wire.
static const unsigned char *net_bytes(Value v, unsigned char **owned, size_t *len,
                                     const char *what) {
    *owned = NULL;
    if (is_str(v)) {
        Str *s = str_view(v);
        *len = s->len;
        return (const unsigned char *)s->data;
    }
    if (is_arr(v)) {
        double dn = tandem_array_length(v);
        if (!(dn >= 0) || dn > (double)(64 << 20))
            net_panic(what, "the data array is not a byte sequence");
        size_t n = (size_t)dn;
        unsigned char *buf = (unsigned char *)malloc(n ? n : 1);
        if (!buf) tandem_panic("out of memory", 0, 0);
        for (size_t i = 0; i < n; i++) {
            double d = to_double(tandem_array_get(v, (double)i));
            if (!(d >= 0 && d <= 255) || d != (double)(int)d) {
                free(buf);
                net_panic(what, "each byte must be an integer from 0 to 255");
            }
            buf[i] = (unsigned char)d;
        }
        *len = n;
        *owned = buf;
        return buf;
    }
    net_panic(what, "the data must be a string or an array of bytes");
    return NULL;
}

// ---- socket introspection -------------------------------------------------
//
// What the kernel knows about a descriptor: how many bytes are waiting, whether
// it has a peer, and what type it is. Each asks with the ordinary interface, so
// a descriptor this runtime did not create answers just as well.

static void socket_set_int(int fd, int level, int name, int value,
                           const char *who) {
    if (setsockopt(fd, level, name, &value, sizeof value) != 0) net_errno(who);
}

// The TTL of a datagram is a per-family option: an IPv4 socket carries it as
// IP_TTL, an IPv6 socket as IPV6_UNICAST_HOPS.
static int socket_family(int fd, const char *who) {
    struct sockaddr_storage ss;
    socklen_t len = sizeof ss;
    if (getsockname(fd, (struct sockaddr *)&ss, &len) != 0) net_errno(who);
    return ss.ss_family;
}

static int hop_limit_level(int family) {
    return family == AF_INET6 ? IPPROTO_IPV6 : IPPROTO_IP;
}

static int hop_limit_option(int family) {
#ifdef IPV6_UNICAST_HOPS
    if (family == AF_INET6) return IPV6_UNICAST_HOPS;
#endif
    return IP_TTL;
}

static int socket_int(int fd, int level, int name, const char *who) {
    int value = 0;
    socklen_t len = sizeof value;
    if (getsockopt(fd, level, name, &value, &len) != 0) net_errno(who);
    return value;
}

// ---- address classification ---------------------------------------------
//
// inet_pton is the strict parser the kernel itself uses, so a text form it
// refuses is not an address here either. A scope or zone suffix ("fe80::1%eth0")
// is part of an IPv6 text form but not of the address, so it is split off first
// and checked for the characters a zone may carry.

static bool zone_text(const char *text, size_t len) {
    if (len == 0) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)text[i];
        if (!isalnum(c) && c != '-' && c != '.' && c != ':') return false;
    }
    return true;
}

// 4, 6 or 0: the family a text form names, without touching the network.
static int address_family(Str *host) {
    const char *text = host->data;
    size_t len = host->len;
    for (size_t i = 0; i < len; i++) {
        if (text[i] != '%') continue;
        if (!zone_text(text + i + 1, len - i - 1)) return 0;
        char *head = (char *)malloc(i + 1);
        if (!head) tandem_panic("out of memory", 0, 0);
        memcpy(head, text, i);
        head[i] = 0;
        unsigned char buf[16];
        int fam = inet_pton(AF_INET6, head, buf) == 1 ? 6 : 0;
        free(head);
        return fam;
    }
    unsigned char buf[16];
    if (inet_pton(AF_INET, text, buf) == 1) return 4;
    if (inet_pton(AF_INET6, text, buf) == 1) return 6;
    return 0;
}

// Completes a WebSocket handshake whose request head the caller has already
// read (std/net/http parses and validates the upgrade before calling here).
// The 101 response is written from `key` and the chosen subprotocol; any bytes
// that arrived with the handshake are seeded into the connection's reader so
// the first frame is not lost. The socket is registered the same way
// `ws.accept` registers one, and every later ws.* call addresses it by fd.
static Value ws_accept_request(Value fdv, Value keyv, Value options) {
    int fd = (int)num_arg(fdv, -1);
    if (fd < 0)
        tandem_panic("ws.acceptRequest: expected a socket descriptor", 0, 0);
    Str *key = str_arg(keyv);
    uint8_t decoded[32];
    if (key->len == 0 || key->len > 64 ||
        tandem_base64_decode(key->data, key->len, decoded, false) != 16)
        tandem_panic("ws.acceptRequest: the key is not a 16-byte base64 value", 0, 0);

    const char *protocol = NULL;
    Value protocol_value = V_UNDEF;
    if (options != V_UNDEF && options != V_NULL) {
        protocol_value = tandem_objmap_get(options, "protocol", 0, 0);
        if (is_str(protocol_value)) {
            Str *p = str_view(protocol_value);
            if (p->len > 0 && !header_name_is_valid(p))
                tandem_panic("ws.acceptRequest: the subprotocol is not an HTTP token",
                             0, 0);
            if (p->len > 0) protocol = p->data;
        }
    }

    unsigned char *owned = NULL;
    size_t buffered_len = 0;
    const unsigned char *buffered = NULL;
    bool deflate = false;
    if (options != V_UNDEF && options != V_NULL) {
        Value buffered_value = tandem_objmap_get(options, "buffered", 0, 0);
        if (buffered_value != V_UNDEF && buffered_value != V_NULL)
            buffered = net_bytes(buffered_value, &owned, &buffered_len,
                                 "ws.acceptRequest");
        deflate = tandem_truthy(tandem_objmap_get(options, "permessageDeflate", 0, 0));
    }

    WsConn *w = (WsConn *)calloc(1, sizeof *w);
    if (!w) tandem_panic("out of memory", 0, 0);
    w->conn.fd = fd;
    w->client = false;
    w->reader.conn = &w->conn;
    w->permessage_deflate = deflate;
    buf_init(&w->message);
    if (buffered_len > 0) buf_add(&w->reader.buf, buffered, buffered_len);
    free(owned);

    Value accept = ws_accept_for(tandem_str_from_value(keyv));
    Buf resp;
    buf_init(&resp);
    buf_str(&resp, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n");
    buf_printf(&resp, "Connection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n",
               str_view(accept)->data);
    if (protocol)
        buf_printf(&resp, "Sec-WebSocket-Protocol: %s\r\n", protocol);
    if (deflate) {
        buf_str(&resp, "Sec-WebSocket-Extensions: permessage-deflate; "
                       "client_no_context_takeover; server_no_context_takeover\r\n");
    }
    buf_str(&resp, "\r\n");
    conn_write_all(&w->conn, resp.data ? resp.data : "", resp.len);
    buf_free(&resp);

    ws_register(w);
    return from_double((double)fd);
}

// ---- host method entry points -------------------------------------------

Value tandem_net_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5) {
    (void)a2;
    (void)a3;
    (void)a4;
    (void)a5;
    switch (id) {
        case M_NET_LISTEN: {
            int port = resolve_port(a0);
            Str *host = argc >= 2 && a1 != V_UNDEF ? str_arg(a1) : NULL;
            return from_double(
                (double)tcp_listen(host ? host->data : "127.0.0.1", port, "net.listen"));
        }
        case M_NET_ACCEPT: {
            double fd = num_arg(a0, -1);
            return from_double((double)tcp_accept((int)fd));
        }
        case M_NET_CONNECT: {
            Str *host = str_arg(a0);
            int port = resolve_port(a1);
            return from_double((double)tcp_connect(host->data, port, "net.connect"));
        }
        case M_NET_SEND: {
            int fd = (int)num_arg(a0, -1);
            Str *data = str_arg(a1);
            return from_double((double)tcp_send_all(fd, data->data, data->len));
        }
        case M_NET_RECV: {
            int fd = (int)num_arg(a0, -1);
            double want = num_arg(a1, 65536);
            if (want < 1) want = 1;
            if (want > (double)(16 << 20)) want = (double)(16 << 20);
            char *buf = (char *)malloc((size_t)want);
            if (!buf) tandem_panic("out of memory", 0, 0);
            long n = tcp_recv(fd, buf, (size_t)want);
            Value r = tandem_str_new(buf, (size_t)n);
            free(buf);
            return r;
        }
        case M_NET_CLOSE: {
            int fd = (int)num_arg(a0, -1);
            // A WebSocket or HTTP/2 session owns extra state (TLS session,
            // buffered reader), so closing its descriptor goes through the
            // same cleanup.
            WsConn *ws_conn = ws_find(fd);
            if (ws_conn) {
                ws_free(ws_conn, true);
                return V_UNDEF;
            }
            H2Handle *h2_conn = h2_handle_find(fd);
            if (h2_conn) {
                h2_handle_free(h2_conn, true);
                return V_UNDEF;
            }
            timeout_forget(fd);
            if (fd >= 0) close(fd);
            return V_UNDEF;
        }
        case M_NET_LOCAL_PORT: {
            return from_double((double)tcp_local_port((int)num_arg(a0, -1)));
        }
        case M_NET_SET_TIMEOUT: {
            int fd = (int)num_arg(a0, -1);
            double ms = num_arg(a1, 0);
            // A server may want a timeout to read as end of stream rather than
            // as a fatal error: `net.setTimeout(fd, ms, false)` does that.
            bool strict = argc < 3 || tandem_truthy(a2);
            timeout_put(fd, ms > 0 ? ms : -1, strict);
            return V_UNDEF;
        }
        case M_NET_UDP_BIND: {
            int port = resolve_port(a0);
            Str *host = argc >= 2 && a1 != V_UNDEF ? str_arg(a1) : NULL;
            return from_double((double)udp_bind(host ? host->data : "127.0.0.1",
                                                port, "net.udpBind"));
        }
        case M_NET_UDP_CONNECT: {
            Str *host = str_arg(a0);
            int port = resolve_port(a1);
            return from_double((double)udp_connect(host->data, port,
                                                   "net.udpConnect"));
        }
        case M_NET_UDP_SEND: {
            int fd = (int)num_arg(a0, -1);
            Str *host = str_arg(a1);
            int port = resolve_port(a2);
            Str *data = str_arg(a3);
            return from_double(
                (double)udp_send_to(fd, host->data, port, data->data, data->len));
        }
        case M_NET_UDP_RECV: {
            int fd = (int)num_arg(a0, -1);
            double want = num_arg(a1, 65536);
            if (want < 1) want = 1;
            if (want > (double)(16 << 20)) want = (double)(16 << 20);
            return udp_recv_from(fd, (size_t)want, false);
        }
        case M_NET_RESOLVE:
            return resolve_host(a0);
        case M_NET_SHUTDOWN: {
            int fd = (int)num_arg(a0, -1);
            int how = SHUT_RDWR;
            if (argc >= 2 && is_str(a1)) {
                const char *mode = str_view(a1)->data;
                if (strcmp(mode, "read") == 0) how = SHUT_RD;
                else if (strcmp(mode, "write") == 0) how = SHUT_WR;
            }
            if (shutdown(fd, how) != 0) net_errno("net.shutdown");
            return V_UNDEF;
        }
        case M_NET_PEER_ADDRESS:
            return address_of((int)num_arg(a0, -1), true);
        case M_NET_LOCAL_ADDRESS:
            return address_of((int)num_arg(a0, -1), false);
        case M_NET_SET_BROADCAST: {
            int fd = (int)num_arg(a0, -1);
            int on = argc < 2 || tandem_truthy(a1) ? 1 : 0;
            if (setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof on) != 0)
                net_errno("net.setBroadcast");
            return V_UNDEF;
        }
        case M_NET_RESOLVE_MX:
            return dns_lookup(a0, 15);
        case M_NET_RESOLVE_TXT:
            return dns_lookup(a0, 16);
        case M_NET_RESOLVE_SRV:
            return dns_lookup(a0, 33);
        case M_NET_ISIP:
            return from_double((double)address_family(str_arg(a0)));
        case M_NET_ISIPV4:
            return address_family(str_arg(a0)) == 4 ? V_TRUE : V_FALSE;
        case M_NET_ISIPV6:
            return address_family(str_arg(a0)) == 6 ? V_TRUE : V_FALSE;
        case M_NET_LISTEN_UNIX: {
            Str *path = str_arg(a0);
            int backlog = argc >= 2 ? (int)num_arg(a1, 128) : 128;
            if (backlog < 1) backlog = 1;
            return from_double((double)unix_listen(path->data, backlog,
                                                   "net.listenUnix"));
        }
        case M_NET_SET_NO_DELAY: {
            int on = argc < 2 || tandem_truthy(a1) ? 1 : 0;
            socket_set_int((int)num_arg(a0, -1), IPPROTO_TCP, TCP_NODELAY, on,
                           "net.setNoDelay");
            return V_UNDEF;
        }
        case M_NET_SET_SEND_BUFFER: {
            int fd = (int)num_arg(a0, -1);
            double want = num_arg(a1, -1);
            if (!(want >= 1024 && want <= (double)(1 << 30)))
                net_panic("net.setSendBuffer",
                          "the buffer size must be at least 1024 bytes");
            socket_set_int(fd, SOL_SOCKET, SO_SNDBUF, (int)want,
                           "net.setSendBuffer");
            return V_UNDEF;
        }
        case M_NET_SET_RECV_BUFFER: {
            int fd = (int)num_arg(a0, -1);
            double want = num_arg(a1, -1);
            if (!(want >= 1024 && want <= (double)(1 << 30)))
                net_panic("net.setRecvBuffer",
                          "the buffer size must be at least 1024 bytes");
            socket_set_int(fd, SOL_SOCKET, SO_RCVBUF, (int)want,
                           "net.setRecvBuffer");
            return V_UNDEF;
        }
        case M_NET_SEND_BUFFER: {
            return from_double((double)socket_int((int)num_arg(a0, -1),
                                                  SOL_SOCKET, SO_SNDBUF,
                                                  "net.sendBuffer"));
        }
        case M_NET_RECV_BUFFER: {
            return from_double((double)socket_int((int)num_arg(a0, -1),
                                                  SOL_SOCKET, SO_RCVBUF,
                                                  "net.recvBuffer"));
        }
        case M_NET_SET_TTL: {
            int fd = (int)num_arg(a0, -1);
            double hops = num_arg(a1, -1);
            if (!(hops >= 1 && hops <= 255) || hops != (double)(int)hops)
                net_panic("net.setTtl",
                          "the hop limit must be an integer from 1 to 255");
            int family = socket_family(fd, "net.setTtl");
            socket_set_int(fd, hop_limit_level(family), hop_limit_option(family),
                           (int)hops, "net.setTtl");
            return V_UNDEF;
        }
        case M_NET_TTL: {
            int fd = (int)num_arg(a0, -1);
            int family = socket_family(fd, "net.ttl");
            return from_double((double)socket_int(fd, hop_limit_level(family),
                                                  hop_limit_option(family),
                                                  "net.ttl"));
        }
        case M_NET_SET_KEEP_ALIVE: {
            int fd = (int)num_arg(a0, -1);
            int on = argc < 2 || tandem_truthy(a1) ? 1 : 0;
            socket_set_int(fd, SOL_SOCKET, SO_KEEPALIVE, on, "net.setKeepAlive");
            if (on && argc >= 3) {
                double secs = num_arg(a2, 0);
                if (secs > 0) {
                    int idle = (int)(secs > 32767 ? 32767 : secs);
#ifdef TCP_KEEPALIVE
                    // macOS spells the idle time TCP_KEEPALIVE, in seconds.
                    socket_set_int(fd, IPPROTO_TCP, TCP_KEEPALIVE, idle,
                                   "net.setKeepAlive");
#else
                    socket_set_int(fd, IPPROTO_TCP, TCP_KEEPIDLE, idle,
                                   "net.setKeepAlive");
#endif
                }
            }
            return V_UNDEF;
        }
        case M_NET_KEEP_ALIVE: {
            int on = socket_int((int)num_arg(a0, -1), SOL_SOCKET, SO_KEEPALIVE,
                                "net.keepAlive");
            return on ? V_TRUE : V_FALSE;
        }
        case M_NET_NO_DELAY: {
            int on = socket_int((int)num_arg(a0, -1), IPPROTO_TCP, TCP_NODELAY,
                                "net.noDelay");
            return on ? V_TRUE : V_FALSE;
        }
        case M_NET_UDP_RECV_BYTES: {
            int fd = (int)num_arg(a0, -1);
            double want = num_arg(a1, 65536);
            if (want < 1) want = 1;
            if (want > (double)(16 << 20)) want = (double)(16 << 20);
            return udp_recv_from(fd, (size_t)want, true);
        }
        case M_NET_UDP_SEND_BYTES: {
            int fd = (int)num_arg(a0, -1);
            Str *host = str_arg(a1);
            int port = resolve_port(a2);
            unsigned char *owned = NULL;
            size_t len = 0;
            const unsigned char *bytes =
                net_bytes(a3, &owned, &len, "net.udpSendBytes");
            long sent = udp_send_to(fd, host->data, port, (const char *)bytes, len);
            free(owned);
            return from_double((double)sent);
        }
        case M_NET_CONNECT_UNIX: {
            Str *path = str_arg(a0);
            return from_double((double)unix_connect(path->data, "net.connectUnix"));
        }
        case M_NET_SOCKET_TYPE: {
            int type = socket_int((int)num_arg(a0, -1), SOL_SOCKET, SO_TYPE,
                                  "net.socketType");
            const char *name = "other";
            if (type == SOCK_STREAM) name = "stream";
            else if (type == SOCK_DGRAM) name = "dgram";
#ifdef SOCK_SEQPACKET
            else if (type == SOCK_SEQPACKET) name = "seqpacket";
#endif
#ifdef SOCK_RAW
            else if (type == SOCK_RAW) name = "raw";
#endif
            return tandem_str_new(name, strlen(name));
        }
        case M_NET_IS_CONNECTED: {
            // getpeername answers only for a socket that has a peer, which is
            // exactly the question: a listener has none and answers false.
            int fd = (int)num_arg(a0, -1);
            struct sockaddr_storage ss;
            socklen_t len = sizeof ss;
            if (getpeername(fd, (struct sockaddr *)&ss, &len) == 0) return V_TRUE;
            if (errno == ENOTCONN) return V_FALSE;
            net_errno("net.isConnected");
            return V_UNDEF;
        }
        case M_NET_AVAILABLE: {
            int fd = (int)num_arg(a0, -1);
            int waiting = 0;
            if (ioctl(fd, FIONREAD, &waiting) != 0) net_errno("net.available");
            return from_double((double)waiting);
        }
        case M_NET_SEND_BYTES: {
            int fd = (int)num_arg(a0, -1);
            unsigned char *owned = NULL;
            size_t len = 0;
            const unsigned char *bytes = net_bytes(a1, &owned, &len, "net.sendBytes");
            size_t sent = tcp_send_all(fd, (const char *)bytes, len);
            free(owned);
            return from_double((double)sent);
        }
        case M_NET_RECV_BYTES: {
            int fd = (int)num_arg(a0, -1);
            double want = num_arg(a1, 65536);
            if (want < 1) want = 1;
            if (want > (double)(16 << 20)) want = (double)(16 << 20);
            char *buf = (char *)malloc((size_t)want);
            if (!buf) tandem_panic("out of memory", 0, 0);
            long n = tcp_recv_named(fd, buf, (size_t)want, "net.recvBytes");
            Value out = tandem_array_new((size_t)n);
            for (long i = 0; i < n; i++)
                tandem_array_push(out, from_double((double)(unsigned char)buf[i]));
            free(buf);
            return out;
        }
        default:
            tandem_panic("Type error: unknown net method", 0, 0);
            return V_UNDEF;
    }
}

Value tandem_http_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                         Value a3, Value a4, Value a5) {
    (void)a4;
    (void)a5;
    switch (id) {
        case M_HTTP_REQUEST: {
            Str *method = str_arg(a0);
            Str *url = str_arg(a1);
            Value headers = argc >= 3 ? a2 : V_UNDEF;
            Value body = argc >= 4 ? a3 : V_UNDEF;
            Value options = argc >= 5 ? a4 : V_UNDEF;
            return http_request(method->data, url->data, headers, body, options);
        }
        case M_HTTP_GET: {
            Str *url = str_arg(a0);
            Value headers = argc >= 2 ? a1 : V_UNDEF;
            Value options = argc >= 3 ? a2 : V_UNDEF;
            return http_request("GET", url->data, headers, V_UNDEF, options);
        }
        case M_HTTP_POST: {
            Str *url = str_arg(a0);
            Value body = argc >= 2 ? a1 : V_UNDEF;
            Value headers = argc >= 3 ? a2 : V_UNDEF;
            Value options = argc >= 4 ? a3 : V_UNDEF;
            return http_request("POST", url->data, headers, body, options);
        }
        case M_HTTP_LISTEN: {
            int port = resolve_port(a0);
            Str *host = argc >= 2 && a1 != V_UNDEF ? str_arg(a1) : NULL;
            return from_double((double)tcp_listen(host ? host->data : "127.0.0.1",
                                                  port, "http.listen"));
        }
        case M_HTTP_SERVE_ONCE: {
            int fd = (int)num_arg(a0, -1);
            const char *cert = argc >= 3 && a2 != V_UNDEF ? str_arg(a2)->data : NULL;
            const char *key = argc >= 4 && a3 != V_UNDEF ? str_arg(a3)->data : NULL;
            if (cert && !key)
                tandem_panic("http.serveOnce: a certificate needs a private key",
                             0, 0);
            HttpOptions opts = http_options(argc >= 5 ? a4 : V_UNDEF);
            return http_serve_once(fd, a1, cert, key, &opts);
        }
        case M_HTTP_SERVE: {
            int fd = (int)num_arg(a0, -1);
            const char *cert = argc >= 3 && a2 != V_UNDEF ? str_arg(a2)->data : NULL;
            const char *key = argc >= 4 && a3 != V_UNDEF ? str_arg(a3)->data : NULL;
            if (cert && !key)
                tandem_panic("http.serve: a certificate needs a private key", 0, 0);
            HttpOptions opts = http_options(argc >= 5 ? a4 : V_UNDEF);
            for (;;) {
                http_serve_once(fd, a1, cert, key, &opts);
                if (tandem_exception_flag) return V_UNDEF;
            }
        }
        case M_HTTP_VALIDATE_HEADER_NAME: {
            check_header_name(str_arg(a0));
            return V_UNDEF;
        }
        case M_HTTP3_IS_VALID_HEADER_NAME:
            return header_name_is_valid(str_arg(a0)) ? V_TRUE : V_FALSE;
        case M_HTTP3_IS_VALID_HEADER_VALUE:
            return header_value_is_valid(a0) ? V_TRUE : V_FALSE;
        case M_HTTP_FORMAT_SET_COOKIE:
            return format_set_cookie_header(str_arg(a0), a1, argc >= 3 ? a2 : V_UNDEF);
        case M_HTTP_PARSE_SET_COOKIE:
            return parse_set_cookie_header(str_arg(a0));
        case M_HTTP_HEADER:
            return header_get(a0, str_arg(a1));
        case M_HTTP_PARSE_COOKIE:
            return parse_cookie_header(str_arg(a0));
        case M_HTTP_PARSE_DATE_HEADER:
            return from_double(parse_http_date(str_arg(a0)->data));
        case M_HTTP_DATE_HEADER: {
            double ms;
            if (argc >= 1) {
                ms = num_arg(a0, 0);
            } else {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ms = (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
            }
            char text[32];
            format_http_date(ms, text);
            return tandem_str_new(text, strlen(text));
        }
        case M_HTTP_VALIDATE_HEADER_VALUE: {
            Str *name = str_arg(a0);
            check_header_value(name, a1);
            return V_UNDEF;
        }
        case M_HTTP_STATUS_TEXT: {
            const char *text = status_reason((int)num_arg(a0, -1));
            if (!text) return V_UNDEF;
            return tandem_str_new(text, strlen(text));
        }
        case M_HTTP_URL_ENCODE:
            return url_encode(a0);
        case M_HTTP_URL_DECODE:
            return url_decode(a0);
        case M_HTTP_PUT:
        case M_HTTP_PATCH: {
            Str *url = str_arg(a0);
            Value body = argc >= 2 ? a1 : V_UNDEF;
            Value headers = argc >= 3 ? a2 : V_UNDEF;
            Value options = argc >= 4 ? a3 : V_UNDEF;
            return http_request(id == M_HTTP_PUT ? "PUT" : "PATCH", url->data,
                                headers, body, options);
        }
        case M_HTTP_DELETE: {
            Str *url = str_arg(a0);
            return http_request("DELETE", url->data, argc >= 2 ? a1 : V_UNDEF,
                                V_UNDEF, argc >= 3 ? a2 : V_UNDEF);
        }
        case M_HTTP_HEAD: {
            Str *url = str_arg(a0);
            return http_request("HEAD", url->data, argc >= 2 ? a1 : V_UNDEF,
                                V_UNDEF, argc >= 3 ? a2 : V_UNDEF);
        }
        default:
            tandem_panic("Type error: unknown http method", 0, 0);
            return V_UNDEF;
    }
}

Value tandem_ws_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5) {
    (void)a3;
    (void)a4;
    (void)a5;
    switch (id) {
        case M_WS_CONNECT:
            return ws_connect(a0, argc >= 2 ? a1 : V_UNDEF,
                              argc >= 3 ? a2 : V_UNDEF);
        case M_WS_ACCEPT:
            return ws_accept(a0, argc >= 2 ? a1 : V_UNDEF,
                             argc >= 3 ? a2 : V_UNDEF,
                             argc >= 4 ? a3 : V_UNDEF);
        case M_WS_ACCEPT_REQUEST:
            return ws_accept_request(a0, a1, argc >= 3 ? a2 : V_UNDEF);
        case M_WS_SEND:
            return ws_send(a0, a1, WS_TEXT);
        case M_WS_SEND_BINARY:
            return ws_send(a0, a1, WS_BINARY);
        case M_WS_RECV:
            return ws_recv(a0, argc >= 2 ? a1 : V_UNDEF);
        case M_WS_PING: {
            WsConn *w = ws_find((int)num_arg(a0, -1));
            if (!w) tandem_panic("ws.ping: not a WebSocket connection", 0, 0);
            ws_write_frame(w, WS_PING, "", 0);
            return V_UNDEF;
        }
        case M_WS_CLOSE:
            return ws_close(a0, argc - 1, a1, a2);
        case M_WS_IS_OPEN: {
            WsConn *w = ws_find((int)num_arg(a0, -1));
            return w && !w->closed ? V_TRUE : V_FALSE;
        }
        default:
            tandem_panic("Type error: unknown ws method", 0, 0);
            return V_UNDEF;
    }
}
