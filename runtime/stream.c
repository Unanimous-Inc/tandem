// Tandem runtime: chunked stream I/O over a file descriptor.
//
// Every other read in the runtime is whole-buffer: fs.readFile allocates the
// file, and a socket body arrives as one string. This is the minimal honest
// alternative: a reader handle with a fixed chunk size that returns one chunk
// per read(2) and null at EOF, and a writer handle that accumulates small
// pieces in a buffer and writes them out on flush.
//
// A handle is an opaque positive number; the fd stays the caller's to close.
// There is deliberately no Stream class, no piping and no backpressure: see
// README's built-ins section for the contract.

#include "tandem.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define STREAM_MAX_HANDLES 64
#define STREAM_DEFAULT_SIZE 65536u
#define STREAM_MAX_SIZE (16u << 20)

typedef struct {
    bool open;
    bool writer;
    int fd;
    size_t size;          // reader: bytes per chunk; writer: buffer capacity
    unsigned char *buf;   // writer only, `size` bytes
    size_t len;           // writer only, bytes pending
    double total;         // bytes read or written through this handle
} Stream;

static Stream g_streams[STREAM_MAX_HANDLES];

static const char *stream_errno_name(int e) {
    switch (e) {
        case EBADF: return "EBADF";
        case EINVAL: return "EINVAL";
        case EIO: return "EIO";
        case ENOMEM: return "ENOMEM";
        case ENOSPC: return "ENOSPC";
        case EPIPE: return "EPIPE";
        case EAGAIN: return "EAGAIN";
        case ESPIPE: return "ESPIPE";
        case EFBIG: return "EFBIG";
        case EROFS: return "EROFS";
        case EINTR: return "EINTR";
        default: return "EIO";
    }
}

// Errors are thrown, not panicked, so a program can retry a short read or
// report a closed descriptor after the fact. A descriptor that is closed under
// a handle is the case that matters: fs.close does not know about handles.
static Value stream_fail(const char *op, int fd, int err) {
    char buf[192];
    snprintf(buf, sizeof buf, "%s: %s, %s on fd %d", stream_errno_name(err),
             strerror(err), op, fd);
    tandem_throw(tandem_error_new(buf));
    return V_UNDEF;
}

static Value stream_type_error(const char *what) {
    char buf[192];
    snprintf(buf, sizeof buf, "Type error: %s", what);
    tandem_throw(tandem_error_new(buf));
    return V_UNDEF;
}

static Value stream_range_error(const char *what) {
    char buf[192];
    snprintf(buf, sizeof buf, "Range error: %s", what);
    tandem_throw(tandem_error_new(buf));
    return V_UNDEF;
}

static bool handle_of(Value v, const char *op, Stream **out) {
    char what[160];
    if (!is_num(v)) {
        snprintf(what, sizeof what, "%s expects a handle from stream.reader or stream.writer", op);
        stream_type_error(what);
        return false;
    }
    double d = to_double(v);
    int h = d >= 1 && d <= STREAM_MAX_HANDLES ? (int)d : 0;
    if (h == 0 || (double)h != d || !g_streams[h - 1].open) {
        snprintf(what, sizeof what, "%s got a handle that is not open", op);
        stream_range_error(what);
        return false;
    }
    *out = &g_streams[h - 1];
    return true;
}

// Writes everything buffered, retrying on EINTR and following short writes.
// The buffer is emptied only once every byte has gone out, so a failed flush
// leaves the data where a retry can find it.
static bool flush_pending(Stream *st, const char *op) {
    size_t off = 0;
    while (off < st->len) {
        ssize_t n = write(st->fd, st->buf + off, st->len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            int err = errno;
            // Keep the unwritten bytes and report; a caller that retries
            // flush() picks up exactly where this failed.
            memmove(st->buf, st->buf + off, st->len - off);
            st->len -= off;
            st->total += (double)off;
            stream_fail(op, st->fd, err);
            return false;
        }
        if (n == 0) {
            // A descriptor that accepts nothing is not writable any more.
            stream_fail(op, st->fd, EIO);
            return false;
        }
        off += (size_t)n;
    }
    st->total += (double)off;
    st->len = 0;
    return true;
}

static Value stream_open(int argc, Value fdv, Value sizev, bool writer,
                         const char *op) {
    if (!is_num(fdv))
        return stream_type_error(writer ? "stream.writer expects a file descriptor"
                                        : "stream.reader expects a file descriptor");
    double d = to_double(fdv);
    int fd = d >= 0 && d <= 1e9 ? (int)d : -1;
    if (fd < 0 || (double)fd != d)
        return stream_range_error(writer ? "stream.writer needs a file descriptor >= 0"
                                         : "stream.reader needs a file descriptor >= 0");

    size_t size = STREAM_DEFAULT_SIZE;
    if (argc > 1 && sizev != V_UNDEF) {
        if (!is_num(sizev))
            return stream_type_error(writer ? "stream.writer buffer size expects a number"
                                            : "stream.reader chunk size expects a number");
        double s = to_double(sizev);
        if (!(s >= 1 && s <= (double)STREAM_MAX_SIZE) || s != (double)(size_t)s) {
            char msg[128];
            snprintf(msg, sizeof msg, "the stream buffer size must be 1..%u bytes",
                     STREAM_MAX_SIZE);
            return stream_range_error(msg);
        }
        size = (size_t)s;
    }

    int slot = -1;
    for (int i = 0; i < STREAM_MAX_HANDLES; i++) {
        if (!g_streams[i].open) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        char msg[96];
        snprintf(msg, sizeof msg, "%d stream handles are already open", STREAM_MAX_HANDLES);
        return stream_range_error(msg);
    }

    Stream *st = &g_streams[slot];
    memset(st, 0, sizeof *st);
    st->writer = writer;
    st->fd = fd;
    st->size = size;
    if (writer) {
        st->buf = (unsigned char *)malloc(size);
        if (!st->buf) return stream_fail(op, fd, ENOMEM);
    }
    st->open = true;
    return from_double((double)(slot + 1));
}

// One chunk per call: whatever one read(2) returns, which is the whole chunk
// for a regular file and any prefix of it for a pipe or a socket. Null means
// end of file; an error is thrown rather than reported as EOF, so a truncated
// body cannot look like a complete one.
static Value stream_read(Value hv) {
    Stream *st = NULL;
    if (!handle_of(hv, "stream.read", &st)) return V_UNDEF;
    if (st->writer)
        return stream_type_error("stream.read needs a reader handle, not a writer");

    Str *s = tandem_str_alloc(st->size);
    ssize_t n;
    do {
        n = read(st->fd, s->data, st->size);
    } while (n < 0 && errno == EINTR);
    if (n < 0) return stream_fail("stream.read", st->fd, errno);
    if (n == 0) return V_NULL;

    s->len = (uint32_t)n;
    s->data[n] = 0;
    if (tandem_str_bytes_are_ascii(s->data, (size_t)n)) {
        s->cap |= STR_ASCII;
        s->cplen = (uint32_t)n;
    }
    st->total += (double)n;
    return ptr_value(s);
}

static Value stream_write(Value hv, Value data) {
    Stream *st = NULL;
    if (!handle_of(hv, "stream.write", &st)) return V_UNDEF;
    if (!st->writer)
        return stream_type_error("stream.write needs a writer handle, not a reader");

    Str *s = str_view(tandem_str_from_value(data));
    size_t off = 0;
    while (off < s->len) {
        if (st->len == st->size && !flush_pending(st, "stream.write")) return V_UNDEF;
        size_t room = st->size - st->len;
        size_t take = s->len - off < room ? s->len - off : room;
        memcpy(st->buf + st->len, s->data + off, take);
        st->len += take;
        off += take;
    }
    if (st->len == st->size && !flush_pending(st, "stream.write")) return V_UNDEF;
    return from_double((double)s->len);
}

static Value stream_flush(Value hv) {
    Stream *st = NULL;
    if (!handle_of(hv, "stream.flush", &st)) return V_UNDEF;
    if (!st->writer)
        return stream_type_error("stream.flush needs a writer handle, not a reader");
    double pending = (double)st->len;
    if (!flush_pending(st, "stream.flush")) return V_UNDEF;
    return from_double(pending);
}

// Flushes what a writer still holds, then gives the slot back. The descriptor
// is left open: it belongs to the caller, who may still have other uses for it.
static Value stream_close(Value hv) {
    Stream *st = NULL;
    if (!handle_of(hv, "stream.close", &st)) return V_UNDEF;
    if (st->writer && st->len && !flush_pending(st, "stream.close")) return V_UNDEF;
    free(st->buf);
    memset(st, 0, sizeof *st); // open = false, buf = NULL
    return V_UNDEF;
}

Value tandem_stream_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                           Value a3, Value a4, Value a5) {
    switch (id) {
        case M_STREAM_READER:
            return stream_open(argc, a0, a1, false, "stream.reader");
        case M_STREAM_WRITER:
            return stream_open(argc, a0, a1, true, "stream.writer");
        case M_STREAM_READ:
            return stream_read(a0);
        case M_STREAM_WRITE:
            return stream_write(a0, a1);
        case M_STREAM_FLUSH:
            return stream_flush(a0);
        case M_STREAM_CLOSE:
            return stream_close(a0);
        default:
            tandem_panic("Type error: unknown stream method", 0, 0);
            return V_UNDEF;
    }
}
