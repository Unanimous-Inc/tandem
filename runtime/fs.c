// The filesystem host object.
//
// Every operation is synchronous and backed by POSIX calls: the Node-shaped
// names (readFile, stat, rm, ...) are the synchronous forms, and their *Sync
// aliases are the same functions. The low-level open/read/write/lseek/close
// calls mirror C so a program can drop to descriptors when it needs to.
//
// Security choices:
//   - paths are checked for embedded NUL bytes before reaching the OS;
//   - every descriptor is opened close-on-exec (and O_NOFOLLOW is available
//     through flags or fs.O_NOFOLLOW);
//   - recursive removal walks directory descriptors with openat/unlinkat and
//     never follows a symlink;
//   - reads are bounded by the 32-bit string length and grow with overflow
//     checks; writes loop over short writes and EINTR;
//   - default permissions are 0666 (files) and 0777 (directories), so the
//     process umask still applies, and explicit modes are masked to 07777.
#define _GNU_SOURCE
#include "tandem.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#ifdef __APPLE__
#include <sys/mount.h>
#else
#include <sys/inotify.h>
#include <sys/statfs.h>
#endif
#include <sys/time.h>
#include <sys/types.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif
#ifndef O_SYNC
#define O_SYNC 0
#endif

#ifdef __APPLE__
// Darwin spells the stat timestamps *timespec.
#define st_atim st_atimespec
#define st_mtim st_mtimespec
#define st_ctim st_ctimespec
#endif

#define FS_CLOEXEC O_CLOEXEC
#define FS_PATH_MAX 4096
#define FS_MAX_DEPTH 1024
#define FS_CHUNK (128 * 1024)
#define FS_MAX_READ ((size_t)1 << 30)

#ifndef FICLONE
#define FICLONE 0x40049409
#endif
#define FS_COPY_EXCL 1
#define FS_COPY_FICLONE 2
#define FS_COPY_FICLONE_FORCE 4

// ---- errors --------------------------------------------------------------
//
// Errors are Tandem exceptions, not process exits: the generated code checks
// the pending-exception flag after every call and branches to the enclosing
// catch. The C helper that reports the error is usually several frames below
// the host-method entry point, so it parks the message and jumps back there;
// open directory streams registered on the guard stack are closed first.

typedef struct FsDirGuard {
    DIR *dir;
    struct FsDirGuard *prev;
} FsDirGuard;

// The exception boundary of the call currently running on the event-loop
// thread. A pointer, not a buffer, so async calls can nest their own boundary
// around argument validation.
static __thread FsDirGuard *fs_dir_guards;
static jmp_buf *fs_jmp;

// Worker threads run raw C only. They report errors by errno, never by
// touching Tandem values or the collector.
static __thread bool fs_worker_mode;
static __thread jmp_buf fs_worker_jmp;
static __thread int fs_worker_err;
// The operation and path a worker failed on, so a promise can name the entry
// that failed rather than only the call it came from: a recursive copy fails
// deep in a tree, and "cp 'tree/a/b/c.txt'" is the only useful answer.
static __thread char fs_worker_what[FS_PATH_MAX + 96];

static void fs_clear_guards(void) {
    while (fs_dir_guards) {
        FsDirGuard *g = fs_dir_guards;
        fs_dir_guards = g->prev;
        closedir(g->dir);
        free(g);
    }
}

static void fs_push_dir(DIR *d) {
    FsDirGuard *g = (FsDirGuard *)malloc(sizeof *g);
    if (!g) {
        closedir(d);
        if (fs_worker_mode) {
            fs_clear_guards();
            fs_worker_err = ENOMEM;
            longjmp(fs_worker_jmp, 1);
        }
        tandem_panic("Error: ENOMEM: out of memory", 0, 0);
    }
    g->dir = d;
    g->prev = fs_dir_guards;
    fs_dir_guards = g;
}

static void fs_pop_dir(void) {
    FsDirGuard *g = fs_dir_guards;
    if (!g) return;
    fs_dir_guards = g->prev;
    closedir(g->dir);
    free(g);
}

static const char *errno_code(int e) {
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
#ifdef ENODATA
        case ENODATA: return "ENODATA";
#endif
#ifdef EDQUOT
        case EDQUOT: return "EDQUOT";
#endif
#ifdef EOPNOTSUPP
        case EOPNOTSUPP: return "EOPNOTSUPP";
#endif
        default: return "EIO";
    }
}

static void fs_raise(const char *msg) {
    if (fs_worker_mode) {
        fs_clear_guards();
        fs_worker_err = EINVAL;
        longjmp(fs_worker_jmp, 1);
    }
    fs_clear_guards();
    tandem_throw(tandem_str_new(msg, strlen(msg)));
    if (fs_jmp) longjmp(*fs_jmp, 1);
    tandem_panic(msg, 0, 0);
}

static void fs_fail(const char *op, const char *what, int err) {
    if (fs_worker_mode) {
        fs_clear_guards();
        fs_worker_err = err;
        snprintf(fs_worker_what, sizeof fs_worker_what, "%s '%s'", op, what);
        longjmp(fs_worker_jmp, 1);
    }
    char buf[FS_PATH_MAX + 256];
    snprintf(buf, sizeof buf, "Error: %s: %s, %s '%s'", errno_code(err),
             strerror(err), op, what);
    fs_raise(buf);
}

static void fs_fail_fd(const char *op, int fd, int err) {
    char what[64];
    snprintf(what, sizeof what, "fd %d", fd);
    fs_fail(op, what, err);
}

static void fs_type_error(const char *what, const char *expected) {
    char buf[192];
    snprintf(buf, sizeof buf, "Type error: %s expects %s", what, expected);
    fs_raise(buf);
}

static void fs_range_error(const char *what) {
    char buf[192];
    snprintf(buf, sizeof buf, "Range error: %s is out of range", what);
    fs_raise(buf);
}

static void fs_need(int argc, int n, const char *name) {
    if (argc >= n) return;
    char buf[192];
    snprintf(buf, sizeof buf, "'%s' expects at least %d argument%s but got %d",
             name, n, n == 1 ? "" : "s", argc);
    fs_raise(buf);
}

// ---- argument conversion -------------------------------------------------

static Str *arg_str(Value v, const char *what) {
    if (!is_str(v)) fs_type_error(what, "a string");
    return str_view(v);
}

// Paths go to the kernel as C strings, so a NUL inside one would silently
// truncate it. Reject that instead of acting on a different path.
static const char *arg_path(Value v, const char *what) {
    Str *s = arg_str(v, what);
    if (memchr(s->data, 0, s->len)) {
        char buf[192];
        snprintf(buf, sizeof buf,
                 "Type error: %s contains a NUL byte", what);
        fs_raise(buf);
    }
    return s->data;
}

static double arg_num(Value v, const char *what) {
    if (!is_num(v)) fs_type_error(what, "a number");
    return to_double(v);
}

static int arg_int(Value v, const char *what, long min, long max) {
    double d = arg_num(v, what);
    if (!(d >= (double)min && d <= (double)max) || d != (double)(long)d)
        fs_range_error(what);
    return (int)d;
}

static int arg_fd(Value v, const char *what) {
    return arg_int(v, what, 0, INT_MAX);
}

static mode_t arg_mode(Value v, const char *what, mode_t def) {
    if (v == V_UNDEF) return def;
    return (mode_t)arg_int(v, what, 0, 07777);
}

static off_t arg_position(Value v, const char *what) {
    if (v == V_UNDEF) return (off_t)-1;
    double d = arg_num(v, what);
    if (!(d >= 0 && d <= (double)INT64_MAX) || d != (double)(off_t)d)
        fs_range_error(what);
    return (off_t)d;
}

static off_t arg_offset(Value v, const char *what) {
    double d = arg_num(v, what);
    if (!(d >= -9.0e18 && d <= 9.0e18) || d != (double)(off_t)d)
        fs_range_error(what);
    return (off_t)d;
}

static off_t arg_length(Value v, const char *what) {
    double d = arg_num(v, what);
    if (!(d >= 0 && d <= 9.0e18) || d != (double)(off_t)d)
        fs_range_error(what);
    return (off_t)d;
}

// Options may be a boolean, a number (mode) or an object.
static bool opt_has(Value opts, const char *key) {
    return is_objmap(opts) && tandem_objmap_has(opts, key);
}

static Value opt_get(Value opts, const char *key) {
    return tandem_objmap_get(opts, key, 0, 0);
}

static bool opt_bool(Value opts, const char *key, bool def) {
    if (opt_has(opts, key)) return tandem_truthy(opt_get(opts, key));
    if (opts == V_UNDEF || is_objmap(opts)) return def;
    return tandem_truthy(opts);
}

// ---- open flags ----------------------------------------------------------

// Node's flag strings.
static int string_flags(const char *s) {
    int f;
    if (!strcmp(s, "r")) f = O_RDONLY;
    else if (!strcmp(s, "rs") || !strcmp(s, "sr")) f = O_RDONLY | O_SYNC;
    else if (!strcmp(s, "r+")) f = O_RDWR;
    else if (!strcmp(s, "rs+") || !strcmp(s, "sr+")) f = O_RDWR | O_SYNC;
    else if (!strcmp(s, "w")) f = O_WRONLY | O_CREAT | O_TRUNC;
    else if (!strcmp(s, "wx") || !strcmp(s, "xw"))
        f = O_WRONLY | O_CREAT | O_TRUNC | O_EXCL;
    else if (!strcmp(s, "w+")) f = O_RDWR | O_CREAT | O_TRUNC;
    else if (!strcmp(s, "wx+") || !strcmp(s, "xw+"))
        f = O_RDWR | O_CREAT | O_TRUNC | O_EXCL;
    else if (!strcmp(s, "a")) f = O_WRONLY | O_CREAT | O_APPEND;
    else if (!strcmp(s, "ax") || !strcmp(s, "xa"))
        f = O_WRONLY | O_CREAT | O_APPEND | O_EXCL;
    else if (!strcmp(s, "a+")) f = O_RDWR | O_CREAT | O_APPEND;
    else if (!strcmp(s, "ax+") || !strcmp(s, "xa+"))
        f = O_RDWR | O_CREAT | O_APPEND | O_EXCL;
    else if (!strcmp(s, "as") || !strcmp(s, "sa"))
        f = O_WRONLY | O_CREAT | O_APPEND | O_SYNC;
    else if (!strcmp(s, "as+") || !strcmp(s, "sa+"))
        f = O_RDWR | O_CREAT | O_APPEND | O_SYNC;
    else return -1;
    return f;
}

static int arg_flags(Value v, const char *what) {
    int flags;
    if (v == V_UNDEF) {
        flags = O_RDONLY;
    } else if (is_str(v)) {
        Str *s = str_view(v);
        if (memchr(s->data, 0, s->len)) fs_type_error(what, "a valid flag string");
        flags = string_flags(s->data);
        if (flags < 0) {
            char buf[192];
            snprintf(buf, sizeof buf, "Type error: %s got invalid flags '%s'",
                     what, s->data);
            fs_raise(buf);
        }
    } else if (is_num(v)) {
        flags = arg_int(v, what, 0, INT_MAX);
    } else {
        fs_type_error(what, "a flag string or a number");
        flags = 0;
    }
    return flags | FS_CLOEXEC;
}

// The access(2) mode: a number (F_OK/R_OK/W_OK/X_OK bits) or "rwx" letters.
static int arg_access_mode(Value v) {
    if (v == V_UNDEF) return F_OK;
    if (is_num(v)) return arg_int(v, "fs.access mode", 0, 7);
    Str *s = arg_str(v, "fs.access mode");
    int mode = 0;
    for (uint32_t i = 0; i < s->len; i++) {
        switch (s->data[i]) {
            case 'r': mode |= R_OK; break;
            case 'w': mode |= W_OK; break;
            case 'x': mode |= X_OK; break;
            case 'f': case 'e': break;
            default: fs_type_error("fs.access mode", "\"r\", \"w\", \"x\" or a number");
        }
    }
    return mode;
}

// ---- values --------------------------------------------------------------

static Value str_value(const char *data, size_t len) {
    return tandem_str_new(data, len);
}

static Value number_array(const char *data, size_t len) {
    Value out = tandem_array_new(len);
    for (size_t i = 0; i < len; i++)
        tandem_array_push(out, from_double((double)(unsigned char)data[i]));
    return out;
}

static void obj_num(Value o, const char *key, double n) {
    tandem_objmap_set(o, key, from_double(n));
}

static void obj_bool(Value o, const char *key, bool b) {
    tandem_objmap_set(o, key, b ? V_TRUE : V_FALSE);
}

static void obj_str(Value o, const char *key, const char *s) {
    tandem_objmap_set(o, key, str_value(s, strlen(s)));
}

// The name for a directory entry's own type, from the directory read. A
// filesystem that does not record one answers DT_UNKNOWN and the caller stats
// that entry instead.
static const char *dtype_name(unsigned char t) {
    switch (t) {
        case DT_REG: return "file";
        case DT_DIR: return "dir";
        case DT_LNK: return "symlink";
        case DT_FIFO: return "fifo";
        case DT_SOCK: return "socket";
        case DT_BLK: return "block";
        case DT_CHR: return "char";
        default: return "unknown";
    }
}

static bool dtype_is_known(unsigned char t) {
    return t == DT_REG || t == DT_DIR || t == DT_LNK || t == DT_FIFO || t == DT_SOCK ||
           t == DT_BLK || t == DT_CHR;
}

static const char *type_name(mode_t m) {
    if (S_ISREG(m)) return "file";
    if (S_ISDIR(m)) return "dir";
    if (S_ISLNK(m)) return "symlink";
    if (S_ISFIFO(m)) return "fifo";
    if (S_ISSOCK(m)) return "socket";
    if (S_ISBLK(m)) return "block";
    if (S_ISCHR(m)) return "char";
    return "unknown";
}

static double ms_of(const struct timespec *ts) {
    return (double)ts->tv_sec * 1000.0 + (double)ts->tv_nsec / 1e6;
}

static Value stat_object(const struct stat *st) {
    Value o = tandem_objmap_new();
    obj_num(o, "dev", (double)st->st_dev);
    obj_num(o, "ino", (double)st->st_ino);
    obj_num(o, "mode", (double)st->st_mode);
    obj_num(o, "nlink", (double)st->st_nlink);
    obj_num(o, "uid", (double)st->st_uid);
    obj_num(o, "gid", (double)st->st_gid);
    obj_num(o, "rdev", (double)st->st_rdev);
    obj_num(o, "size", (double)st->st_size);
    obj_num(o, "blksize", (double)st->st_blksize);
    obj_num(o, "blocks", (double)st->st_blocks);
    obj_num(o, "atimeMs", ms_of(&st->st_atim));
    obj_num(o, "mtimeMs", ms_of(&st->st_mtim));
    obj_num(o, "ctimeMs", ms_of(&st->st_ctim));
    obj_num(o, "atime", (double)st->st_atim.tv_sec);
    obj_num(o, "mtime", (double)st->st_mtim.tv_sec);
    obj_num(o, "ctime", (double)st->st_ctim.tv_sec);
    obj_str(o, "type", type_name(st->st_mode));
    obj_bool(o, "isFile", S_ISREG(st->st_mode));
    obj_bool(o, "isDirectory", S_ISDIR(st->st_mode));
    obj_bool(o, "isSymbolicLink", S_ISLNK(st->st_mode));
    obj_bool(o, "isFIFO", S_ISFIFO(st->st_mode));
    obj_bool(o, "isSocket", S_ISSOCK(st->st_mode));
    obj_bool(o, "isBlockDevice", S_ISBLK(st->st_mode));
    obj_bool(o, "isCharacterDevice", S_ISCHR(st->st_mode));
    return o;
}

// ---- reading and writing files ------------------------------------------

static Value read_file_value(const char *path, bool as_bytes) {
    int fd = open(path, O_RDONLY | FS_CLOEXEC);
    if (fd < 0) fs_fail("open", path, errno);

    struct stat st;
    if (fstat(fd, &st) != 0) {
        int err = errno;
        close(fd);
        fs_fail("fstat", path, err);
    }

    size_t cap = 4096;
    if (S_ISREG(st.st_mode) && st.st_size > 0) {
        if ((uint64_t)st.st_size >= (uint64_t)UINT32_MAX) {
            close(fd);
            fs_fail("read", path, EFBIG);
        }
        cap = (size_t)st.st_size + 1;
    }
    char *buf = (char *)malloc(cap);
    if (!buf) {
        close(fd);
        fs_fail("read", path, ENOMEM);
    }

    size_t len = 0;
    for (;;) {
        // Keep one byte of headroom so the final string stays NUL terminated.
        if (cap - len < 2) {
            size_t next = cap * 2;
            if (next <= cap || next > (size_t)UINT32_MAX) next = (size_t)UINT32_MAX;
            if (next <= len + 1) {
                free(buf);
                close(fd);
                fs_fail("read", path, EFBIG);
            }
            char *grown = (char *)realloc(buf, next);
            if (!grown) {
                free(buf);
                close(fd);
                fs_fail("read", path, ENOMEM);
            }
            buf = grown;
            cap = next;
        }
        ssize_t n = read(fd, buf + len, cap - len - 1);
        if (n < 0) {
            if (errno == EINTR) continue;
            int err = errno;
            free(buf);
            close(fd);
            fs_fail("read", path, err);
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    close(fd);

    Value out = as_bytes ? number_array(buf, len) : str_value(buf, len);
    free(buf);
    return out;
}

// ---- scanning reads ------------------------------------------------------
//
// A directory walk reads tens of thousands of small files and keeps one at a
// time, so what surrounds the bytes dominates: fs.readFile allocates a scratch
// buffer, reads into it, copies it into a fresh string and frees the buffer,
// which is two allocations and two passes over every file. fs.scanLoad reads a
// regular file straight into the string it hands back (fstat gives the length
// first), so the bytes are written once, into the object that outlives them. A
// file whose length is not known up front -- an empty regular file, a pipe,
// /proc -- is collected in one shared block that grows by doubling and is kept
// for the next such file instead of being allocated per file. fs.scanRelease
// gives that block back.
//
// A scan string is an ordinary string: it may be kept across later scans, which
// is why two of them never share bytes.

static char *scan_shared;
static size_t scan_shared_cap;

// Grow the shared block to at least `need` bytes, doubling from 64 KiB.
static void scan_shared_reserve(size_t need, const char *path) {
    if (scan_shared_cap >= need) return;
    size_t cap = scan_shared_cap ? scan_shared_cap : (size_t)64 * 1024;
    while (cap < need) {
        size_t next = cap * 2;
        if (next <= cap) {
            cap = need;
            break;
        }
        cap = next;
    }
    if (cap > (size_t)UINT32_MAX) fs_fail("read", path, EFBIG);
    char *grown = (char *)realloc(scan_shared, cap);
    if (!grown) fs_fail("read", path, ENOMEM);
    scan_shared = grown;
    scan_shared_cap = cap;
}

// Read to end of file into the shared block, after `prefix` bytes that are
// already in hand, and make a string of the result.
static Value scan_read_tail(int fd, const char *path, const char *prefix,
                            size_t prefix_len) {
    size_t len = 0;
    scan_shared_reserve(prefix_len + 1, path);
    if (prefix_len) {
        memcpy(scan_shared, prefix, prefix_len);
        len = prefix_len;
    }
    for (;;) {
        if (scan_shared_cap == len) scan_shared_reserve(len + 1, path);
        ssize_t n = read(fd, scan_shared + len, scan_shared_cap - len);
        if (n < 0) {
            if (errno == EINTR) continue;
            fs_fail("read", path, errno);
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    return tandem_str_new(scan_shared, len);
}

static Value scan_load_value(const char *path) {
    int fd = open(path, O_RDONLY | FS_CLOEXEC);
    if (fd < 0) fs_fail("open", path, errno);

    struct stat st;
    if (fstat(fd, &st) != 0) {
        int err = errno;
        close(fd);
        fs_fail("fstat", path, err);
    }

    if (S_ISREG(st.st_mode) && st.st_size > 0) {
        if ((uint64_t)st.st_size >= (uint64_t)UINT32_MAX) {
            close(fd);
            fs_fail("read", path, EFBIG);
        }
        size_t size = (size_t)st.st_size;
        Str *s = tandem_str_alloc(size);
        size_t len = 0;
        while (len < size) {
            ssize_t n = read(fd, s->data + len, size - len);
            if (n < 0) {
                if (errno == EINTR) continue;
                int err = errno;
                close(fd);
                fs_fail("read", path, err);
            }
            if (n == 0) break;
            len += (size_t)n;
        }
        if (len == size) {
            // The file may have grown since fstat: one byte past the reported
            // end answers that, and the rest goes the buffered way.
            char probe;
            ssize_t n;
            do {
                n = read(fd, &probe, 1);
            } while (n < 0 && errno == EINTR);
            if (n < 0) {
                int err = errno;
                close(fd);
                fs_fail("read", path, err);
            }
            if (n > 0) {
                Value out = scan_read_tail(fd, path, &probe, 1);
                close(fd);
                return out;
            }
        }
        close(fd);
        s->len = (uint32_t)len;
        s->data[len] = 0;
        if (tandem_str_bytes_are_ascii(s->data, len)) s->cap |= STR_ASCII;
        return ptr_value(s);
    }

    Value out = scan_read_tail(fd, path, NULL, 0);
    close(fd);
    return out;
}

static void scan_release(void) {
    free(scan_shared);
    scan_shared = NULL;
    scan_shared_cap = 0;
}

// ---- parallel scans ------------------------------------------------------
//
// A walk reads tens of thousands of small files, and everything it does with a
// file -- open, read, find the needle in the bytes -- is plain C that needs no
// Value. None of it has to run on the event-loop thread, so each file becomes a
// job on the CPU class of the worker pool and several files are in flight at
// once. The loop thread turns the plain results into strings as they arrive.
//
// What crosses the boundary is a path, a needle and byte counts; what comes
// back is line numbers and offsets. A worker uses plain malloc and never the
// Tandem allocator: only the loop thread may touch the heap, because the
// allocator and the collector have no locking (docs/worker-pool.md).
//
// Matches are collected per file index and joined in file order, so the output
// is byte-identical to the same search made one file at a time -- completion
// order never reaches the result.

#define SCAN_WINDOW 64 // jobs kept queued; the pool's own queue bound

typedef struct {
    size_t line;  // 1-based
    uint32_t off; // byte offset of the line in the file
    uint32_t len; // line length in bytes, not counting the newline
} ScanLine;

typedef struct {
    char *buf; // the file's bytes; kept only when the file has a match
    size_t len;
    ScanLine *lines;
    uint32_t nlines, cap_lines;
    int err;             // errno from open/read, 0 for none
    const char *err_op;  // "open" or "read"
} ScanFile;

typedef struct {
    Value promise;
    char **paths;   // plain C copies: a worker must not read a Value
    size_t nfiles;
    char *needle;   // plain C copy of the pattern
    size_t nlen;
    ScanFile *files; // one result slot per path, indexed by file
    size_t next;     // next file to hand to a worker
    size_t inflight; // handed to the pool and not yet done
    size_t nerr;     // files that could not be read
    size_t bad_file; // the lowest index among them
} ScanBatch;

typedef struct {
    TandemPoolJob job;
    ScanBatch *batch;
    size_t index;
} ScanJob;

static void scan_batch_join(ScanBatch *b);
static void scan_batch_topup(ScanBatch *b);
static void scan_file_done(void *arg);

// Read the whole descriptor into a fresh block. Returns 0, or an errno.
static int scan_read_all(int fd, char **out, size_t *out_len) {
    struct stat st;
    if (fstat(fd, &st) != 0) return errno;

    size_t cap = 64 * 1024;
    if (S_ISREG(st.st_mode) && st.st_size > 0) {
        // One byte of headroom so the final read is the one that reports EOF.
        uint64_t want = (uint64_t)st.st_size + 1;
        if (want > (uint64_t)UINT32_MAX) return EFBIG;
        cap = (size_t)want;
    }

    char *buf = (char *)malloc(cap);
    if (!buf) return ENOMEM;
    size_t len = 0;
    for (;;) {
        if (len == cap) {
            if (cap >= (size_t)UINT32_MAX) {
                free(buf);
                return EFBIG;
            }
            size_t next = cap * 2;
            if (next > (size_t)UINT32_MAX) next = (size_t)UINT32_MAX;
            char *grown = (char *)realloc(buf, next);
            if (!grown) {
                free(buf);
                return ENOMEM;
            }
            buf = grown;
            cap = next;
        }
        ssize_t n = read(fd, buf + len, cap - len);
        if (n < 0) {
            if (errno == EINTR) continue;
            int err = errno;
            free(buf);
            return err;
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    *out = buf;
    *out_len = len;
    return 0;
}

static int scan_line_push(ScanFile *f, size_t line, uint32_t off, uint32_t len) {
    if (f->nlines == f->cap_lines) {
        uint32_t cap = f->cap_lines ? f->cap_lines * 2 : 8;
        ScanLine *grown = (ScanLine *)realloc(f->lines, (size_t)cap * sizeof *grown);
        if (!grown) return ENOMEM;
        f->lines = grown;
        f->cap_lines = cap;
    }
    f->lines[f->nlines].line = line;
    f->lines[f->nlines].off = off;
    f->lines[f->nlines].len = len;
    f->nlines++;
    return 0;
}

// The per-line half of a scan: a line is what split("\n") would produce, so a
// trailing newline yields a last, empty line, and a file with a NUL byte is
// skipped whole. Returns 0 or an errno (ENOMEM only).
static int scan_lines(ScanFile *f, const char *needle, size_t nlen) {
    if (f->len == 0) return 0;
    // The same two cheap tests, in the same order, that a per-file walk makes:
    // no needle bytes anywhere, or a binary file.
    if (nlen && !tandem_find_bytes(f->buf, f->len, needle, nlen)) return 0;
    if (memchr(f->buf, 0, f->len)) return 0;

    const char *p = f->buf;
    const char *end = f->buf + f->len;
    size_t line = 0;
    for (;;) {
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        size_t len = nl ? (size_t)(nl - p) : (size_t)(end - p);
        if (nlen == 0 || tandem_find_bytes(p, len, needle, nlen)) {
            int err = scan_line_push(f, line + 1, (uint32_t)(p - f->buf),
                                     (uint32_t)len);
            if (err) return err;
        }
        if (!nl) break;
        p = nl + 1;
        line++;
    }
    return 0;
}

// Runs on a worker thread: plain C only, no Values, no Tandem allocation.
static void scan_file_work(ScanBatch *b, size_t index) {
    ScanFile *f = &b->files[index];
    int fd = open(b->paths[index], O_RDONLY | FS_CLOEXEC);
    if (fd < 0) {
        f->err = errno;
        f->err_op = "open";
        return;
    }
    int err = scan_read_all(fd, &f->buf, &f->len);
    close(fd);
    if (err) {
        f->err = err;
        f->err_op = "read";
        return;
    }
    err = scan_lines(f, b->needle, b->nlen);
    if (err) {
        f->err = err;
        f->err_op = "read";
        free(f->buf);
        f->buf = NULL;
        f->len = 0;
    }
    if (f->nlines == 0) {
        free(f->buf);
        f->buf = NULL;
        free(f->lines);
        f->lines = NULL;
        f->cap_lines = 0;
    }
}

static void scan_job_run(void *arg) {
    ScanJob *s = (ScanJob *)arg;
    scan_file_work(s->batch, s->index);
}

// The event-loop thread's half: hand out as many files as the pool will take,
// and finish when the last one is back.
static void scan_batch_topup(ScanBatch *b) {
    while (b->next < b->nfiles && b->inflight < SCAN_WINDOW) {
        size_t index = b->next;
        ScanJob *s = (ScanJob *)calloc(1, sizeof *s);
        if (s) {
            s->batch = b;
            s->index = index;
            s->job.run = scan_job_run;
            s->job.done = scan_file_done;
            s->job.arg = s;
            s->job.keep = b->promise;
            if (tandem_pool_submit(TANDEM_POOL_CPU, &s->job)) {
                b->next++;
                b->inflight++;
                continue;
            }
            free(s);
        }
        // The queue is full, or the pool could not start a worker: scan this
        // file here rather than stall, so the walk always makes progress.
        b->next++;
        scan_file_work(b, index);
    }
    if (b->inflight == 0 && b->next >= b->nfiles) scan_batch_join(b);
}

static void scan_file_done(void *arg) {
    ScanJob *s = (ScanJob *)arg;
    ScanBatch *b = s->batch;
    b->inflight--;
    if (b->files[s->index].err) {
        b->nerr++;
        if (b->nerr == 1 || s->index < b->bad_file) b->bad_file = s->index;
    }
    free(s);
    scan_batch_topup(b);
}

static void scan_batch_free(ScanBatch *b) {
    for (size_t i = 0; i < b->nfiles; i++) {
        free(b->paths[i]);
        free(b->files[i].buf);
        free(b->files[i].lines);
    }
    free(b->paths);
    free(b->files);
    free(b->needle);
    free(b);
}

// Build the result in file order, then free everything the scan held.
static void scan_batch_join(ScanBatch *b) {
    Value promise = b->promise;

    if (b->nerr) {
        // The same failure the synchronous reader reports, from the lowest
        // index that had one: which file broke must not depend on timing.
        const char *path = b->paths[b->bad_file];
        char msg[FS_PATH_MAX + 256];
        snprintf(msg, sizeof msg, "Error: %s: %s, %s '%s'",
                 errno_code(b->files[b->bad_file].err),
                 strerror(b->files[b->bad_file].err),
                 b->files[b->bad_file].err_op, path);
        Value err = tandem_str_new(msg, strlen(msg));
        scan_batch_free(b);
        tandem_promise_reject(promise, err);
        return;
    }

    Value matches = tandem_array_new(16);
    for (size_t i = 0; i < b->nfiles; i++) {
        ScanFile *f = &b->files[i];
        if (f->nlines == 0) continue;
        // One path string per matching file, shared by its matches.
        Value path = str_value(b->paths[i], strlen(b->paths[i]));
        for (uint32_t k = 0; k < f->nlines; k++) {
            Value m = tandem_objmap_new();
            tandem_objmap_set(m, "path", path);
            obj_num(m, "line", (double)f->lines[k].line);
            tandem_objmap_set(m, "text",
                              str_value(f->buf + f->lines[k].off, f->lines[k].len));
            tandem_array_push(matches, m);
        }
    }

    Value out = tandem_objmap_new();
    obj_num(out, "files", (double)b->nfiles);
    tandem_objmap_set(out, "matches", matches);
    scan_batch_free(b);
    tandem_promise_resolve(promise, out);
}

// A string contributes its bytes; an array contributes one byte per element.
static const unsigned char *arg_bytes(Value v, unsigned char **owned,
                                      size_t *len, const char *what) {
    *owned = NULL;
    if (is_str(v)) {
        Str *s = str_view(v);
        *len = s->len;
        return (const unsigned char *)s->data;
    }
    if (is_arr(v)) {
        double dn = tandem_array_length(v);
        if (dn < 0 || dn > (double)((size_t)-1) || dn != (double)(size_t)dn)
            fs_range_error(what);
        size_t n = (size_t)dn;
        unsigned char *buf = (unsigned char *)malloc(n ? n : 1);
        if (!buf) {
            char msg[128];
            snprintf(msg, sizeof msg, "Error: ENOMEM: out of memory, %s", what);
            fs_raise(msg);
        }
        for (size_t i = 0; i < n; i++) {
            double d = arg_num(tandem_array_get(v, (double)i), what);
            if (!(d >= 0 && d <= 255) || d != (double)(int)d) {
                free(buf);
                fs_range_error(what);
            }
            buf[i] = (unsigned char)d;
        }
        *len = n;
        *owned = buf;
        return buf;
    }
    fs_type_error(what, "a string or an array of bytes");
    return NULL;
}

// Returns bytes written, or -1 with errno preserved.
static ssize_t write_all(int fd, const unsigned char *p, size_t len, off_t pos) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = pos >= 0
                        ? pwrite(fd, p + done, len - done, pos + (off_t)done)
                        : write(fd, p + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) break;
        done += (size_t)n;
    }
    return (ssize_t)done;
}

static void write_file_value(const char *path, Value data, Value opts,
                             bool append) {
    // Validate and copy the payload before opening: a bad value must not
    // leave a truncated file (or an open descriptor) behind.
    unsigned char *owned = NULL;
    size_t len = 0;
    const unsigned char *bytes = arg_bytes(data, &owned, &len, "fs.write data");

    int flags = append ? (O_WRONLY | O_CREAT | O_APPEND)
                       : (O_WRONLY | O_CREAT | O_TRUNC);
    mode_t mode = 0666;
    if (is_objmap(opts)) {
        if (opt_has(opts, "mode")) mode = arg_mode(opt_get(opts, "mode"), "fs mode", 0666);
        if (opt_has(opts, "flag")) flags = arg_flags(opt_get(opts, "flag"), "fs flag");
    } else if (opts != V_UNDEF) {
        mode = arg_mode(opts, "fs mode", 0666);
    }
    flags |= FS_CLOEXEC;

    int fd = open(path, flags, mode);
    if (fd < 0) {
        int err = errno;
        free(owned);
        fs_fail("open", path, err);
    }

    ssize_t n = write_all(fd, bytes, len, (off_t)-1);
    int err = errno;
    free(owned);
    if (n < 0) {
        close(fd);
        fs_fail("write", path, err);
    }
    if (close(fd) != 0) fs_fail("close", path, errno);
}

// ---- directories ---------------------------------------------------------

// `created` says which half of "no error" happened: the directory was made, or
// it was already there and is a directory.
static int mkdir_one(const char *part, mode_t mode, bool *created) {
    if (mkdir(part, mode) == 0) {
        if (created) *created = true;
        return 0;
    }
    if (errno == EEXIST) {
        struct stat st;
        if (stat(part, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
        return EEXIST;
    }
    return errno;
}

// Recursive creation answers the first directory the call actually made, as
// Node does, or NULL when every part of the path already existed. The answer is
// a plain C string because this runs on the worker pool too, where a Tandem
// value cannot be built; the caller converts and frees it.
static char *mkdir_p(const char *path, mode_t mode) {
    size_t len = strlen(path);
    char *copy = (char *)malloc(len + 1);
    if (!copy) fs_fail("mkdir", path, ENOMEM);
    memcpy(copy, path, len + 1);

    // Trim trailing slashes, but keep a lone "/".
    while (len > 1 && copy[len - 1] == '/') copy[--len] = 0;

    int err = 0;
    char *first = NULL;
    for (char *p = copy + 1; *p && !err; p++) {
        if (*p != '/') continue;
        *p = 0;
        bool made = false;
        err = mkdir_one(copy, mode, &made);
        if (!err && made && !first) {
            first = (char *)malloc(strlen(copy) + 1);
            if (!first) {
                *p = '/';
                free(copy);
                fs_fail("mkdir", path, ENOMEM);
            }
            strcpy(first, copy);
        }
        *p = '/';
    }
    if (!err) {
        bool made = false;
        err = mkdir_one(copy, mode, &made);
        if (!err && made && !first) {
            first = (char *)malloc(strlen(copy) + 1);
            if (!first) {
                free(copy);
                fs_fail("mkdir", path, ENOMEM);
            }
            strcpy(first, copy);
        }
    }
    free(copy);
    if (err) {
        free(first);
        fs_fail("mkdir", path, err);
    }
    return first;
}

// How a directory listing is asked for: bare names, an object per entry, or
// names and types in two parallel arrays.
typedef enum { READDIR_NAMES, READDIR_OBJECTS, READDIR_TYPES } ReaddirMode;

// The type of one entry, from the directory read when the filesystem records
// it and from a stat when it does not (DT_UNKNOWN). Returns false when the
// entry vanished between the read and the stat, which a caller skips.
static bool entry_type(DIR *d, const struct dirent *e, const char **name,
                       mode_t *mode) {
    *name = dtype_name(e->d_type);
    if (dtype_is_known(e->d_type)) return true;
    struct stat st;
    if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
        if (errno == ENOENT) {
            errno = 0;
            return false;
        }
        return false;
    }
    *name = type_name(st.st_mode);
    *mode = st.st_mode;
    return true;
}

static Value readdir_stream(DIR *d, const char *display, ReaddirMode mode) {
    Value out = tandem_array_new(16);
    // For READDIR_TYPES the types are collected beside the names and the two
    // arrays are wrapped at the end, so a walk does not allocate an object for
    // every entry it is about to reject.
    Value types = mode == READDIR_TYPES ? tandem_array_new(16) : V_UNDEF;
    errno = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (mode == READDIR_NAMES) {
            tandem_array_push(out, str_value(e->d_name, strlen(e->d_name)));
        } else {
            const char *kind = NULL;
            mode_t st_mode = 0;
            if (!entry_type(d, e, &kind, &st_mode)) continue;
            if (mode == READDIR_TYPES) {
                tandem_array_push(out, str_value(e->d_name, strlen(e->d_name)));
                tandem_array_push(types, str_value(kind, strlen(kind)));
            } else {
                Value o = tandem_objmap_new();
                obj_str(o, "name", e->d_name);
                obj_str(o, "type", kind);
                obj_bool(o, "isFile", !strcmp(kind, "file"));
                obj_bool(o, "isDirectory", !strcmp(kind, "dir"));
                obj_bool(o, "isSymbolicLink", !strcmp(kind, "symlink"));
                tandem_array_push(out, o);
            }
        }
        errno = 0;
    }
    if (errno) {
        int err = errno;
        closedir(d);
        fs_fail("readdir", display, err);
    }
    closedir(d);
    if (mode == READDIR_TYPES) {
        Value o = tandem_objmap_new();
        tandem_objmap_set(o, "names", out);
        tandem_objmap_set(o, "types", types);
        return o;
    }
    return out;
}

static Value readdir_value(const char *path, ReaddirMode mode) {
    DIR *d = opendir(path);
    if (!d) fs_fail("opendir", path, errno);
    return readdir_stream(d, path, mode);
}

// Reading from an open directory descriptor: dup shares the file offset, so
// fdopendir consumes the entries from where the descriptor is and the caller's
// descriptor stays open.
static Value readdir_fd_value(int fd, ReaddirMode mode) {
    int dupfd = dup(fd);
    if (dupfd < 0) fs_fail_fd("readdir", fd, errno);
    DIR *d = fdopendir(dupfd);
    if (!d) {
        int err = errno;
        close(dupfd);
        fs_fail_fd("readdir", fd, err);
    }
    char what[64];
    snprintf(what, sizeof what, "fd %d", fd);
    return readdir_stream(d, what, mode);
}

static void rm_try(int dfd, const char *name, int flags, bool force,
                   int max_retries, int retry_delay_ms) {
    for (int attempt = 0;; attempt++) {
        if (unlinkat(dfd, name, flags) == 0) return;
        int err = errno;
        if (force && err == ENOENT) return;
        bool retryable = err == EBUSY || err == ENOTEMPTY || err == EPERM ||
                         err == EACCES;
        if (!retryable || attempt >= max_retries)
            fs_fail(flags == AT_REMOVEDIR ? "rmdir" : "unlink", name, err);
        usleep((useconds_t)retry_delay_ms * 1000);
    }
}

// Remove one entry relative to dfd without ever following a symlink.
static void rm_entry(int dfd, const char *name, bool force, bool recursive,
                     int max_retries, int retry_delay_ms, int depth) {
    if (depth > FS_MAX_DEPTH) fs_fail("rm", name, ELOOP);
    struct stat st;
    if (fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
        if (force && errno == ENOENT) return;
        fs_fail("rm", name, errno);
    }
    if (!S_ISDIR(st.st_mode)) {
        rm_try(dfd, name, 0, force, max_retries, retry_delay_ms);
        return;
    }
    if (!recursive) fs_fail("rm", name, EISDIR);

    int fd = openat(dfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | FS_CLOEXEC);
    if (fd < 0) {
        if (force && errno == ENOENT) return;
        fs_fail("opendir", name, errno);
    }
    DIR *d = fdopendir(fd);
    if (!d) {
        int err = errno;
        close(fd);
        fs_fail("opendir", name, err);
    }
    fs_push_dir(d);
    errno = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        rm_entry(dirfd(d), e->d_name, force, true, max_retries, retry_delay_ms,
                 depth + 1);
        errno = 0;
    }
    if (errno) fs_fail("readdir", name, errno);
    fs_pop_dir();
    // The entry could have been swapped for a symlink while we walked it;
    // AT_REMOVEDIR then fails rather than deleting through it.
    rm_try(dfd, name, AT_REMOVEDIR, force, max_retries, retry_delay_ms);
}

// ---- copying -------------------------------------------------------------

static void copy_file_value(const char *src, const char *dst, int flags) {
    int in = open(src, O_RDONLY | FS_CLOEXEC);
    if (in < 0) fs_fail("open", src, errno);
    struct stat sst;
    if (fstat(in, &sst) != 0) {
        int err = errno;
        close(in);
        fs_fail("fstat", src, err);
    }
    if (S_ISDIR(sst.st_mode)) {
        close(in);
        fs_fail("copyfile", src, EISDIR);
    }

    // Do not truncate before checking that source and destination differ:
    // `copyFile(x, x)` must not empty x.
    int out = open(dst, O_WRONLY | O_CREAT | FS_CLOEXEC |
                            ((flags & 1) ? O_EXCL : 0),
                   sst.st_mode & 07777);
    if (out < 0) {
        int err = errno;
        close(in);
        fs_fail("open", dst, err);
    }
    struct stat dstst;
    if (fstat(out, &dstst) != 0) {
        int err = errno;
        close(in);
        close(out);
        fs_fail("fstat", dst, err);
    }
    if (sst.st_dev == dstst.st_dev && sst.st_ino == dstst.st_ino) {
        close(in);
        close(out);
        fs_fail("copyfile", dst, EINVAL);
    }
    if (ftruncate(out, 0) != 0) {
        int err = errno;
        close(in);
        close(out);
        fs_fail("ftruncate", dst, err);
    }

    // Copy-on-write where the filesystem supports it (reflink).
    bool cloned = false;
    if (flags & FS_COPY_FICLONE) {
        if (ioctl(out, FICLONE, in) == 0) {
            cloned = true;
        } else if (flags & FS_COPY_FICLONE_FORCE) {
            int err = errno;
            close(in);
            close(out);
            fs_fail("copyfile", dst, err);
        }
    }

    if (cloned) {
        close(in);
    } else {
        char *buf = (char *)malloc(FS_CHUNK);
        if (!buf) {
            close(in);
            close(out);
            fs_fail("copyfile", dst, ENOMEM);
        }
        for (;;) {
            ssize_t n = read(in, buf, FS_CHUNK);
            if (n < 0) {
                if (errno == EINTR) continue;
                int err = errno;
                free(buf);
                close(in);
                close(out);
                fs_fail("read", src, err);
            }
            if (n == 0) break;
            if (write_all(out, (unsigned char *)buf, (size_t)n, (off_t)-1) < 0) {
                int err = errno;
                free(buf);
                close(in);
                close(out);
                fs_fail("write", dst, err);
            }
        }
        free(buf);
        close(in);
    }
    if (fchmod(out, sst.st_mode & 07777) != 0) {
        int err = errno;
        close(out);
        fs_fail("fchmod", dst, err);
    }
    if (close(out) != 0) fs_fail("close", dst, errno);
}

static void cp_entry(const char *src, const char *dst, bool recursive,
                     bool force, int depth) {
    if (depth > FS_MAX_DEPTH) fs_fail("cp", src, ELOOP);
    struct stat st;
    if (lstat(src, &st) != 0) {
        if (force && errno == ENOENT) return;
        fs_fail("lstat", src, errno);
    }

    if (S_ISLNK(st.st_mode)) {
        char buf[FS_PATH_MAX];
        ssize_t n = readlink(src, buf, sizeof buf - 1);
        if (n < 0) fs_fail("readlink", src, errno);
        buf[n] = 0;
        if (force) unlink(dst);
        if (symlink(buf, dst) != 0) fs_fail("symlink", dst, errno);
        return;
    }

    if (S_ISDIR(st.st_mode)) {
        if (!recursive) fs_fail("cp", src, EISDIR);
        if (mkdir(dst, st.st_mode & 07777) != 0 && errno != EEXIST)
            fs_fail("mkdir", dst, errno);
        struct stat dstst;
        if (lstat(dst, &dstst) != 0 || !S_ISDIR(dstst.st_mode))
            fs_fail("cp", dst, ENOTDIR);
        DIR *d = opendir(src);
        if (!d) fs_fail("opendir", src, errno);
        fs_push_dir(d);
        errno = 0;
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char s[FS_PATH_MAX], t[FS_PATH_MAX];
            int ns = snprintf(s, sizeof s, "%s/%s", src, e->d_name);
            int nt = snprintf(t, sizeof t, "%s/%s", dst, e->d_name);
            if (ns < 0 || (size_t)ns >= sizeof s || nt < 0 ||
                (size_t)nt >= sizeof t)
                fs_fail("cp", src, ENAMETOOLONG);
            cp_entry(s, t, recursive, force, depth + 1);
            errno = 0;
        }
        if (errno) fs_fail("readdir", src, errno);
        fs_pop_dir();
        return;
    }

    copy_file_value(src, dst, 0);
}

// Canonical form of a path that may not exist yet: the real path of its
// deepest existing parent, with the remaining components appended.
static char *canonical_or_parent(const char *path) {
    char *res = realpath(path, NULL);
    if (res) return res;
    char *copy = strdup(path);
    if (!copy) return NULL;
    char *slash = strrchr(copy, '/');
    const char *base = "";
    const char *dir = ".";
    if (slash) {
        *slash = 0;
        base = slash + 1;
        dir = copy[0] ? copy : "/";
    } else {
        base = copy;
    }
    char *rd = realpath(dir, NULL);
    free(copy);
    if (!rd) return NULL;
    size_t n = strlen(rd) + strlen(base) + 2;
    char *out = (char *)malloc(n);
    if (out) snprintf(out, n, "%s/%s", rd, base);
    free(rd);
    return out;
}

// True when `child` is `parent` or lives below it (both canonical).
static bool path_under(const char *child, const char *parent) {
    size_t n = strlen(parent);
    if (strncmp(child, parent, n) != 0) return false;
    return child[n] == 0 || child[n] == '/';
}

// ---- glob ----------------------------------------------------------------

// Shell-style matching: `*` and `?` stay within one path segment, `**`
// crosses segments, and `[...]` is a character class (`[!a-z]` negates).
static bool glob_class(const char **pp, char c) {
    const char *p = *pp + 1; // past '['
    bool neg = false, matched = false;
    if (*p == '!' || *p == '^') {
        neg = true;
        p++;
    }
    while (*p && *p != ']') {
        char lo = *p++;
        if (*p == '-' && p[1] && p[1] != ']') {
            char hi = *++p;
            p++;
            if (c >= lo && c <= hi) matched = true;
        } else if (lo == c) {
            matched = true;
        }
    }
    if (*p == ']') p++;
    *pp = p;
    return neg ? !matched : matched;
}

static bool glob_match(const char *p, const char *s) {
    while (*p) {
        if (*p == '*') {
            if (p[1] == '*') {
                const char *q = p + 2;
                while (*q == '*') q++;
                if (*q == '/') {
                    // `**/` matches zero or more whole segments.
                    if (glob_match(q + 1, s)) return true;
                    for (const char *t = s; *t; t++)
                        if (*t == '/' && glob_match(q + 1, t + 1)) return true;
                    return false;
                }
                for (const char *t = s;; t++) {
                    if (glob_match(q, t)) return true;
                    if (!*t) break;
                }
                return false;
            }
            for (const char *t = s;; t++) {
                if (glob_match(p + 1, t)) return true;
                if (!*t || *t == '/') break;
            }
            return false;
        }
        if (*p == '?') {
            if (!*s || *s == '/') return false;
            p++;
            s++;
            continue;
        }
        if (*p == '[') {
            if (!*s || *s == '/') return false;
            if (!glob_class(&p, *s)) return false;
            s++;
            continue;
        }
        if (*p == '\\' && p[1]) p++;
        if (*p != *s) return false;
        p++;
        s++;
    }
    return *s == 0;
}

// A pattern is matched with its braces expanded: `a.{js,ts}` stands for two
// patterns, and they nest. It is done inside the matcher rather than by
// rewriting a list before the walk, because both callers -- the walk and the
// exclude list -- hold one pattern each and would otherwise each need the
// expansion step.
//
// Two rules are the reference's and both look like accidents until they are
// written down: a group with no top-level comma is not an alternation and
// matches nothing (`*.{js}` finds no file, even one called `a.js`), and an
// unmatched `{` is a literal brace. The alternative is built into a fixed
// buffer, and a pattern that does not fit simply does not match -- the same
// answer the walk gives a path too long to hold.
static bool glob_match_any(const char *p, const char *s);

static bool glob_match_brace(const char *p, const char *s) {
    const char *open = strchr(p, '{');
    if (!open) return glob_match(p, s);
    int depth = 0;
    const char *close = NULL;
    for (const char *q = open; *q; q++) {
        if (*q == '\\' && q[1]) {
            q++;
            continue;
        }
        if (*q == '{') depth++;
        else if (*q == '}' && --depth == 0) {
            close = q;
            break;
        }
    }
    if (!close) return glob_match(p, s);
    int inner = 0;
    size_t commas = 0;
    for (const char *q = open + 1; q < close; q++) {
        if (*q == '\\' && q[1]) {
            q++;
            continue;
        }
        if (*q == '{') inner++;
        else if (*q == '}') inner--;
        else if (*q == ',' && inner == 0) commas++;
    }
    if (commas == 0) return false;
    size_t prefix = (size_t)(open - p);
    const char *alt = open + 1;
    inner = 0;
    for (const char *q = open + 1;; q++) {
        bool end = q == close;
        if (!end) {
            if (*q == '\\' && q[1]) {
                q++;
                continue;
            }
            if (*q == '{') inner++;
            else if (*q == '}') inner--;
        }
        if (end || (*q == ',' && inner == 0)) {
            char buf[FS_PATH_MAX];
            int n = snprintf(buf, sizeof buf, "%.*s%.*s%s", (int)prefix, p,
                             (int)(q - alt), alt, close + 1);
            if (n > 0 && (size_t)n < sizeof buf && glob_match_any(buf, s)) return true;
            if (end) break;
            alt = q + 1;
        }
    }
    return false;
}

// One entry point for a candidate, so the two call sites cannot drift apart.
static bool glob_match_any(const char *p, const char *s) {
    return glob_match_brace(p, s);
}

typedef struct {
    char **items;
    size_t len, cap;
} StrList;

static void strlist_push(StrList *l, char *s) {
    if (l->len == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 16;
        char **grown = (char **)realloc(l->items, cap * sizeof *grown);
        if (!grown) {
            free(s);
            fs_fail("glob", s, ENOMEM);
        }
        l->items = grown;
        l->cap = cap;
    }
    l->items[l->len++] = s;
}

static int cmp_str(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

// The exclude patterns, as plain C, so the walk can run on the worker pool with
// a job that carries no Tandem values.
static bool glob_excluded(StrList *exclude, const char *candidate) {
    for (size_t i = 0; i < exclude->len; i++)
        if (glob_match_any(exclude->items[i], candidate)) return true;
    return false;
}

static void glob_walk(const char *dir_path, const char *rel, const char *display,
                      const char *pattern, bool dot, StrList *exclude,
                      StrList *out, int depth) {
    if (depth > FS_MAX_DEPTH) return;
    DIR *d = opendir(dir_path);
    if (!d) return; // unreadable directories simply contribute nothing
    errno = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!dot && e->d_name[0] == '.') continue;
        char child[FS_PATH_MAX], child_rel[FS_PATH_MAX], cand[FS_PATH_MAX];
        if (snprintf(child, sizeof child, "%s/%s", dir_path, e->d_name) >=
                (int)sizeof child ||
            snprintf(child_rel, sizeof child_rel, "%s%s%s", rel,
                     rel[0] ? "/" : "", e->d_name) >= (int)sizeof child_rel ||
            snprintf(cand, sizeof cand, "%s%s", display, child_rel) >=
                (int)sizeof cand)
            continue;
        bool excluded = glob_excluded(exclude, cand);
        if (!excluded && glob_match_any(pattern, cand))
            strlist_push(out, strdup(cand));
        struct stat st;
        if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
            S_ISDIR(st.st_mode) && !excluded)
            glob_walk(child, child_rel, display, pattern, dot, exclude, out,
                      depth + 1);
        errno = 0;
    }
    closedir(d);
}

// The walk itself, with every input as plain C: the synchronous call converts
// its options into these and the worker job is handed the same things, so the
// two forms of one name cannot answer differently.
static void glob_collect(const char *pattern, const char *cwd, bool dot,
                         StrList *exclude, StrList *out) {
    const char *wild = strpbrk(pattern, "*?[");
    if (!wild) {
        // A pattern with no wildcard is one path, still relative to `cwd`: the
        // check used to read it against the process directory and answer
        // nothing for a cwd that was not ".", which is two answers to one
        // question between the synchronous and the promise form.
        char full[FS_PATH_MAX];
        if (pattern[0] == '/' || !strcmp(cwd, "."))
            snprintf(full, sizeof full, "%s", pattern);
        else
            snprintf(full, sizeof full, "%s/%s", cwd, pattern);
        struct stat st;
        if (lstat(full, &st) == 0) strlist_push(out, strdup(pattern));
        return;
    }

    // Start walking at the fixed prefix before the first wildcard.
    size_t fixed = (size_t)(wild - pattern);
    while (fixed > 0 && pattern[fixed - 1] != '/') fixed--;
    char base[FS_PATH_MAX];
    if (fixed == 0) {
        snprintf(base, sizeof base, "%s", pattern[0] == '/' ? "/" : ".");
    } else {
        snprintf(base, sizeof base, "%.*s", (int)(fixed > 1 ? fixed - 1 : fixed),
                 pattern);
    }

    bool absolute = pattern[0] == '/';
    char root[FS_PATH_MAX], display[FS_PATH_MAX];
    if (absolute) {
        snprintf(root, sizeof root, "%s", base);
        if (!strcmp(base, "/")) snprintf(display, sizeof display, "/");
        else snprintf(display, sizeof display, "%s/", base);
    } else if (!strcmp(base, ".")) {
        snprintf(root, sizeof root, "%s", cwd);
        display[0] = 0;
    } else {
        snprintf(root, sizeof root, "%s/%s", cwd, base);
        snprintf(display, sizeof display, "%s/", base);
    }

    glob_walk(root, "", display, pattern, dot, exclude, out, 0);
}

static Value glob_value(const char *pattern, Value opts) {
    const char *cwd = ".";
    bool dot = false;
    Value exclude = V_UNDEF;
    if (is_objmap(opts)) {
        if (opt_has(opts, "cwd")) cwd = arg_path(opt_get(opts, "cwd"), "fs.glob cwd");
        dot = opt_bool(opts, "dot", false);
        if (opt_has(opts, "exclude")) exclude = opt_get(opts, "exclude");
    }

    StrList excl = {NULL, 0, 0};
    if (is_str(exclude)) {
        strlist_push(&excl, strdup(str_view(exclude)->data));
    } else if (is_arr(exclude)) {
        double n = tandem_array_length(exclude);
        for (double i = 0; i < n; i++) {
            Value v = tandem_array_get(exclude, i);
            if (is_str(v)) strlist_push(&excl, strdup(str_view(v)->data));
        }
    }

    StrList list = {NULL, 0, 0};
    glob_collect(pattern, cwd, dot, &excl, &list);

    qsort(list.items, list.len, sizeof *list.items, cmp_str);
    Value out = tandem_array_new(list.len);
    for (size_t i = 0; i < list.len; i++) {
        tandem_array_push(out, str_value(list.items[i], strlen(list.items[i])));
        free(list.items[i]);
    }
    free(list.items);
    for (size_t i = 0; i < excl.len; i++) free(excl.items[i]);
    free(excl.items);
    return out;
}

// ---- time helpers --------------------------------------------------------

static struct timespec ts_of(Value v, const char *what) {
    double seconds = arg_num(v, what);
    if (!(seconds == seconds) || seconds < 0 || seconds > 1e12)
        fs_range_error(what);
    struct timespec ts;
    ts.tv_sec = (time_t)seconds;
    ts.tv_nsec = (long)((seconds - (double)ts.tv_sec) * 1e9);
    if (ts.tv_nsec < 0) ts.tv_nsec = 0;
    if (ts.tv_nsec > 999999999L) ts.tv_nsec = 999999999L;
    return ts;
}

static void set_times(const char *path, Value atime, Value mtime, bool follow) {
    struct timespec ts[2] = {ts_of(atime, "fs utimes atime"),
                            ts_of(mtime, "fs utimes mtime")};
    if (utimensat(AT_FDCWD, path, ts, follow ? 0 : AT_SYMLINK_NOFOLLOW) != 0)
        fs_fail("utimes", path, errno);
}

static void set_times_fd(int fd, Value atime, Value mtime) {
    struct timespec ts[2] = {ts_of(atime, "fs futimes atime"),
                            ts_of(mtime, "fs futimes mtime")};
    if (futimens(fd, ts) != 0) fs_fail_fd("futimes", fd, errno);
}

// ---- constants -----------------------------------------------------------

typedef struct {
    const char *name;
    long value;
} FsConst;

static const FsConst FS_CONSTS[] = {
    {"O_RDONLY", O_RDONLY}, {"O_WRONLY", O_WRONLY}, {"O_RDWR", O_RDWR},
    {"O_CREAT", O_CREAT}, {"O_EXCL", O_EXCL}, {"O_TRUNC", O_TRUNC},
    {"O_APPEND", O_APPEND}, {"O_NOFOLLOW", O_NOFOLLOW},
    {"O_CLOEXEC", O_CLOEXEC}, {"O_SYNC", O_SYNC}, {"O_DIRECTORY", O_DIRECTORY},
    {"S_IRWXU", S_IRWXU}, {"S_IRUSR", S_IRUSR}, {"S_IWUSR", S_IWUSR},
    {"S_IXUSR", S_IXUSR}, {"S_IRWXG", S_IRWXG}, {"S_IRGRP", S_IRGRP},
    {"S_IWGRP", S_IWGRP}, {"S_IXGRP", S_IXGRP}, {"S_IRWXO", S_IRWXO},
    {"S_IROTH", S_IROTH}, {"S_IWOTH", S_IWOTH}, {"S_IXOTH", S_IXOTH},
    {"S_IFMT", S_IFMT}, {"S_IFREG", S_IFREG}, {"S_IFDIR", S_IFDIR},
    {"S_IFLNK", S_IFLNK}, {"S_IFIFO", S_IFIFO}, {"S_IFSOCK", S_IFSOCK},
    {"S_IFBLK", S_IFBLK}, {"S_IFCHR", S_IFCHR},
    {"F_OK", F_OK}, {"R_OK", R_OK}, {"W_OK", W_OK}, {"X_OK", X_OK},
    {"COPYFILE_EXCL", FS_COPY_EXCL}, {"COPYFILE_FICLONE", FS_COPY_FICLONE},
    {"COPYFILE_FICLONE_FORCE", FS_COPY_FICLONE_FORCE},
    {NULL, 0},
};

// Node's fs.promises shape: an object of bound promise-returning methods.
static Value fs_promises_object(void) {
    static const struct {
        const char *name;
        uint32_t id;
    } methods[] = {
        {"readFile", M_FS_READ_FILE_ASYNC},
        {"readFileBytes", M_FS_READ_FILE_BYTES_ASYNC},
        {"writeFile", M_FS_WRITE_FILE_ASYNC},
        {"appendFile", M_FS_APPEND_FILE_ASYNC},
        {"stat", M_FS_STAT_ASYNC},
        {"lstat", M_FS_LSTAT_ASYNC},
        {"readdir", M_FS_READDIR_ASYNC},
        {"mkdir", M_FS_MKDIR_ASYNC},
        {"mkdtemp", M_FS_MKDTEMP_ASYNC},
        {"unlink", M_FS_UNLINK_ASYNC},
        {"rmdir", M_FS_RMDIR_ASYNC},
        {"rename", M_FS_RENAME_ASYNC},
        {"realpath", M_FS_REALPATH_ASYNC},
        {"readlink", M_FS_READLINK_ASYNC},
        {"chmod", M_FS_CHMOD_ASYNC},
        {"truncate", M_FS_TRUNCATE_ASYNC},
        {"open", M_FS_OPEN_ASYNC},
        {"close", M_FS_CLOSE_ASYNC},
        {"read", M_FS_READ_ASYNC},
        {"readBytes", M_FS_READ_BYTES_ASYNC},
        {"write", M_FS_WRITE_ASYNC},
        {"fstat", M_FS_FSTAT_ASYNC},
        {"fsync", M_FS_FSYNC_ASYNC},
        {"ftruncate", M_FS_FTRUNCATE_ASYNC},
        {"statfs", M_FS_STATFS_ASYNC},
        {"rm", M_FS_RM_ASYNC},
        {"access", M_FS_ACCESS_ASYNC},
        {"copyFile", M_FS_COPY_FILE_ASYNC},
        {"link", M_FS_LINK_ASYNC},
        {"symlink", M_FS_SYMLINK_ASYNC},
        {"chown", M_FS_CHOWN_ASYNC},
        {"lchown", M_FS_LCHOWN_ASYNC},
        {"utimes", M_FS_UTIMES_ASYNC},
        {"lutimes", M_FS_LUTIMES_ASYNC},
        {"cp", M_FS_CP_ASYNC},
        {"glob", M_FS_GLOB_ASYNC},
        {"opendir", M_FS_OPENDIR_ASYNC},
        {NULL, 0},
    };
    Value o = tandem_objmap_new();
    for (int i = 0; methods[i].name; i++)
        tandem_objmap_set(o, methods[i].name,
                          tandem_bound_new(HOST_FS, methods[i].id));
    return o;
}

Value tandem_fs_prop(const char *name) {
    if (!strcmp(name, "promises")) return fs_promises_object();
    for (int i = 0; FS_CONSTS[i].name; i++) {
        if (!strcmp(FS_CONSTS[i].name, name))
            return from_double((double)FS_CONSTS[i].value);
    }
    char buf[128];
    snprintf(buf, sizeof buf, "Type error: fs has no property '%s'", name);
    tandem_panic(buf, 0, 0);
    return V_UNDEF;
}

static Value constants_object(void) {
    Value o = tandem_objmap_new();
    for (int i = 0; FS_CONSTS[i].name; i++)
        tandem_objmap_set(o, FS_CONSTS[i].name,
                          from_double((double)FS_CONSTS[i].value));
    return o;
}

// ---- polling watchers -----------------------------------------------------
//
// `fs.watchFile` is the portable half of watching: a timer re-stats the path
// every `interval` milliseconds and calls back only when something about it
// changed -- its identity (device and inode), its size or its modification
// time. inotify (`fs.watch`) is the precise half; this one costs a stat per
// tick and works anywhere, including paths on filesystems inotify cannot watch.
//
// The timer is not `keepalive`: a program whose only pending work is a watcher
// ends instead of spinning, so the poll runs while something else keeps the
// program alive (a server, another `delay`, an open socket). That is the
// documented rule, and the reason the callback is called from the scheduler's
// timer pass rather than from a thread.

typedef struct Watch {
    struct Watch *next;
    char *path;
    double interval;
    Value cb;
    bool live;
    bool armed;   // a poll of this entry is already in the timer heap
    bool present; // the file existed at the last poll
    dev_t dev;
    ino_t ino;
    off_t size;
    struct timespec mtime;
} Watch;

static Watch *watches = NULL;
static bool watch_roots_registered = false;

// Reading the identity of a path: false when it does not exist, which is one
// of the states a watcher reports a change for.
static bool watch_stat(const char *path, struct stat *out) {
    if (stat(path, out) == 0) return true;
    memset(out, 0, sizeof *out);
    return false;
}

static bool watch_changed(const Watch *w, const struct stat *st, bool present) {
    if (present != w->present) return true;
    if (!present) return false;
    if (st->st_dev != w->dev || st->st_ino != w->ino) return true;
    if (st->st_size != w->size) return true;
    return st->st_mtim.tv_sec != w->mtime.tv_sec ||
           st->st_mtim.tv_nsec != w->mtime.tv_nsec;
}

static void watch_remember(Watch *w, const struct stat *st, bool present) {
    w->present = present;
    if (!present) return;
    w->dev = st->st_dev;
    w->ino = st->st_ino;
    w->size = st->st_size;
    w->mtime = st->st_mtim;
}

// Anything the call machinery can call: a plain function, a method, or a bound
// one (`fs.watchFile(path, obj.reload)`).
static bool watch_is_callable(Value v) {
    if (!is_ptr(v)) return false;
    int32_t tag = (int32_t)((Obj *)to_ptr(v))->tag;
    return tag == T_FN || tag == T_BOUND || tag == T_MBOUND || tag == T_PARTIAL;
}

static void watch_tick(void *data);

// One poll in flight per entry. `fs.watchFile` twice on the same path replaces
// the callback and interval but keeps the entry, so arming again from the
// second call would leave two timers pointing at it -- and each would re-arm,
// polling the path at a multiple of the interval forever.
static void watch_arm(Watch *w) {
    if (w->armed) return;
    w->armed = true;
    tandem_timer_tick(w->interval, watch_tick, w, false);
}

static void watch_tick(void *data) {
    Watch *w = (Watch *)data;
    w->armed = false;
    if (!w->live) return;
    struct stat st;
    bool present = watch_stat(w->path, &st);
    if (watch_changed(w, &st, present)) {
        watch_remember(w, &st, present);
        // The callback gets the stat the poll just read, or undefined when the
        // file is gone -- the same shape fs.stat returns.
        Value argv[1] = {present ? stat_object(&st) : V_UNDEF};
        tandem_call(w->cb, 1, argv, 0, 0);
        // A refusal or failure inside the callback is unhandled: there is no
        // try around a poll, so it ends the program the way an uncaught
        // exception from a callback does.
        if (tandem_exception_flag) tandem_uncaught();
    }
    if (w->live) watch_arm(w);
}

static void watch_roots(void) {
    for (Watch *w = watches; w; w = w->next) tandem_gc_mark(w->cb);
}

// fs.watchFile(path, cb, interval?) -> undefined. A second call for the same
// path replaces the first, as it does in Node.
static Value watch_file(int argc, Value a0, Value a1, Value a2) {
    fs_need(argc, 2, "fs.watchFile");
    const char *path = arg_path(a0, "fs.watchFile path");
    if (!watch_is_callable(a1))
        fs_type_error("fs.watchFile callback", "a function");
    double interval = argc > 2 ? arg_num(a2, "fs.watchFile interval") : 1000.0;
    if (!(interval > 0)) {
        tandem_panic("Range error: fs.watchFile interval must be positive", 0, 0);
    }
    if (!watch_roots_registered) {
        tandem_gc_add_root_fn(watch_roots);
        watch_roots_registered = true;
    }
    Watch *w = NULL;
    for (Watch *it = watches; it; it = it->next) {
        if (strcmp(it->path, path) == 0) {
            w = it;
            break;
        }
    }
    if (!w) {
        w = (Watch *)tandem_alloc(sizeof(Watch));
        w->path = (char *)tandem_alloc(strlen(path) + 1);
        strcpy(w->path, path);
        w->next = watches;
        watches = w;
    }
    w->interval = interval;
    w->cb = a1;
    w->live = true;
    struct stat st;
    bool present = watch_stat(path, &st);
    watch_remember(w, &st, present);
    watch_arm(w);
    return V_UNDEF;
}

// fs.unwatchFile(path) -> undefined: the entry stops being polled. A path that
// is not being watched is not an error, and the tick already in flight checks
// `live` before it calls back.
static Value unwatch_file(int argc, Value a0) {
    fs_need(argc, 1, "fs.unwatchFile");
    const char *path = arg_path(a0, "fs.unwatchFile path");
    for (Watch *w = watches; w; w = w->next) {
        if (strcmp(w->path, path) == 0) w->live = false;
    }
    return V_UNDEF;
}

// ---- watching ------------------------------------------------------------

#ifndef __APPLE__
static int watch_add_tree(int ifd, const char *path, uint32_t mask, int depth) {
    if (depth > FS_MAX_DEPTH) return ELOOP;
    if (inotify_add_watch(ifd, path, mask) < 0 && errno != ENOENT) return errno;
    DIR *d = opendir(path);
    if (!d) return errno == ENOENT ? 0 : errno;
    int err = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (e->d_type != DT_DIR && e->d_type != DT_UNKNOWN) continue;
        char child[FS_PATH_MAX];
        if (snprintf(child, sizeof child, "%s/%s", path, e->d_name) >=
            (int)sizeof child)
            continue;
        struct stat st;
        if (lstat(child, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        int sub = watch_add_tree(ifd, child, mask, depth + 1);
        if (sub && !err) err = sub;
    }
    closedir(d);
    return err;
}
#else
// Darwin has no inotify. fs.watch() returns a descriptor that fs.watchRead()
// compares against a snapshot of the directory tree and turns into the same
// event objects: creates and deletes are "rename", modified files are
// "change". Nothing is delivered until watchRead() is called, which is how
// the inotify descriptor is polled anyway.
enum {
    FS_IN_MODIFY = 0x2, FS_IN_ATTRIB = 0x4, FS_IN_CLOSE_WRITE = 0x8,
    FS_IN_MOVED_FROM = 0x40, FS_IN_MOVED_TO = 0x80, FS_IN_CREATE = 0x100,
    FS_IN_DELETE = 0x200
};

typedef struct WatchEntry {
    char *path; // relative to the watched root
    bool dir;
    off_t size;
    time_t mtime_sec;
    long mtime_nsec;
} WatchEntry;

typedef struct DarwinWatch {
    int fd;
    char *root;
    bool recursive;
    WatchEntry *entries;
    size_t count;
    struct DarwinWatch *next;
} DarwinWatch;

static DarwinWatch *darwin_watches = NULL;

static int watch_entry_cmp(const void *a, const void *b) {
    return strcmp(((const WatchEntry *)a)->path,
                  ((const WatchEntry *)b)->path);
}

static void watch_scan_dir(const char *root, const char *rel, bool recursive,
                           WatchEntry **out, size_t *count, size_t *cap) {
    char dir_path[FS_PATH_MAX];
    if (rel[0])
        snprintf(dir_path, sizeof dir_path, "%s/%s", root, rel);
    else
        snprintf(dir_path, sizeof dir_path, "%s", root);
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char rel_path[FS_PATH_MAX];
        int rn = rel[0] ? snprintf(rel_path, sizeof rel_path, "%s/%s", rel, e->d_name)
                        : snprintf(rel_path, sizeof rel_path, "%s", e->d_name);
        if (rn < 0 || rn >= (int)sizeof rel_path) continue;
        char full[FS_PATH_MAX];
        if (snprintf(full, sizeof full, "%s/%s", root, rel_path) >=
            (int)sizeof full)
            continue;
        struct stat st;
        if (lstat(full, &st) != 0) continue;
        if (*count == *cap) {
            size_t ncap = *cap ? *cap * 2 : 64;
            WatchEntry *grown = (WatchEntry *)realloc(*out, ncap * sizeof *grown);
            if (!grown) { closedir(d); return; }
            *out = grown;
            *cap = ncap;
        }
        WatchEntry *w = &(*out)[(*count)++];
        w->path = strdup(rel_path);
        if (!w->path) { closedir(d); return; }
        w->dir = S_ISDIR(st.st_mode);
        w->size = st.st_size;
        w->mtime_sec = st.st_mtime;
        w->mtime_nsec = st.st_mtimespec.tv_nsec;
        if (recursive && w->dir) {
            if (strlen(rel_path) < FS_PATH_MAX - 2)
                watch_scan_dir(root, rel_path, recursive, out, count, cap);
        }
    }
    closedir(d);
}

static void watch_snapshot(const char *root, bool recursive, WatchEntry **out,
                           size_t *count) {
    size_t cap = 0;
    *out = NULL;
    *count = 0;
    watch_scan_dir(root, "", recursive, out, count, &cap);
    if (*count > 1) qsort(*out, *count, sizeof **out, watch_entry_cmp);
}

static void watch_entries_free(WatchEntry *entries, size_t count) {
    for (size_t i = 0; i < count; i++) free(entries[i].path);
    free(entries);
}

static DarwinWatch *watch_find(int fd) {
    for (DarwinWatch *w = darwin_watches; w; w = w->next)
        if (w->fd == fd) return w;
    return NULL;
}

static void watch_event(Value out, const char *name, const char *type,
                        double mask) {
    Value o = tandem_objmap_new();
    obj_str(o, "eventType", type);
    obj_str(o, "filename", name);
    obj_num(o, "mask", mask);
    obj_num(o, "cookie", 0);
    tandem_array_push(out, o);
}
#endif

// ---- extended attributes -------------------------------------------------

#ifdef __APPLE__
// Darwin's xattr calls take position and options arguments, and its
// XATTR_CREATE/XATTR_REPLACE values differ from Linux's 1 and 2.
static ssize_t fs_getxattr(const char *path, int fd, const char *name,
                           void *buf, size_t size) {
    return fd >= 0 ? fgetxattr(fd, name, buf, size, 0, 0)
                   : getxattr(path, name, buf, size, 0, 0);
}
static int fs_setxattr(const char *path, int fd, const char *name,
                       const void *data, size_t len, int flags) {
    int dflags = 0;
    if (flags & 1) dflags |= XATTR_CREATE;
    if (flags & 2) dflags |= XATTR_REPLACE;
    return fd >= 0 ? fsetxattr(fd, name, data, len, 0, dflags)
                   : setxattr(path, name, data, len, 0, dflags);
}
static ssize_t fs_listxattr(const char *path, int fd, char *buf, size_t size) {
    return fd >= 0 ? flistxattr(fd, buf, size, 0)
                   : listxattr(path, buf, size, 0);
}
static int fs_removexattr(const char *path, int fd, const char *name) {
    return fd >= 0 ? fremovexattr(fd, name, 0) : removexattr(path, name, 0);
}
#else
static ssize_t fs_getxattr(const char *path, int fd, const char *name,
                           void *buf, size_t size) {
    return fd >= 0 ? fgetxattr(fd, name, buf, size)
                   : getxattr(path, name, buf, size);
}
static int fs_setxattr(const char *path, int fd, const char *name,
                       const void *data, size_t len, int flags) {
    return fd >= 0 ? fsetxattr(fd, name, data, len, flags)
                   : setxattr(path, name, data, len, flags);
}
static ssize_t fs_listxattr(const char *path, int fd, char *buf, size_t size) {
    return fd >= 0 ? flistxattr(fd, buf, size) : listxattr(path, buf, size);
}
static int fs_removexattr(const char *path, int fd, const char *name) {
    return fd >= 0 ? fremovexattr(fd, name) : removexattr(path, name);
}
#endif

static Value xattr_get_value(const char *path, int fd, const char *name) {
    ssize_t n = fs_getxattr(path, fd, name, NULL, 0);
    if (n < 0) fs_fail("getxattr", path, errno);
    char *buf = (char *)malloc(n ? (size_t)n : 1);
    if (!buf) fs_fail("getxattr", path, ENOMEM);
    ssize_t got = fs_getxattr(path, fd, name, buf, (size_t)n);
    if (got < 0) {
        int err = errno;
        free(buf);
        fs_fail("getxattr", path, err);
    }
    Value out = str_value(buf, (size_t)got);
    free(buf);
    return out;
}

static void xattr_set_value(const char *path, int fd, const char *name,
                            Value data, int flags) {
    unsigned char *owned = NULL;
    size_t len = 0;
    const unsigned char *bytes = arg_bytes(data, &owned, &len, "fs.setxattr value");
    int rc = fs_setxattr(path, fd, name, bytes, len, flags);
    int err = errno;
    free(owned);
    if (rc != 0) fs_fail("setxattr", path, err);
}

static Value xattr_list_value(const char *path, int fd) {
    ssize_t n = fs_listxattr(path, fd, NULL, 0);
    if (n < 0) fs_fail("listxattr", path, errno);
    char *buf = (char *)malloc(n ? (size_t)n : 1);
    if (!buf) fs_fail("listxattr", path, ENOMEM);
    ssize_t got = fs_listxattr(path, fd, buf, (size_t)n);
    if (got < 0) {
        int err = errno;
        free(buf);
        fs_fail("listxattr", path, err);
    }
    Value out = tandem_array_new(4);
    for (ssize_t i = 0; i < got;) {
        size_t len = strlen(buf + i);
        tandem_array_push(out, str_value(buf + i, len));
        i += (ssize_t)len + 1;
    }
    free(buf);
    return out;
}

static void xattr_remove(const char *path, int fd, const char *name) {
    int rc = fs_removexattr(path, fd, name);
    if (rc != 0) fs_fail("removexattr", path, errno);
}

// ---- asynchronous layer --------------------------------------------------
//
// Promise-returning forms run their syscalls on the runtime's blocking worker
// pool. A job holds only plain C data (copied paths, bytes, fds); the done
// callback runs back on the event-loop thread and builds the Tandem result.

typedef struct {
    char *name;
    mode_t mode;
} FsDirItem;

typedef struct {
    int op;
    const char *opname;
    char *path;
    char *path2;
    unsigned char *data;
    size_t len;
    int fd;
    mode_t mode;
    int flags;
    off_t pos;
    off_t length;
    bool flag; // recursive / withFileTypes
    bool force;
    // The owner job and the times job: plain C, because a job carries no Tandem
    // values across to the worker thread.
    int uid;
    int gid;
    struct timespec times[2];
    // The glob job: the exclude patterns it was given, and the matches it found.
    char **strs;
    size_t nstrs;
    char **names;
    size_t nnames;
    int max_retries;
    int retry_delay;
    Value promise;

    int err;
    char *errwhat;
    ssize_t n;
    struct stat st;
    struct statfs sfs;
    char *out;
    size_t out_len;
    FsDirItem *items;
    size_t nitems, cap_items;
} FsJob;

static void fs_job_free(FsJob *j) {
    if (!j) return;
    free(j->path);
    free(j->path2);
    free(j->data);
    free(j->errwhat);
    for (size_t i = 0; i < j->nstrs; i++) free(j->strs[i]);
    free(j->strs);
    for (size_t i = 0; i < j->nnames; i++) free(j->names[i]);
    free(j->names);
    free(j->out);
    for (size_t i = 0; i < j->nitems; i++) free(j->items[i].name);
    free(j->items);
    free(j);
}

static void fs_job_add_item(FsJob *j, char *name, mode_t mode) {
    if (j->nitems == j->cap_items) {
        size_t cap = j->cap_items ? j->cap_items * 2 : 16;
        FsDirItem *grown = (FsDirItem *)realloc(j->items, cap * sizeof *grown);
        if (!grown) {
            free(name);
            fs_fail("readdir", j->path, ENOMEM);
        }
        j->items = grown;
        j->cap_items = cap;
    }
    j->items[j->nitems].name = name;
    j->items[j->nitems].mode = mode;
    j->nitems++;
}

static void fs_job_run(void *arg) {
    FsJob *j = (FsJob *)arg;
    fs_worker_mode = true;
    fs_worker_what[0] = 0;
    if (setjmp(fs_worker_jmp) != 0) {
        fs_worker_mode = false;
        j->err = fs_worker_err;
        if (fs_worker_what[0]) j->errwhat = strdup(fs_worker_what);
        return;
    }

    switch (j->op) {
        case M_FS_READ_FILE_ASYNC:
        case M_FS_READ_FILE_BYTES_ASYNC: {
            int fd = open(j->path, O_RDONLY | FS_CLOEXEC);
            if (fd < 0) fs_fail("open", j->path, errno);
            size_t cap = 4096, len = 0;
            char *buf = (char *)malloc(cap);
            if (!buf) {
                close(fd);
                fs_fail("read", j->path, ENOMEM);
            }
            for (;;) {
                if (cap - len < 2) {
                    size_t next = cap * 2;
                    if (next <= cap || next > (size_t)UINT32_MAX)
                        next = (size_t)UINT32_MAX;
                    char *grown = next > len + 1 ? (char *)realloc(buf, next) : NULL;
                    if (!grown) {
                        free(buf);
                        close(fd);
                        fs_fail("read", j->path, next > len + 1 ? ENOMEM : EFBIG);
                    }
                    buf = grown;
                    cap = next;
                }
                ssize_t n = read(fd, buf + len, cap - len - 1);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    int err = errno;
                    free(buf);
                    close(fd);
                    fs_fail("read", j->path, err);
                }
                if (n == 0) break;
                len += (size_t)n;
            }
            close(fd);
            j->out = buf;
            j->out_len = len;
            break;
        }
        case M_FS_WRITE_FILE_ASYNC:
        case M_FS_APPEND_FILE_ASYNC: {
            int fd = open(j->path, j->flags, j->mode);
            if (fd < 0) fs_fail("open", j->path, errno);
            ssize_t n = write_all(fd, j->data, j->len, (off_t)-1);
            int err = errno;
            if (n < 0) {
                close(fd);
                fs_fail("write", j->path, err);
            }
            if (close(fd) != 0) fs_fail("close", j->path, errno);
            break;
        }
        case M_FS_STAT_ASYNC:
        case M_FS_LSTAT_ASYNC: {
            int rc = j->op == M_FS_STAT_ASYNC ? stat(j->path, &j->st)
                                              : lstat(j->path, &j->st);
            if (rc != 0) fs_fail("stat", j->path, errno);
            break;
        }
        case M_FS_READDIR_ASYNC: {
            DIR *d = opendir(j->path);
            if (!d) fs_fail("opendir", j->path, errno);
            fs_push_dir(d);
            errno = 0;
            struct dirent *e;
            while ((e = readdir(d)) != NULL) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char *name = strdup(e->d_name);
                if (!name) fs_fail("readdir", j->path, ENOMEM);
                mode_t mode = 0;
                if (j->flag) {
                    struct stat st;
                    if (fstatat(dirfd(d), e->d_name, &st,
                                AT_SYMLINK_NOFOLLOW) != 0) {
                        if (errno == ENOENT) {
                            free(name);
                            errno = 0;
                            continue;
                        }
                        int err = errno;
                        free(name);
                        fs_fail("stat", e->d_name, err);
                    }
                    mode = st.st_mode;
                }
                fs_job_add_item(j, name, mode);
                errno = 0;
            }
            if (errno) fs_fail("readdir", j->path, errno);
            fs_pop_dir();
            break;
        }
        case M_FS_MKDIR_ASYNC:
            if (j->flag) free(mkdir_p(j->path, j->mode));
            else if (mkdir(j->path, j->mode) != 0) fs_fail("mkdir", j->path, errno);
            break;
        case M_FS_MKDTEMP_ASYNC: {
            size_t len = strlen(j->path);
            char *tmpl = (char *)malloc(len + 7);
            if (!tmpl) fs_fail("mkdtemp", j->path, ENOMEM);
            memcpy(tmpl, j->path, len);
            memcpy(tmpl + len, "XXXXXX", 7);
            if (!mkdtemp(tmpl)) {
                int err = errno;
                free(tmpl);
                fs_fail("mkdtemp", j->path, err);
            }
            j->out = tmpl;
            j->out_len = strlen(tmpl);
            break;
        }
        case M_FS_UNLINK_ASYNC:
            if (unlink(j->path) != 0) fs_fail("unlink", j->path, errno);
            break;
        case M_FS_RENAME_ASYNC:
            if (rename(j->path, j->path2) != 0) fs_fail("rename", j->path, errno);
            break;
        case M_FS_REALPATH_ASYNC: {
            char *r = realpath(j->path, NULL);
            if (!r) fs_fail("realpath", j->path, errno);
            j->out = r;
            j->out_len = strlen(r);
            break;
        }
        case M_FS_READLINK_ASYNC: {
            size_t cap = 256;
            char *buf = (char *)malloc(cap);
            if (!buf) fs_fail("readlink", j->path, ENOMEM);
            for (;;) {
                ssize_t n = readlink(j->path, buf, cap);
                if (n < 0) {
                    int err = errno;
                    free(buf);
                    fs_fail("readlink", j->path, err);
                }
                if ((size_t)n < cap) {
                    j->out = buf;
                    j->out_len = (size_t)n;
                    break;
                }
                if (cap >= (1u << 20)) {
                    free(buf);
                    fs_fail("readlink", j->path, ENAMETOOLONG);
                }
                cap *= 2;
                char *grown = (char *)realloc(buf, cap);
                if (!grown) {
                    free(buf);
                    fs_fail("readlink", j->path, ENOMEM);
                }
                buf = grown;
            }
            break;
        }
        case M_FS_CHMOD_ASYNC:
            if (chmod(j->path, j->mode) != 0) fs_fail("chmod", j->path, errno);
            break;
        case M_FS_TRUNCATE_ASYNC:
            if (truncate(j->path, j->length) != 0)
                fs_fail("truncate", j->path, errno);
            break;
        case M_FS_OPEN_ASYNC: {
            int fd = open(j->path, j->flags, j->mode);
            if (fd < 0) fs_fail("open", j->path, errno);
            j->n = fd;
            break;
        }
        case M_FS_CLOSE_ASYNC:
            if (close(j->fd) != 0) fs_fail_fd("close", j->fd, errno);
            break;
        case M_FS_READ_ASYNC:
        case M_FS_READ_BYTES_ASYNC: {
            size_t len = j->len ? j->len : 65536;
            char *buf = (char *)malloc(len ? len : 1);
            if (!buf) fs_fail_fd("read", j->fd, ENOMEM);
            ssize_t n;
            do {
                n = j->pos >= 0 ? pread(j->fd, buf, len, j->pos)
                               : read(j->fd, buf, len);
            } while (n < 0 && errno == EINTR);
            if (n < 0) {
                int err = errno;
                free(buf);
                fs_fail_fd("read", j->fd, err);
            }
            j->out = buf;
            j->out_len = (size_t)n;
            break;
        }
        case M_FS_WRITE_ASYNC: {
            ssize_t n = write_all(j->fd, j->data, j->len, j->pos);
            if (n < 0) fs_fail_fd("write", j->fd, errno);
            j->n = n;
            break;
        }
        case M_FS_FSTAT_ASYNC:
            if (fstat(j->fd, &j->st) != 0) fs_fail_fd("fstat", j->fd, errno);
            break;
        case M_FS_FSYNC_ASYNC:
            if (fsync(j->fd) != 0) fs_fail_fd("fsync", j->fd, errno);
            break;
        case M_FS_FTRUNCATE_ASYNC:
            if (ftruncate(j->fd, j->length) != 0)
                fs_fail_fd("ftruncate", j->fd, errno);
            break;
        case M_FS_STATFS_ASYNC:
            if (statfs(j->path, &j->sfs) != 0) fs_fail("statfs", j->path, errno);
            break;
        case M_FS_RM_ASYNC:
            rm_entry(AT_FDCWD, j->path, j->force, j->flag, j->max_retries,
                     j->retry_delay, 0);
            break;
        case M_FS_RMDIR_ASYNC:
            if (j->flag) rm_entry(AT_FDCWD, j->path, false, true, 0, 100, 0);
            else if (rmdir(j->path) != 0) fs_fail("rmdir", j->path, errno);
            break;
        case M_FS_ACCESS_ASYNC:
            j->flag = access(j->path, j->flags) == 0;
            break;
        case M_FS_COPY_FILE_ASYNC:
            copy_file_value(j->path, j->path2, j->flags);
            break;
        case M_FS_CP_ASYNC: {
            // The same walk the synchronous form uses: it stops at the first
            // entry that fails and keeps what it already copied, which is what
            // node does and the reason a copy has no rollback.
            struct stat sst;
            if (lstat(j->path, &sst) == 0 && S_ISDIR(sst.st_mode)) {
                char *rs = realpath(j->path, NULL);
                char *rd = canonical_or_parent(j->path2);
                bool inside = rs && rd && path_under(rd, rs);
                free(rs);
                free(rd);
                if (inside) fs_fail("cp", j->path2, EINVAL);
            }
            cp_entry(j->path, j->path2, j->flag, j->force, 0);
            break;
        }
        case M_FS_OPENDIR_ASYNC:
            j->fd = open(j->path, O_RDONLY | O_DIRECTORY | FS_CLOEXEC);
            if (j->fd < 0) fs_fail("opendir", j->path, errno);
            break;
        case M_FS_GLOB_ASYNC: {
            StrList excl = {j->strs, j->nstrs, j->nstrs};
            StrList found = {NULL, 0, 0};
            glob_collect(j->path, j->path2, j->flag, &excl, &found);
            qsort(found.items, found.len, sizeof *found.items, cmp_str);
            j->names = found.items;
            j->nnames = found.len;
            break;
        }
        case M_FS_LINK_ASYNC:
            if (link(j->path, j->path2) != 0) fs_fail("link", j->path2, errno);
            break;
        case M_FS_SYMLINK_ASYNC:
            // The target is a string, not something to open: a link to a path
            // that does not exist is a link, and checking it here would refuse
            // the shape `symlink` exists for.
            if (symlink(j->path, j->path2) != 0) fs_fail("symlink", j->path2, errno);
            break;
        case M_FS_CHOWN_ASYNC:
        case M_FS_LCHOWN_ASYNC: {
            int rc = j->op == M_FS_CHOWN_ASYNC
                         ? chown(j->path, (uid_t)j->uid, (gid_t)j->gid)
                         : lchown(j->path, (uid_t)j->uid, (gid_t)j->gid);
            if (rc != 0) fs_fail("chown", j->path, errno);
            break;
        }
        case M_FS_UTIMES_ASYNC:
        case M_FS_LUTIMES_ASYNC:
            if (utimensat(AT_FDCWD, j->path, j->times,
                          j->op == M_FS_UTIMES_ASYNC ? 0 : AT_SYMLINK_NOFOLLOW) != 0)
                fs_fail("utimes", j->path, errno);
            break;
        default:
            fs_fail("fs", "unknown async operation", EINVAL);
    }

    fs_worker_mode = false;
}

static void fs_job_done(void *arg) {
    FsJob *j = (FsJob *)arg;
    if (j->err) {
        char buf[FS_PATH_MAX + 256];
        if (j->errwhat)
            snprintf(buf, sizeof buf, "Error: %s: %s, %s", errno_code(j->err),
                     strerror(j->err), j->errwhat);
        else
            snprintf(buf, sizeof buf, "Error: %s: %s, %s '%s'", errno_code(j->err),
                     strerror(j->err), j->opname,
                     j->path ? j->path : "descriptor");
        tandem_promise_reject(j->promise, tandem_str_new(buf, strlen(buf)));
        fs_job_free(j);
        return;
    }

    Value result = V_UNDEF;
    switch (j->op) {
        case M_FS_OPENDIR_ASYNC:
            // The descriptor, not node's Dir object: this runtime reads a
            // directory through an fd, and the case that calls this exercises
            // opendir -> readdir(fd) -> close(fd) end to end.
            result = from_double((double)j->fd);
            break;
        case M_FS_GLOB_ASYNC: {
            result = tandem_array_new(j->nnames);
            for (size_t i = 0; i < j->nnames; i++)
                tandem_array_push(result, str_value(j->names[i], strlen(j->names[i])));
            break;
        }
        case M_FS_READ_FILE_ASYNC:
            result = str_value(j->out, j->out_len);
            break;
        case M_FS_READ_FILE_BYTES_ASYNC:
            result = number_array(j->out, j->out_len);
            break;
        case M_FS_READDIR_ASYNC: {
            Value arr = tandem_array_new(j->nitems);
            for (size_t i = 0; i < j->nitems; i++) {
                if (!j->flag) {
                    tandem_array_push(arr, str_value(j->items[i].name,
                                                     strlen(j->items[i].name)));
                } else {
                    Value o = tandem_objmap_new();
                    obj_str(o, "name", j->items[i].name);
                    obj_str(o, "type", type_name(j->items[i].mode));
                    obj_bool(o, "isFile", S_ISREG(j->items[i].mode));
                    obj_bool(o, "isDirectory", S_ISDIR(j->items[i].mode));
                    obj_bool(o, "isSymbolicLink", S_ISLNK(j->items[i].mode));
                    tandem_array_push(arr, o);
                }
            }
            result = arr;
            break;
        }
        case M_FS_STAT_ASYNC:
        case M_FS_LSTAT_ASYNC:
        case M_FS_FSTAT_ASYNC:
            result = stat_object(&j->st);
            break;
        case M_FS_MKDTEMP_ASYNC:
        case M_FS_REALPATH_ASYNC:
        case M_FS_READLINK_ASYNC:
        case M_FS_READ_ASYNC:
            result = str_value(j->out, j->out_len);
            break;
        case M_FS_READ_BYTES_ASYNC:
            result = number_array(j->out, j->out_len);
            break;
        case M_FS_OPEN_ASYNC:
            result = from_double((double)j->n);
            break;
        case M_FS_WRITE_ASYNC:
            result = from_double((double)j->n);
            break;
        case M_FS_ACCESS_ASYNC:
            result = j->flag ? V_TRUE : V_FALSE;
            break;
        case M_FS_STATFS_ASYNC: {
            Value o = tandem_objmap_new();
            obj_num(o, "type", (double)j->sfs.f_type);
            obj_num(o, "bsize", (double)j->sfs.f_bsize);
            obj_num(o, "blocks", (double)j->sfs.f_blocks);
            obj_num(o, "bfree", (double)j->sfs.f_bfree);
            obj_num(o, "bavail", (double)j->sfs.f_bavail);
            obj_num(o, "files", (double)j->sfs.f_files);
            obj_num(o, "ffree", (double)j->sfs.f_ffree);
#ifdef __APPLE__
            {
                long name_max = pathconf(j->path, _PC_NAME_MAX);
                obj_num(o, "namelen", (double)(name_max > 0 ? name_max : 255));
            }
#else
            obj_num(o, "namelen", (double)j->sfs.f_namelen);
#endif
            result = o;
            break;
        }
        default:
            result = V_UNDEF;
            break;
    }
    tandem_promise_resolve(j->promise, result);
    fs_job_free(j);
}

static char *dup_path(Value v, const char *what) {
    const char *p = arg_path(v, what);
    char *copy = strdup(p);
    if (!copy) fs_raise("Error: ENOMEM: out of memory");
    return copy;
}

static unsigned char *copy_bytes(Value v, size_t *len, const char *what) {    unsigned char *owned = NULL;
    size_t n = 0;
    const unsigned char *bytes = arg_bytes(v, &owned, &n, what);
    unsigned char *copy = (unsigned char *)malloc(n ? n : 1);
    if (!copy) {
        free(owned);
        fs_raise("Error: ENOMEM: out of memory");
    }
    memcpy(copy, bytes, n);
    free(owned);
    *len = n;
    return copy;
}

// fs.scanFilesAsync(paths, needle): one pool job per file, several in flight,
// the results joined in file order. The arguments are copied to plain C first,
// so no worker ever reads a Value, and a bad argument rejects the promise the
// way the other async forms do instead of throwing out of the call.
static Value scan_files_async(int argc, Value a0, Value a1) {
    jmp_buf buf;
    jmp_buf *prev = fs_jmp;
    fs_jmp = &buf;
    size_t nfiles = 0;
    size_t nlen = 0;

    if (setjmp(buf) != 0) {
        fs_jmp = prev;
        return tandem_promise_rejected(tandem_exception_take());
    }

    if (argc < 2) fs_need(argc, 2, "fs.scanFilesAsync");
    if (!is_arr(a0))
        fs_type_error("fs.scanFilesAsync paths", "an array of strings");
    double dn = tandem_array_length(a0);
    if (dn < 0 || dn > (double)((size_t)-1))
        fs_range_error("fs.scanFilesAsync paths");
    nfiles = (size_t)dn;
    // Every path is checked before anything is copied, so a bad one rejects
    // without a half-built batch to unwind.
    for (size_t i = 0; i < nfiles; i++)
        arg_path(tandem_array_get(a0, (double)i), "fs.scanFilesAsync path");
    nlen = arg_str(a1, "fs.scanFilesAsync needle")->len;
    fs_jmp = prev;

    Value promise = tandem_promise_new();
    ScanBatch *b = (ScanBatch *)calloc(1, sizeof *b);
    ScanFile *files = (ScanFile *)calloc(nfiles ? nfiles : 1, sizeof *files);
    char **paths = (char **)calloc(nfiles ? nfiles : 1, sizeof *paths);
    char *needle = (char *)malloc(nlen ? nlen : 1);
    bool ok = b && files && paths && needle;
    if (ok && nlen) memcpy(needle, str_view(a1)->data, nlen);
    for (size_t i = 0; ok && i < nfiles; i++) {
        paths[i] = strdup(str_view(tandem_array_get(a0, (double)i))->data);
        if (!paths[i]) ok = false;
    }
    if (!ok) {
        if (paths) {
            for (size_t i = 0; i < nfiles; i++) free(paths[i]);
        }
        free(paths);
        free(files);
        free(needle);
        free(b);
        Value err = tandem_str_new("Error: ENOMEM: out of memory", 28);
        tandem_promise_reject(promise, err);
        return promise;
    }

    b->promise = promise;
    b->paths = paths;
    b->files = files;
    b->needle = needle;
    b->nlen = nlen;
    b->nfiles = nfiles;
    scan_batch_topup(b);
    return promise;
}

static Value fs_async_method(uint32_t id, int argc, Value a0, Value a1,
                             Value a2, Value a3, Value a4, Value a5) {
    Value a[6] = {a0, a1, a2, a3, a4, a5};
    (void)a;

    FsJob *j = (FsJob *)calloc(1, sizeof *j);
    if (!j) return tandem_promise_rejected(tandem_str_new("Error: ENOMEM", 12));
    j->op = (int)id;
    j->opname = "fs";
    j->fd = -1;
    j->pos = (off_t)-1;

    jmp_buf buf;
    jmp_buf *prev = fs_jmp;
    fs_jmp = &buf;
    if (setjmp(buf) != 0) {
        fs_jmp = prev;
        Value err = tandem_exception_take();
        fs_job_free(j);
        return tandem_promise_rejected(err);
    }

    switch (id) {
        case M_FS_READ_FILE_ASYNC:
        case M_FS_READ_FILE_BYTES_ASYNC:
            fs_need(argc, 1, "fs.readFileAsync");
            j->path = dup_path(a0, "fs.readFileAsync path");
            j->opname = "open";
            break;
        case M_FS_WRITE_FILE_ASYNC:
        case M_FS_APPEND_FILE_ASYNC:
            fs_need(argc, 2, "fs.writeFileAsync");
            j->path = dup_path(a0, "fs.writeFileAsync path");
            j->data = copy_bytes(a1, &j->len, "fs.writeFileAsync data");
            j->mode = 0666;
            j->flags = id == M_FS_APPEND_FILE_ASYNC
                           ? O_WRONLY | O_CREAT | O_APPEND
                           : O_WRONLY | O_CREAT | O_TRUNC;
            if (is_objmap(a2)) {
                if (opt_has(a2, "mode"))
                    j->mode = arg_mode(opt_get(a2, "mode"), "fs mode", 0666);
                if (opt_has(a2, "flag"))
                    j->flags = arg_flags(opt_get(a2, "flag"), "fs flag");
            } else if (a2 != V_UNDEF) {
                j->mode = arg_mode(a2, "fs mode", 0666);
            }
            j->flags |= FS_CLOEXEC;
            j->opname = "open";
            break;
        case M_FS_STAT_ASYNC:
        case M_FS_LSTAT_ASYNC:
            fs_need(argc, 1, "fs.statAsync");
            j->path = dup_path(a0, "fs.statAsync path");
            j->opname = "stat";
            break;
        case M_FS_READDIR_ASYNC: {
            fs_need(argc, 1, "fs.readdirAsync");
            if (is_num(a0))
                fs_type_error("fs.readdirAsync path", "a string");
            j->path = dup_path(a0, "fs.readdirAsync path");
            Value opts = argc > 1 ? a1 : V_UNDEF;
            j->flag = opt_bool(opts, "withFileTypes", false);
            j->opname = "opendir";
            break;
        }
        case M_FS_MKDIR_ASYNC: {
            fs_need(argc, 1, "fs.mkdirAsync");
            j->path = dup_path(a0, "fs.mkdirAsync path");
            Value opts = argc > 1 ? a1 : V_UNDEF;
            j->flag = is_objmap(opts) ? opt_bool(opts, "recursive", false)
                                     : opts == V_TRUE;
            j->mode = 0777;
            if (is_objmap(opts) && opt_has(opts, "mode"))
                j->mode = arg_mode(opt_get(opts, "mode"), "fs.mkdirAsync mode", 0777);
            else if (is_num(opts))
                j->mode = arg_mode(opts, "fs.mkdirAsync mode", 0777);
            j->opname = "mkdir";
            break;
        }
        case M_FS_MKDTEMP_ASYNC:
            fs_need(argc, 1, "fs.mkdtempAsync");
            j->path = dup_path(a0, "fs.mkdtempAsync prefix");
            j->opname = "mkdtemp";
            break;
        case M_FS_UNLINK_ASYNC:
            fs_need(argc, 1, "fs.unlinkAsync");
            j->path = dup_path(a0, "fs.unlinkAsync path");
            j->opname = "unlink";
            break;
        case M_FS_RENAME_ASYNC:
            fs_need(argc, 2, "fs.renameAsync");
            j->path = dup_path(a0, "fs.renameAsync oldPath");
            j->path2 = dup_path(a1, "fs.renameAsync newPath");
            j->opname = "rename";
            break;
        case M_FS_REALPATH_ASYNC:
            fs_need(argc, 1, "fs.realpathAsync");
            j->path = dup_path(a0, "fs.realpathAsync path");
            j->opname = "realpath";
            break;
        case M_FS_READLINK_ASYNC:
            fs_need(argc, 1, "fs.readlinkAsync");
            j->path = dup_path(a0, "fs.readlinkAsync path");
            j->opname = "readlink";
            break;
        case M_FS_CHMOD_ASYNC:
            fs_need(argc, 2, "fs.chmodAsync");
            j->path = dup_path(a0, "fs.chmodAsync path");
            j->mode = arg_mode(a1, "fs.chmodAsync mode", 0);
            j->opname = "chmod";
            break;
        case M_FS_TRUNCATE_ASYNC:
            fs_need(argc, 2, "fs.truncateAsync");
            j->path = dup_path(a0, "fs.truncateAsync path");
            j->length = arg_length(a1, "fs.truncateAsync length");
            j->opname = "truncate";
            break;
        case M_FS_OPEN_ASYNC:
            fs_need(argc, 1, "fs.openAsync");
            j->path = dup_path(a0, "fs.openAsync path");
            j->flags = arg_flags(argc > 1 ? a1 : V_UNDEF, "fs.openAsync flags");
            j->mode = argc > 2 ? arg_mode(a2, "fs.openAsync mode", 0666) : 0666;
            j->opname = "open";
            break;
        case M_FS_CLOSE_ASYNC:
            fs_need(argc, 1, "fs.closeAsync");
            j->fd = arg_fd(a0, "fs.closeAsync fd");
            j->opname = "close";
            break;
        case M_FS_READ_ASYNC:
        case M_FS_READ_BYTES_ASYNC:
            fs_need(argc, 1, "fs.readAsync");
            j->fd = arg_fd(a0, "fs.readAsync fd");
            j->len = argc > 1 && a1 != V_UNDEF
                         ? (size_t)arg_int(a1, "fs.readAsync length", 0,
                                           (long)FS_MAX_READ)
                         : 0;
            j->pos = argc > 2 ? arg_position(a2, "fs.readAsync position") : (off_t)-1;
            j->opname = "read";
            break;
        case M_FS_WRITE_ASYNC:
            fs_need(argc, 2, "fs.writeAsync");
            j->fd = arg_fd(a0, "fs.writeAsync fd");
            j->data = copy_bytes(a1, &j->len, "fs.writeAsync data");
            j->pos = argc > 2 ? arg_position(a2, "fs.writeAsync position") : (off_t)-1;
            j->opname = "write";
            break;
        case M_FS_FSTAT_ASYNC:
            fs_need(argc, 1, "fs.fstatAsync");
            j->fd = arg_fd(a0, "fs.fstatAsync fd");
            j->opname = "fstat";
            break;
        case M_FS_FSYNC_ASYNC:
            fs_need(argc, 1, "fs.fsyncAsync");
            j->fd = arg_fd(a0, "fs.fsyncAsync fd");
            j->opname = "fsync";
            break;
        case M_FS_FTRUNCATE_ASYNC:
            fs_need(argc, 2, "fs.ftruncateAsync");
            j->fd = arg_fd(a0, "fs.ftruncateAsync fd");
            j->length = arg_length(a1, "fs.ftruncateAsync length");
            j->opname = "ftruncate";
            break;
        case M_FS_STATFS_ASYNC:
            fs_need(argc, 1, "fs.statfsAsync");
            j->path = dup_path(a0, "fs.statfsAsync path");
            j->opname = "statfs";
            break;
        case M_FS_RM_ASYNC: {
            fs_need(argc, 1, "fs.rmAsync");
            j->path = dup_path(a0, "fs.rmAsync path");
            Value opts = argc > 1 ? a1 : V_UNDEF;
            j->flag = opt_bool(opts, "recursive", false);
            j->force = opt_bool(opts, "force", false);
            j->max_retries = opt_has(opts, "maxRetries")
                                 ? arg_int(opt_get(opts, "maxRetries"),
                                           "fs.rmAsync maxRetries", 0, 1000)
                                 : 0;
            j->retry_delay = opt_has(opts, "retryDelay")
                                 ? arg_int(opt_get(opts, "retryDelay"),
                                           "fs.rmAsync retryDelay", 0, 60000)
                                 : 100;
            j->opname = "rm";
            break;
        }
        case M_FS_LINK_ASYNC:
            fs_need(argc, 2, "fs.promises.link");
            j->path = dup_path(a0, "fs.promises.link existingPath");
            j->path2 = dup_path(a1, "fs.promises.link newPath");
            j->opname = "link";
            break;
        case M_FS_SYMLINK_ASYNC:
            fs_need(argc, 2, "fs.promises.symlink");
            j->path = dup_path(a0, "fs.promises.symlink target");
            j->path2 = dup_path(a1, "fs.promises.symlink path");
            j->opname = "symlink";
            break;
        case M_FS_CHOWN_ASYNC:
        case M_FS_LCHOWN_ASYNC:
            fs_need(argc, 3, "fs.promises.chown");
            j->path = dup_path(a0, "fs.promises.chown path");
            j->uid = arg_int(a1, "fs.promises.chown uid", -1, INT_MAX);
            j->gid = arg_int(a2, "fs.promises.chown gid", -1, INT_MAX);
            j->opname = "chown";
            break;
        case M_FS_UTIMES_ASYNC:
        case M_FS_LUTIMES_ASYNC:
            fs_need(argc, 3, "fs.promises.utimes");
            j->path = dup_path(a0, "fs.promises.utimes path");
            // Converted here, where the arguments still are Tandem values: a job
            // carries plain C to the worker thread and cannot read one.
            j->times[0] = ts_of(a1, "fs.promises.utimes atime");
            j->times[1] = ts_of(a2, "fs.promises.utimes mtime");
            j->opname = "utimes";
            break;
        case M_FS_CP_ASYNC: {
            fs_need(argc, 2, "fs.promises.cp");
            j->path = dup_path(a0, "fs.promises.cp src");
            j->path2 = dup_path(a1, "fs.promises.cp dest");
            Value opts = argc > 2 ? a2 : V_UNDEF;
            j->flag = opt_bool(opts, "recursive", false);
            j->force = opt_bool(opts, "force", false);
            j->opname = "cp";
            break;
        }
        case M_FS_GLOB_ASYNC: {
            fs_need(argc, 1, "fs.promises.glob");
            j->path = dup_path(a0, "fs.promises.glob pattern");
            Value opts = argc > 1 ? a1 : V_UNDEF;
            j->path2 = dup_path(is_objmap(opts) && opt_has(opts, "cwd")
                                    ? opt_get(opts, "cwd")
                                    : tandem_str_new(".", 1),
                                "fs.promises.glob cwd");
            j->flag = opt_bool(opts, "dot", false);
            if (is_objmap(opts) && opt_has(opts, "exclude")) {
                Value ex = opt_get(opts, "exclude");
                size_t cap = 0;
                if (is_str(ex)) {
                    j->strs = (char **)calloc(1, sizeof(char *));
                    cap = 1;
                    if (j->strs) j->strs[j->nstrs++] = strdup(str_view(ex)->data);
                } else if (is_arr(ex)) {
                    double n = tandem_array_length(ex);
                    cap = (size_t)n;
                    j->strs = (char **)calloc(cap ? cap : 1, sizeof(char *));
                    for (double i = 0; j->strs && i < n; i++) {
                        Value v = tandem_array_get(ex, i);
                        if (is_str(v))
                            j->strs[j->nstrs++] = strdup(str_view(v)->data);
                    }
                }
                (void)cap;
            }
            j->opname = "glob";
            break;
        }
        case M_FS_OPENDIR_ASYNC:
            fs_need(argc, 1, "fs.promises.opendir");
            j->path = dup_path(a0, "fs.promises.opendir path");
            j->opname = "opendir";
            break;
        case M_FS_RMDIR_ASYNC: {
            fs_need(argc, 1, "fs.promises.rmdir");
            j->path = dup_path(a0, "fs.promises.rmdir path");
            Value opts = argc > 1 ? a1 : V_UNDEF;
            j->flag = opt_bool(opts, "recursive", false);
            j->opname = "rmdir";
            break;
        }
        case M_FS_ACCESS_ASYNC:
            fs_need(argc, 1, "fs.accessAsync");
            j->path = dup_path(a0, "fs.accessAsync path");
            j->flags = argc > 1 ? arg_access_mode(a1) : F_OK;
            j->opname = "access";
            break;
        case M_FS_COPY_FILE_ASYNC:
            fs_need(argc, 2, "fs.copyFileAsync");
            j->path = dup_path(a0, "fs.copyFileAsync src");
            j->path2 = dup_path(a1, "fs.copyFileAsync dest");
            j->flags = argc > 2 && a2 != V_UNDEF
                           ? arg_int(a2, "fs.copyFileAsync mode", 0, INT_MAX)
                           : 0;
            j->opname = "copyfile";
            break;
        default:
            fs_type_error("fs", "a known async method");
    }

    Value promise = tandem_promise_new();
    j->promise = promise;
    fs_jmp = prev;

    TandemPoolJob job = {fs_job_run, fs_job_done, j, promise};
    if (!tandem_pool_submit(TANDEM_POOL_BLOCKING, &job)) {
        // The pool is unavailable or full: finish inline rather than lose
        // the operation. The promise is already resolved by the time the
        // caller can await it.
        fs_job_run(j);
        fs_job_done(j);
    }
    return promise;
}

// ---- dispatch ------------------------------------------------------------

static Value fs_dispatch(uint32_t id, int argc, Value a0, Value a1, Value a2,
                         Value a3, Value a4, Value a5) {
    Value a[6] = {a0, a1, a2, a3, a4, a5};
    (void)a;

    switch (id) {
        // ---- whole files ----
        case M_FS_READ_FILE:
            fs_need(argc, 1, "fs.readFile");
            return read_file_value(arg_path(a0, "fs.readFile path"), false);
        case M_FS_SCAN_LOAD:
            fs_need(argc, 1, "fs.scanLoad");
            return scan_load_value(arg_path(a0, "fs.scanLoad path"));
        case M_FS_SCAN_RELEASE:
            scan_release();
            return V_UNDEF;
        case M_FS_READ_FILE_BYTES:
            fs_need(argc, 1, "fs.readFileBytes");
            return read_file_value(arg_path(a0, "fs.readFileBytes path"), true);
        case M_FS_WRITE_FILE:
            fs_need(argc, 2, "fs.writeFile");
            write_file_value(arg_path(a0, "fs.writeFile path"), a1,
                             argc > 2 ? a2 : V_UNDEF, false);
            return V_UNDEF;
        case M_FS_APPEND_FILE:
            fs_need(argc, 2, "fs.appendFile");
            write_file_value(arg_path(a0, "fs.appendFile path"), a1,
                             argc > 2 ? a2 : V_UNDEF, true);
            return V_UNDEF;
        case M_FS_EXISTS: {
            fs_need(argc, 1, "fs.exists");
            const char *path = arg_path(a0, "fs.exists path");
            struct stat st;
            return stat(path, &st) == 0 ? V_TRUE : V_FALSE;
        }
        case M_FS_STAT:
        case M_FS_LSTAT: {
            fs_need(argc, 1, "fs.stat");
            const char *path = arg_path(a0, "fs.stat path");
            struct stat st;
            int rc = id == M_FS_STAT ? stat(path, &st) : lstat(path, &st);
            if (rc != 0) fs_fail("stat", path, errno);
            return stat_object(&st);
        }
        case M_FS_ACCESS: {
            fs_need(argc, 1, "fs.access");
            const char *path = arg_path(a0, "fs.access path");
            int mode = argc > 1 ? arg_access_mode(a1) : F_OK;
            return access(path, mode) == 0 ? V_TRUE : V_FALSE;
        }

        // ---- directories ----
        case M_FS_MKDIR: {
            fs_need(argc, 1, "fs.mkdir");
            const char *path = arg_path(a0, "fs.mkdir path");
            Value opts = argc > 1 ? a1 : V_UNDEF;
            bool recursive = is_objmap(opts) ? opt_bool(opts, "recursive", false)
                                             : opts == V_TRUE;
            mode_t mode = 0777;
            if (is_objmap(opts) && opt_has(opts, "mode"))
                mode = arg_mode(opt_get(opts, "mode"), "fs.mkdir mode", 0777);
            else if (is_num(opts))
                mode = arg_mode(opts, "fs.mkdir mode", 0777);
            if (recursive) {
                char *first = mkdir_p(path, mode);
                if (!first) return V_UNDEF;
                Value out = str_value(first, strlen(first));
                free(first);
                return out;
            }
            if (mkdir(path, mode) != 0)
                fs_fail("mkdir", path, errno);
            return V_UNDEF;
        }
        case M_FS_MKDTEMP: {
            fs_need(argc, 1, "fs.mkdtemp");
            const char *prefix = arg_path(a0, "fs.mkdtemp prefix");
            size_t len = strlen(prefix);
            char *tmpl = (char *)malloc(len + 7);
            if (!tmpl) fs_fail("mkdtemp", prefix, ENOMEM);
            memcpy(tmpl, prefix, len);
            memcpy(tmpl + len, "XXXXXX", 7);
            if (!mkdtemp(tmpl)) {
                int err = errno;
                free(tmpl);
                fs_fail("mkdtemp", prefix, err);
            }
            Value out = str_value(tmpl, strlen(tmpl));
            free(tmpl);
            return out;
        }
        case M_FS_READDIR: {
            fs_need(argc, 1, "fs.readdir");
            Value opts = argc > 1 ? a1 : V_UNDEF;
            // `withTypes` answers names and types as two parallel arrays: a
            // recursive walk needs to know which entries are directories, and
            // an object per entry is a cost it pays once per file in the tree.
            ReaddirMode mode = opt_bool(opts, "withTypes", false)
                                   ? READDIR_TYPES
                                   : opt_bool(opts, "withFileTypes", false)
                                         ? READDIR_OBJECTS
                                         : READDIR_NAMES;
            if (is_num(a0))
                return readdir_fd_value(arg_fd(a0, "fs.readdir fd"), mode);
            const char *path = arg_path(a0, "fs.readdir path");
            return readdir_value(path, mode);
        }
        case M_FS_OPENDIR: {
            fs_need(argc, 1, "fs.opendir");
            const char *path = arg_path(a0, "fs.opendir path");
            int fd = open(path, O_RDONLY | O_DIRECTORY | FS_CLOEXEC);
            if (fd < 0) fs_fail("opendir", path, errno);
            return from_double((double)fd);
        }
        case M_FS_RMDIR: {
            fs_need(argc, 1, "fs.rmdir");
            const char *path = arg_path(a0, "fs.rmdir path");
            Value opts = argc > 1 ? a1 : V_UNDEF;
            if (opt_bool(opts, "recursive", false)) {
                rm_entry(AT_FDCWD, path, false, true, 0, 100, 0);
            } else if (rmdir(path) != 0) {
                fs_fail("rmdir", path, errno);
            }
            return V_UNDEF;
        }
        case M_FS_RM: {
            fs_need(argc, 1, "fs.rm");
            const char *path = arg_path(a0, "fs.rm path");
            Value opts = argc > 1 ? a1 : V_UNDEF;
            bool recursive = opt_bool(opts, "recursive", false);
            bool force = opt_bool(opts, "force", false);
            int max_retries = opt_has(opts, "maxRetries")
                                  ? arg_int(opt_get(opts, "maxRetries"),
                                            "fs.rm maxRetries", 0, 1000)
                                  : 0;
            int retry_delay = opt_has(opts, "retryDelay")
                                  ? arg_int(opt_get(opts, "retryDelay"),
                                            "fs.rm retryDelay", 0, 60000)
                                  : 100;
            rm_entry(AT_FDCWD, path, force, recursive, max_retries, retry_delay,
                     0);
            return V_UNDEF;
        }

        // ---- names and links ----
        case M_FS_UNLINK: {
            fs_need(argc, 1, "fs.unlink");
            const char *path = arg_path(a0, "fs.unlink path");
            if (unlink(path) != 0) fs_fail("unlink", path, errno);
            return V_UNDEF;
        }
        case M_FS_RENAME: {
            fs_need(argc, 2, "fs.rename");
            const char *from = arg_path(a0, "fs.rename oldPath");
            const char *to = arg_path(a1, "fs.rename newPath");
            if (rename(from, to) != 0) fs_fail("rename", from, errno);
            return V_UNDEF;
        }
        case M_FS_COPY_FILE: {
            fs_need(argc, 2, "fs.copyFile");
            const char *src = arg_path(a0, "fs.copyFile src");
            const char *dst = arg_path(a1, "fs.copyFile dest");
            int flags = argc > 2 && a2 != V_UNDEF
                            ? arg_int(a2, "fs.copyFile mode", 0, INT_MAX)
                            : 0;
            copy_file_value(src, dst, flags);
            return V_UNDEF;
        }
        case M_FS_CP: {
            fs_need(argc, 2, "fs.cp");
            const char *src = arg_path(a0, "fs.cp src");
            const char *dst = arg_path(a1, "fs.cp dest");
            Value opts = argc > 2 ? a2 : V_UNDEF;
            bool recursive = opt_bool(opts, "recursive", false);
            bool force = opt_bool(opts, "force", false);
            struct stat sst;
            if (lstat(src, &sst) == 0 && S_ISDIR(sst.st_mode)) {
                char *rs = realpath(src, NULL);
                char *rd = canonical_or_parent(dst);
                bool inside = rs && rd && path_under(rd, rs);
                free(rs);
                free(rd);
                if (inside) fs_fail("cp", dst, EINVAL);
            }
            cp_entry(src, dst, recursive, force, 0);
            return V_UNDEF;
        }
        case M_FS_REALPATH: {
            fs_need(argc, 1, "fs.realpath");
            const char *path = arg_path(a0, "fs.realpath path");
            char *res = realpath(path, NULL);
            if (!res) fs_fail("realpath", path, errno);
            Value out = str_value(res, strlen(res));
            free(res);
            return out;
        }
        case M_FS_READLINK: {
            fs_need(argc, 1, "fs.readlink");
            const char *path = arg_path(a0, "fs.readlink path");
            size_t cap = 256;
            char *buf = (char *)malloc(cap);
            if (!buf) fs_fail("readlink", path, ENOMEM);
            for (;;) {
                ssize_t n = readlink(path, buf, cap);
                if (n < 0) {
                    int err = errno;
                    free(buf);
                    fs_fail("readlink", path, err);
                }
                if ((size_t)n < cap) {
                    Value out = str_value(buf, (size_t)n);
                    free(buf);
                    return out;
                }
                if (cap >= (1u << 20)) {
                    free(buf);
                    fs_fail("readlink", path, ENAMETOOLONG);
                }
                cap *= 2;
                char *grown = (char *)realloc(buf, cap);
                if (!grown) {
                    free(buf);
                    fs_fail("readlink", path, ENOMEM);
                }
                buf = grown;
            }
        }
        case M_FS_SYMLINK: {
            fs_need(argc, 2, "fs.symlink");
            const char *target = arg_path(a0, "fs.symlink target");
            const char *path = arg_path(a1, "fs.symlink path");
            if (symlink(target, path) != 0) fs_fail("symlink", path, errno);
            return V_UNDEF;
        }
        case M_FS_LINK: {
            fs_need(argc, 2, "fs.link");
            const char *existing = arg_path(a0, "fs.link existingPath");
            const char *path = arg_path(a1, "fs.link newPath");
            if (link(existing, path) != 0) fs_fail("link", path, errno);
            return V_UNDEF;
        }

        // ---- metadata ----
        case M_FS_CHMOD: {
            fs_need(argc, 2, "fs.chmod");
            const char *path = arg_path(a0, "fs.chmod path");
            mode_t mode = arg_mode(a1, "fs.chmod mode", 0);
            if (chmod(path, mode) != 0) fs_fail("chmod", path, errno);
            return V_UNDEF;
        }
        case M_FS_CHOWN:
        case M_FS_LCHOWN: {
            fs_need(argc, 3, "fs.chown");
            const char *path = arg_path(a0, "fs.chown path");
            int uid = arg_int(a1, "fs.chown uid", -1, INT_MAX);
            int gid = arg_int(a2, "fs.chown gid", -1, INT_MAX);
            int rc = id == M_FS_CHOWN ? chown(path, (uid_t)uid, (gid_t)gid)
                                     : lchown(path, (uid_t)uid, (gid_t)gid);
            if (rc != 0) fs_fail("chown", path, errno);
            return V_UNDEF;
        }
        case M_FS_UTIMES:
        case M_FS_LUTIMES: {
            fs_need(argc, 3, "fs.utimes");
            const char *path = arg_path(a0, "fs.utimes path");
            set_times(path, a1, a2, id == M_FS_UTIMES);
            return V_UNDEF;
        }
        case M_FS_TRUNCATE: {
            fs_need(argc, 2, "fs.truncate");
            const char *path = arg_path(a0, "fs.truncate path");
            off_t len = arg_length(a1, "fs.truncate length");
            if (truncate(path, len) != 0) fs_fail("truncate", path, errno);
            return V_UNDEF;
        }

        // ---- descriptors ----
        case M_FS_OPEN: {
            fs_need(argc, 1, "fs.open");
            const char *path = arg_path(a0, "fs.open path");
            int flags = arg_flags(argc > 1 ? a1 : V_UNDEF, "fs.open flags");
            mode_t mode = argc > 2 ? arg_mode(a2, "fs.open mode", 0666) : 0666;
            int fd = open(path, flags, mode);
            if (fd < 0) fs_fail("open", path, errno);
            return from_double((double)fd);
        }
        case M_FS_CLOSE: {
            fs_need(argc, 1, "fs.close");
            int fd = arg_fd(a0, "fs.close fd");
            if (close(fd) != 0) fs_fail_fd("close", fd, errno);
            return V_UNDEF;
        }
        case M_FS_READ:
        case M_FS_READ_BYTES: {
            fs_need(argc, 1, "fs.read");
            int fd = arg_fd(a0, "fs.read fd");
            size_t len = argc > 1 && a1 != V_UNDEF
                             ? (size_t)arg_int(a1, "fs.read length", 0, (long)FS_MAX_READ)
                             : 65536;
            off_t pos = argc > 2 ? arg_position(a2, "fs.read position") : (off_t)-1;
            char *buf = (char *)malloc(len ? len : 1);
            if (!buf) fs_fail_fd("read", fd, ENOMEM);
            ssize_t n;
            do {
                n = pos >= 0 ? pread(fd, buf, len, pos) : read(fd, buf, len);
            } while (n < 0 && errno == EINTR);
            if (n < 0) {
                int err = errno;
                free(buf);
                fs_fail_fd("read", fd, err);
            }
            Value out = id == M_FS_READ ? str_value(buf, (size_t)n)
                                       : number_array(buf, (size_t)n);
            free(buf);
            return out;
        }
        case M_FS_WRITE: {
            fs_need(argc, 2, "fs.write");
            int fd = arg_fd(a0, "fs.write fd");
            unsigned char *owned = NULL;
            size_t len = 0;
            const unsigned char *bytes = arg_bytes(a1, &owned, &len, "fs.write data");
            off_t pos = argc > 2 ? arg_position(a2, "fs.write position") : (off_t)-1;
            ssize_t n = write_all(fd, bytes, len, pos);
            int err = errno;
            free(owned);
            if (n < 0) fs_fail_fd("write", fd, err);
            return from_double((double)n);
        }
        case M_FS_FSTAT: {
            fs_need(argc, 1, "fs.fstat");
            int fd = arg_fd(a0, "fs.fstat fd");
            struct stat st;
            if (fstat(fd, &st) != 0) fs_fail_fd("fstat", fd, errno);
            return stat_object(&st);
        }
        case M_FS_FSYNC: {
            fs_need(argc, 1, "fs.fsync");
            int fd = arg_fd(a0, "fs.fsync fd");
            if (fsync(fd) != 0) fs_fail_fd("fsync", fd, errno);
            return V_UNDEF;
        }
        case M_FS_FDATASYNC: {
            fs_need(argc, 1, "fs.fdatasync");
            int fd = arg_fd(a0, "fs.fdatasync fd");
            if (fdatasync(fd) != 0) fs_fail_fd("fdatasync", fd, errno);
            return V_UNDEF;
        }
        case M_FS_FTRUNCATE: {
            fs_need(argc, 2, "fs.ftruncate");
            int fd = arg_fd(a0, "fs.ftruncate fd");
            off_t len = arg_length(a1, "fs.ftruncate length");
            if (ftruncate(fd, len) != 0) fs_fail_fd("ftruncate", fd, errno);
            return V_UNDEF;
        }
        // mkstemp answers the pair the reference answers -- the file exists, it
        // is already open, and the caller owns the descriptor from here -- and
        // `mkstempSync` is its own spelling, the way `readFileSync` is
        // `readFile`'s. Both are synchronous here, like every `fs` call whose
        // name has no `Async` suffix in this runtime.
        case M_FS_MKSTEMP: {
            fs_need(argc, 1, "fs.mkstemp");
            const char *prefix = arg_path(a0, "fs.mkstemp prefix");
            size_t len = strlen(prefix);
            char *tmpl = (char *)malloc(len + 7);
            if (!tmpl) fs_fail("mkstemp", prefix, ENOMEM);
            memcpy(tmpl, prefix, len);
            memcpy(tmpl + len, "XXXXXX", 7);
            int fd = mkstemp(tmpl);
            if (fd < 0) {
                int err = errno;
                free(tmpl);
                fs_fail("mkstemp", prefix, err);
            }
            Value o = tandem_objmap_new();
            tandem_objmap_set(o, "path", str_value(tmpl, strlen(tmpl)));
            obj_num(o, "fd", (double)fd);
            free(tmpl);
            return o;
        }
        case M_FS_FCHMOD: {
            fs_need(argc, 2, "fs.fchmod");
            int fd = arg_fd(a0, "fs.fchmod fd");
            mode_t mode = arg_mode(a1, "fs.fchmod mode", 0);
            if (fchmod(fd, mode) != 0) fs_fail_fd("fchmod", fd, errno);
            return V_UNDEF;
        }
        case M_FS_FCHOWN: {
            fs_need(argc, 3, "fs.fchown");
            int fd = arg_fd(a0, "fs.fchown fd");
            int uid = arg_int(a1, "fs.fchown uid", -1, INT_MAX);
            int gid = arg_int(a2, "fs.fchown gid", -1, INT_MAX);
            if (fchown(fd, (uid_t)uid, (gid_t)gid) != 0)
                fs_fail_fd("fchown", fd, errno);
            return V_UNDEF;
        }
        case M_FS_FUTIMES: {
            fs_need(argc, 3, "fs.futimes");
            int fd = arg_fd(a0, "fs.futimes fd");
            set_times_fd(fd, a1, a2);
            return V_UNDEF;
        }
        case M_FS_LSEEK: {
            fs_need(argc, 2, "fs.lseek");
            int fd = arg_fd(a0, "fs.lseek fd");
            off_t off = arg_offset(a1, "fs.lseek offset");
            int whence = SEEK_SET;
            if (argc > 2) {
                if (is_str(a2)) {
                    const char *w = arg_str(a2, "fs.lseek whence")->data;
                    if (!strcmp(w, "set")) whence = SEEK_SET;
                    else if (!strcmp(w, "cur")) whence = SEEK_CUR;
                    else if (!strcmp(w, "end")) whence = SEEK_END;
                    else fs_type_error("fs.lseek whence", "\"set\", \"cur\" or \"end\"");
                } else {
                    whence = arg_int(a2, "fs.lseek whence", SEEK_SET, SEEK_END);
                }
            }
            off_t res = lseek(fd, (off_t)off, whence);
            if (res < 0) fs_fail_fd("lseek", fd, errno);
            return from_double((double)res);
        }

        // ---- extended surface ----
        case M_FS_STATFS: {
            fs_need(argc, 1, "fs.statfs");
            const char *path = arg_path(a0, "fs.statfs path");
            struct statfs st;
            if (statfs(path, &st) != 0) fs_fail("statfs", path, errno);
            Value o = tandem_objmap_new();
            obj_num(o, "type", (double)st.f_type);
            obj_num(o, "bsize", (double)st.f_bsize);
            obj_num(o, "blocks", (double)st.f_blocks);
            obj_num(o, "bfree", (double)st.f_bfree);
            obj_num(o, "bavail", (double)st.f_bavail);
            obj_num(o, "files", (double)st.f_files);
            obj_num(o, "ffree", (double)st.f_ffree);
#ifdef __APPLE__
            {
                long name_max = pathconf(path, _PC_NAME_MAX);
                obj_num(o, "namelen", (double)(name_max > 0 ? name_max : 255));
            }
#else
            obj_num(o, "namelen", (double)st.f_namelen);
#endif
            return o;
        }
        case M_FS_READV: {
            fs_need(argc, 2, "fs.readv");
            int fd = arg_fd(a0, "fs.readv fd");
            if (!is_arr(a1)) fs_type_error("fs.readv buffers", "an array of byte arrays");
            off_t pos = argc > 2 ? arg_position(a2, "fs.readv position") : (off_t)-1;
            double count = tandem_array_length(a1);
            size_t total = 0;
            for (double i = 0; i < count; i++) {
                Value b = tandem_array_get(a1, i);
                if (!is_arr(b))
                    fs_type_error("fs.readv buffers", "an array of byte arrays");
                size_t n = (size_t)tandem_array_length(b);
                if (n == 0) continue;
                char *tmp = (char *)malloc(n);
                if (!tmp) fs_fail_fd("readv", fd, ENOMEM);
                ssize_t got;
                do {
                    got = pos >= 0 ? pread(fd, tmp, n, pos + (off_t)total)
                                   : read(fd, tmp, n);
                } while (got < 0 && errno == EINTR);
                if (got < 0) {
                    int err = errno;
                    free(tmp);
                    fs_fail_fd("readv", fd, err);
                }
                for (ssize_t j = 0; j < got; j++)
                    tandem_array_set(b, (double)j,
                                     from_double((double)(unsigned char)tmp[j]));
                total += (size_t)got;
                free(tmp);
                if ((size_t)got < n) break;
            }
            return from_double((double)total);
        }
        case M_FS_WRITEV: {
            fs_need(argc, 2, "fs.writev");
            int fd = arg_fd(a0, "fs.writev fd");
            if (!is_arr(a1)) fs_type_error("fs.writev buffers", "an array of strings or byte arrays");
            off_t pos = argc > 2 ? arg_position(a2, "fs.writev position") : (off_t)-1;
            double count = tandem_array_length(a1);
            size_t total = 0;
            for (double i = 0; i < count; i++) {
                unsigned char *owned = NULL;
                size_t len = 0;
                const unsigned char *bytes = arg_bytes(
                    tandem_array_get(a1, i), &owned, &len, "fs.writev buffer");
                ssize_t n = write_all(fd, bytes, len,
                                      pos >= 0 ? pos + (off_t)total : (off_t)-1);
                int err = errno;
                free(owned);
                if (n < 0) fs_fail_fd("writev", fd, err);
                total += (size_t)n;
            }
            return from_double((double)total);
        }
        case M_FS_GLOB: {
            fs_need(argc, 1, "fs.glob");
            const char *pattern = arg_path(a0, "fs.glob pattern");
            return glob_value(pattern, argc > 1 ? a1 : V_UNDEF);
        }
        case M_FS_CONSTANTS:
            return constants_object();
        case M_FS_WATCH: {
            fs_need(argc, 1, "fs.watch");
            const char *path = arg_path(a0, "fs.watch path");
            bool recursive = argc > 1 ? opt_bool(a1, "recursive", false) : false;
#ifdef __APPLE__
            int fd = open(path, O_RDONLY | O_DIRECTORY | FS_CLOEXEC);
            if (fd < 0) fs_fail("watch", path, errno);
            DarwinWatch *w = (DarwinWatch *)calloc(1, sizeof *w);
            if (!w) { close(fd); fs_fail("watch", path, ENOMEM); }
            w->fd = fd;
            w->root = strdup(path);
            w->recursive = recursive;
            if (!w->root) { close(fd); free(w); fs_fail("watch", path, ENOMEM); }
            watch_snapshot(w->root, w->recursive, &w->entries, &w->count);
            w->next = darwin_watches;
            darwin_watches = w;
            return from_double((double)fd);
#else
            int fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
            if (fd < 0) fs_fail("inotify_init", path, errno);
            uint32_t mask = IN_MODIFY | IN_ATTRIB | IN_CREATE | IN_DELETE |
                            IN_MOVED_FROM | IN_MOVED_TO | IN_DELETE_SELF |
                            IN_MOVE_SELF | IN_CLOSE_WRITE;
            int err = recursive ? watch_add_tree(fd, path, mask, 0)
                                : (inotify_add_watch(fd, path, mask) < 0 ? errno : 0);
            if (err) {
                close(fd);
                fs_fail("watch", path, err);
            }
            return from_double((double)fd);
#endif
        }
        case M_FS_WATCH_READ: {
            fs_need(argc, 1, "fs.watchRead");
            int fd = arg_fd(a0, "fs.watchRead fd");
#ifdef __APPLE__
            DarwinWatch *w = watch_find(fd);
            if (!w) fs_fail_fd("watchRead", fd, EBADF);
            WatchEntry *now = NULL;
            size_t nnow = 0;
            watch_snapshot(w->root, w->recursive, &now, &nnow);
            Value out = tandem_array_new(4);
            size_t i = 0, j = 0;
            while (i < w->count || j < nnow) {
                int cmp = i >= w->count ? 1
                        : j >= nnow ? -1
                        : strcmp(w->entries[i].path, now[j].path);
                if (cmp < 0) {
                    watch_event(out, w->entries[i].path, "rename", FS_IN_DELETE);
                    i++;
                } else if (cmp > 0) {
                    watch_event(out, now[j].path, "rename", FS_IN_CREATE);
                    j++;
                } else {
                    WatchEntry *a = &w->entries[i], *b = &now[j];
                    if (a->dir != b->dir) {
                        watch_event(out, a->path, "rename", FS_IN_DELETE);
                        watch_event(out, b->path, "rename", FS_IN_CREATE);
                    } else if (a->size != b->size ||
                               a->mtime_sec != b->mtime_sec ||
                               a->mtime_nsec != b->mtime_nsec) {
                        watch_event(out, a->path, "change", FS_IN_MODIFY);
                    }
                    i++;
                    j++;
                }
            }
            watch_entries_free(w->entries, w->count);
            w->entries = now;
            w->count = nnow;
            return out;
#else
            char buf[4096]
                __attribute__((aligned(__alignof__(struct inotify_event))));
            ssize_t n;
            do {
                n = read(fd, buf, sizeof buf);
            } while (n < 0 && errno == EINTR);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK)
                    return tandem_array_new(0);
                fs_fail_fd("watchRead", fd, errno);
            }
            Value out = tandem_array_new(4);
            for (char *p = buf; p < buf + n;) {
                struct inotify_event *ev = (struct inotify_event *)p;
                Value o = tandem_objmap_new();
                bool renamed = (ev->mask & (IN_CREATE | IN_DELETE |
                                           IN_MOVED_FROM | IN_MOVED_TO |
                                           IN_DELETE_SELF | IN_MOVE_SELF)) != 0;
                obj_str(o, "eventType", renamed ? "rename" : "change");
                obj_str(o, "filename", ev->len ? ev->name : "");
                obj_num(o, "mask", (double)ev->mask);
                obj_num(o, "cookie", (double)ev->cookie);
                tandem_array_push(out, o);
                p += sizeof(struct inotify_event) + ev->len;
            }
            return out;
#endif
        }
        case M_FS_WATCH_FILE:
            return watch_file(argc, a0, a1, a2);
        case M_FS_UNWATCH_FILE:
            return unwatch_file(argc, a0);
        case M_FS_WATCH_CLOSE: {
            fs_need(argc, 1, "fs.watchClose");
            int fd = arg_fd(a0, "fs.watchClose fd");
#ifdef __APPLE__
            for (DarwinWatch **p = &darwin_watches; *p; p = &(*p)->next) {
                if ((*p)->fd != fd) continue;
                DarwinWatch *w = *p;
                *p = w->next;
                watch_entries_free(w->entries, w->count);
                free(w->root);
                free(w);
                break;
            }
#endif
            if (close(fd) != 0) fs_fail_fd("watchClose", fd, errno);
            return V_UNDEF;
        }

        // ---- process state and POSIX extras ----
        case M_FS_CWD: {
            char *p = getcwd(NULL, 0);
            if (!p) fs_fail("getcwd", ".", errno);
            Value out = str_value(p, strlen(p));
            free(p);
            return out;
        }
        case M_FS_CHDIR: {
            fs_need(argc, 1, "fs.chdir");
            const char *path = arg_path(a0, "fs.chdir path");
            if (chdir(path) != 0) fs_fail("chdir", path, errno);
            return V_UNDEF;
        }
        case M_FS_UMASK: {
            mode_t old;
            if (argc > 0) {
                mode_t mask = (mode_t)arg_int(a0, "fs.umask mask", 0, 07777);
                old = umask(mask);
            } else {
                old = umask(0);
                umask(old);
            }
            return from_double((double)old);
        }
        case M_FS_SYNC:
            sync();
            return V_UNDEF;
        case M_FS_SYNCFS: {
            fs_need(argc, 1, "fs.syncfs");
            int fd = arg_fd(a0, "fs.syncfs fd");
#ifdef __APPLE__
            // Darwin has no per-filesystem sync; flush the whole system.
            (void)fd;
            sync();
            return V_UNDEF;
#else
            if (syncfs(fd) != 0) fs_fail_fd("syncfs", fd, errno);
            return V_UNDEF;
#endif
        }
        case M_FS_FALLOCATE: {
            fs_need(argc, 3, "fs.fallocate");
            int fd = arg_fd(a0, "fs.fallocate fd");
            off_t off = arg_length(a1, "fs.fallocate offset");
            off_t len = arg_length(a2, "fs.fallocate length");
#ifdef __APPLE__
            {
                // F_PREALLOCATE reserves the blocks; grow the file so its
                // size covers the requested range, as posix_fallocate does.
                fstore_t store;
                memset(&store, 0, sizeof store);
                store.fst_flags = F_ALLOCATEALL;
                store.fst_posmode = F_PEOFPOSMODE;
                store.fst_offset = off;
                store.fst_length = len;
                if (fcntl(fd, F_PREALLOCATE, &store) != 0)
                    fs_fail_fd("fallocate", fd, errno);
                struct stat st;
                if (fstat(fd, &st) == 0 && st.st_size < off + len &&
                    ftruncate(fd, off + len) != 0)
                    fs_fail_fd("fallocate", fd, errno);
            }
#else
            int rc = posix_fallocate(fd, off, len);
            if (rc != 0) fs_fail_fd("fallocate", fd, rc);
#endif
            return V_UNDEF;
        }
        case M_FS_MKFIFO: {
            fs_need(argc, 1, "fs.mkfifo");
            const char *path = arg_path(a0, "fs.mkfifo path");
            mode_t mode = argc > 1 ? arg_mode(a1, "fs.mkfifo mode", 0666) : 0666;
            if (mkfifo(path, mode) != 0) fs_fail("mkfifo", path, errno);
            return V_UNDEF;
        }
        case M_FS_GETXATTR:
        case M_FS_FGETXATTR: {
            fs_need(argc, 2, "fs.getxattr");
            bool by_fd = id == M_FS_FGETXATTR;
            const char *path = by_fd ? "fd" : arg_path(a0, "fs.getxattr path");
            int fd = by_fd ? arg_fd(a0, "fs.fgetxattr fd") : -1;
            const char *name = arg_path(a1, "fs.getxattr name");
            return xattr_get_value(path, fd, name);
        }
        case M_FS_SETXATTR:
        case M_FS_FSETXATTR: {
            fs_need(argc, 3, "fs.setxattr");
            bool by_fd = id == M_FS_FSETXATTR;
            const char *path = by_fd ? "fd" : arg_path(a0, "fs.setxattr path");
            int fd = by_fd ? arg_fd(a0, "fs.fsetxattr fd") : -1;
            const char *name = arg_path(a1, "fs.setxattr name");
            int flags = argc > 3 ? arg_int(a3, "fs.setxattr flags", 0, INT_MAX) : 0;
            xattr_set_value(path, fd, name, a2, flags);
            return V_UNDEF;
        }
        case M_FS_LISTXATTR:
        case M_FS_FLISTXATTR: {
            bool by_fd = id == M_FS_FLISTXATTR;
            const char *path = by_fd ? "fd" : arg_path(a0, "fs.listxattr path");
            int fd = by_fd ? arg_fd(a0, "fs.flistxattr fd") : -1;
            return xattr_list_value(path, fd);
        }
        case M_FS_REMOVEXATTR:
        case M_FS_FREMOVEXATTR: {
            fs_need(argc, 2, "fs.removexattr");
            bool by_fd = id == M_FS_FREMOVEXATTR;
            const char *path = by_fd ? "fd" : arg_path(a0, "fs.removexattr path");
            int fd = by_fd ? arg_fd(a0, "fs.fremovexattr fd") : -1;
            const char *name = arg_path(a1, "fs.removexattr name");
            xattr_remove(path, fd, name);
            return V_UNDEF;
        }

        default:
            tandem_panic("Type error: unknown fs method", 0, 0);
            return V_UNDEF;
    }
}

Value tandem_fs_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5) {
    Value tdm_out = V_UNDEF;
    if (tandem_tdm_try("fs", id, argc, a0, a1, a2, a3, a4, a5, &tdm_out))
        return tdm_out;
    if (id == M_FS_SCAN_FILES_ASYNC) return scan_files_async(argc, a0, a1);
    if (id >= M_FS_ASYNC_MIN && id <= M_FS_ASYNC_MAX)
        return fs_async_method(id, argc, a0, a1, a2, a3, a4, a5);
    if (id == M_FS_RMDIR_ASYNC)
        return fs_async_method(id, argc, a0, a1, a2, a3, a4, a5);
    if (id >= M_FS_JOB_MIN && id <= M_FS_JOB_MAX)
        return fs_async_method(id, argc, a0, a1, a2, a3, a4, a5);

    // The host-method boundary is also the exception boundary: errors raised
    // anywhere below it are parked as a Tandem exception and return here.
    jmp_buf buf;
    jmp_buf *prev = fs_jmp;
    fs_jmp = &buf;
    if (setjmp(buf) != 0) {
        fs_jmp = prev;
        fs_dir_guards = NULL;
        return V_UNDEF;
    }
    Value out = fs_dispatch(id, argc, a0, a1, a2, a3, a4, a5);
    fs_jmp = prev;
    return out;
}
