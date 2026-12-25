// A tar archive, read and written: ustar, the pax extended header, and the two
// GNU long-name records the world still writes.
//
// A tar file is a sequence of 512-byte blocks: a header, the file's bytes padded
// to the block size, then the next header, ended by two zero blocks. The format
// has three ways to say something the header cannot hold, and all three are
// read here because real archives use all three:
//
//   ustar   the header the standard defines: a 100-byte name, a 155-byte prefix
//           the name continues after, and an eighth-octal-digit size.
//   pax     a `x` record before one file (or a `g` record for the rest of the
//           archive) whose *contents* are `len key=value\n` lines. Anything the
//           header cannot hold moves there: a long path, a long link target, a
//           size past eight gigabytes, a fractional timestamp.
//   GNU     `L` and `K` records whose contents are the long name and link target
//           as a NUL-terminated string. Older than pax and still everywhere.
//
// The reader keeps the archive's own bytes and points entries into them, so
// reading a large archive does not copy it. A handle is a small number, the way
// a database handle is, and `close` releases it.

#include "tandem.h"

#include <stdlib.h>
#include <string.h>

#define TAR_BLOCK 512
#define TAR_MAX 16

typedef struct {
    size_t hdr;    // offset of the 512-byte header that describes this entry
    size_t name_at; // resolved name: in the archive's bytes, or in a copied pax block
    size_t name_len;
    size_t link_at;
    size_t link_len;
    size_t data;   // offset of the file's bytes
    size_t size;   // apparent size, after any pax or GNU override
    unsigned mode;
    double uid, gid, mtime;
    char type;     // '0' file, '1' hardlink, '2' symlink, '5' directory, ...
} TarEntry;

typedef struct {
    bool open;
    unsigned char *buf;
    size_t len;
    TarEntry *entries;
    size_t count;
    // The strings a pax or GNU record contributed. The archive's own bytes are
    // freed with the handle; these are copied because a record's payload is
    // only valid until the block after it.
    char **copied;
    size_t copies;
} TarArchive;

static TarArchive g_tars[TAR_MAX];

static Value tar_write(Value entries);

static TarArchive *tar_of(Value v, const char *what) {
    double d = tandem_to_number(v, what, 0, 0);
    int handle = (int)d;
    if (d != (double)handle || handle < 1 || handle > TAR_MAX || !g_tars[handle - 1].open) {
        char msg[128];
        snprintf(msg, sizeof msg, "tar: %s: no open archive handle %g", what, d);
        tandem_throw(tandem_error_new(msg));
        return NULL;
    }
    return &g_tars[handle - 1];
}

// ---- the header's fields -------------------------------------------------

// A numeric field is octal in ASCII, terminated by a NUL or a space. GNU also
// writes base-256 for a value that does not fit: the top bit of the first byte
// says so and the rest is big-endian two's complement, which is how a size past
// eight gigabytes or a negative timestamp is spelled.
static double tar_num(const unsigned char *field, size_t len) {
    if (len == 0) return 0;
    if (field[0] & 0x80) {
        bool neg = (field[0] & 0x40) != 0;
        unsigned long long v = 0;
        unsigned char first = (unsigned char)(field[0] & 0x3F);
        v = first;
        for (size_t i = 1; i < len; i++) v = (v << 8) | field[i];
        if (!neg) return (double)v;
        // Two's complement over the field's width.
        double mag = (double)v;
        double scale = 1.0;
        for (size_t i = 1; i < len; i++) scale *= 256.0;
        return -(scale - mag);
    }
    size_t i = 0;
    while (i < len && (field[i] == ' ' || field[i] == 0)) i++;
    double v = 0;
    for (; i < len; i++) {
        unsigned char c = field[i];
        if (c < '0' || c > '7') break;
        v = v * 8 + (double)(c - '0');
    }
    return v;
}

static uint64_t tar_unum(const unsigned char *field, size_t len) {
    double d = tar_num(field, len);
    return d > 0 ? (uint64_t)d : 0;
}

// The checksum is the sum of every header byte with the checksum field read as
// eight spaces. Historic writers summed *signed* chars, so both are accepted.
static bool tar_checksum_ok(const unsigned char *h) {
    double want = tar_num(h + 148, 8);
    unsigned sum_u = 0;
    int sum_s = 0;
    for (size_t i = 0; i < TAR_BLOCK; i++) {
        unsigned char c = (i >= 148 && i < 156) ? (unsigned char)' ' : h[i];
        sum_u += c;
        sum_s += (signed char)c;
    }
    return want == (double)sum_u || want == (double)sum_s;
}

static bool tar_block_zero(const unsigned char *h) {
    for (size_t i = 0; i < TAR_BLOCK; i++)
        if (h[i]) return false;
    return true;
}

// A NUL-terminated field at its own width, as a slice. The name and prefix
// fields are different widths -- 100 and 155 -- and reading the prefix at 100
// truncates the long paths the prefix exists to hold.
static size_t tar_field_len(const unsigned char *h, size_t width) {
    size_t n = 0;
    while (n < width && h[n]) n++;
    return n;
}

static char *tar_copy(TarArchive *a, const char *src, size_t len) {
    if (a->copies == 64) return NULL; // a record per file is the format's limit in practice
    char *p = (char *)malloc(len ? len : 1);
    if (!p) return NULL;
    if (len) memcpy(p, src, len);
    a->copied[a->copies++] = p;
    return p;
}

static size_t tar_round(size_t n) { return (n + TAR_BLOCK - 1) & ~(size_t)(TAR_BLOCK - 1); }

// ---- pax records ---------------------------------------------------------
//
// `<length> <key>=<value>\n`, where <length> counts the whole record including
// the digits that spell it. The length is what makes a value with a newline in
// it unambiguous, so it is parsed first and trusted only as far as the block.

typedef struct {
    const unsigned char *path;
    size_t path_len;
    const unsigned char *link;
    size_t link_len;
    bool has_path, has_link, has_size, has_mtime;
    size_t size;
    double mtime;
} TarOverride;

static bool tar_pax(const unsigned char *data, size_t len, TarOverride *ov) {
    size_t pos = 0;
    while (pos < len) {
        // Leading NULs pad the block after the last record.
        if (data[pos] == 0) break;
        size_t n = 0;
        size_t at = pos;
        while (at < len && data[at] >= '0' && data[at] <= '9') {
            n = n * 10 + (size_t)(data[at] - '0');
            if (n > len) return false;
            at++;
        }
        if (at == pos || at >= len || data[at] != ' ') return false;
        if (n == 0 || pos + n > len) return false;
        size_t rec_end = pos + n;
        if (data[rec_end - 1] != '\n') return false;
        size_t key_at = at + 1;
        size_t eq = key_at;
        while (eq < rec_end && data[eq] != '=') eq++;
        if (eq >= rec_end - 1) return false;
        size_t key_len = eq - key_at;
        const unsigned char *val = data + eq + 1;
        size_t val_len = rec_end - 1 - (eq + 1);
        if (key_len == 4 && memcmp(data + key_at, "path", 4) == 0) {
            ov->path = val;
            ov->path_len = val_len;
            ov->has_path = true;
        } else if (key_len == 8 && memcmp(data + key_at, "linkpath", 8) == 0) {
            ov->link = val;
            ov->link_len = val_len;
            ov->has_link = true;
        } else if (key_len == 4 && memcmp(data + key_at, "size", 4) == 0) {
            size_t v = 0;
            for (size_t i = 0; i < val_len; i++) {
                if (val[i] < '0' || val[i] > '9') break;
                v = v * 10 + (size_t)(val[i] - '0');
            }
            ov->size = v;
            ov->has_size = true;
        } else if (key_len == 5 && memcmp(data + key_at, "mtime", 5) == 0) {
            double v = 0;
            bool neg = val_len && val[0] == '-';
            size_t i = neg ? 1 : 0;
            for (; i < val_len; i++) {
                if (val[i] < '0' || val[i] > '9') break;
                v = v * 10 + (double)(val[i] - '0');
            }
            ov->mtime = neg ? -v : v;
            ov->has_mtime = true;
        }
        // Every other key -- atime, ctime, uname, a vendor's -- is skipped
        // rather than refused: an unknown key is the format growing, not an
        // error.
        pos = rec_end;
    }
    return true;
}

// ---- reading -------------------------------------------------------------

static bool tar_parse(TarArchive *a) {
    size_t cap = 0;
    size_t pos = 0;
    TarOverride ov;
    memset(&ov, 0, sizeof ov);
    // GNU's long-name records arrive before the header they describe.
    const unsigned char *gnu_name = NULL;
    size_t gnu_name_len = 0;
    const unsigned char *gnu_link = NULL;
    size_t gnu_link_len = 0;

    while (pos + TAR_BLOCK <= a->len) {
        const unsigned char *h = a->buf + pos;
        if (tar_block_zero(h)) {
            // Two zero blocks end an archive; one is tolerated before them.
            pos += TAR_BLOCK;
            if (pos + TAR_BLOCK > a->len || tar_block_zero(a->buf + pos)) break;
            continue;
        }
        if (!tar_checksum_ok(h)) {
            // A valid archive never has a bad block here. Stopping keeps the
            // entries read so far, which is what a tool that lists a truncated
            // archive does.
            break;
        }
        size_t size = (size_t)tar_unum(h + 124, 12);
        char type = (char)h[156];
        size_t data_at = pos + TAR_BLOCK;

        if (type == 'x' && data_at + size <= a->len) {
            if (!tar_pax(a->buf + data_at, size, &ov)) return false;
            pos = data_at + tar_round(size);
            continue;
        }
        if (type == 'g' && data_at + size <= a->len) {
            // A global record applies to every file after it. Nothing here
            // needs one, and refusing to read it would hide the files behind it.
            pos = data_at + tar_round(size);
            continue;
        }
        if ((type == 'L' || type == 'K') && data_at + size <= a->len) {
            const unsigned char *p = a->buf + data_at;
            size_t n = 0;
            while (n < size && p[n]) n++;
            if (type == 'L') {
                gnu_name = p;
                gnu_name_len = n;
            } else {
                gnu_link = p;
                gnu_link_len = n;
            }
            pos = data_at + tar_round(size);
            continue;
        }

        if (a->count + 1 > cap) {
            size_t next = cap ? cap * 2 : 32;
            TarEntry *grown = (TarEntry *)realloc(a->entries, next * sizeof *grown);
            if (!grown) return false;
            a->entries = grown;
            cap = next;
        }

        // The size a pax record names is the one that decides where this
        // entry's data ends, so it is applied before the block is skipped.
        size_t stored = size;
        if (ov.has_size) size = ov.size;
        if (data_at + stored > a->len) {
            // The archive is truncated inside this entry: keep the metadata,
            // report the bytes that are there.
            size = a->len > data_at ? a->len - data_at : 0;
            stored = size;
        }

        TarEntry *e = &a->entries[a->count++];
        memset(e, 0, sizeof *e);
        e->hdr = pos;
        e->data = data_at;
        e->size = size;
        e->mode = (unsigned)tar_unum(h + 100, 8);
        e->uid = tar_num(h + 108, 8);
        e->gid = tar_num(h + 116, 8);
        e->mtime = tar_num(h + 136, 12);
        e->type = type ? type : '0';

        if (ov.has_path) {
            char *p = tar_copy(a, (const char *)ov.path, ov.path_len);
            if (!p) return false;
            e->name_at = 0;
            e->name_len = ov.path_len;
            // A copied name lives in its own buffer; the offset convention
            // below reads it from `copied` instead of the archive.
            e->hdr = pos;
            a->entries[a->count - 1].name_at = (size_t)(a->copies - 1) | ((size_t)1 << 62);
        } else if (gnu_name) {
            if (!tar_copy(a, (const char *)gnu_name, gnu_name_len)) return false;
            a->entries[a->count - 1].name_at = (size_t)(a->copies - 1) | ((size_t)1 << 62);
            a->entries[a->count - 1].name_len = gnu_name_len;
        } else {
            size_t name_len = tar_field_len(h, 100);
            // The prefix field only means anything in a ustar header. An old
            // v7 archive has other bytes there, and a reader that trusts them
            // invents names.
            size_t prefix_len = memcmp(h + 257, "ustar", 5) == 0 ? tar_field_len(h + 345, 155) : 0;
            if (prefix_len) {
                // ustar splits a long path at a slash: prefix, then name.
                if (!tar_copy(a, (const char *)h + 345, prefix_len)) return false;
                char *joined = (char *)malloc(prefix_len + 1 + name_len);
                if (!joined) return false;
                memcpy(joined, a->copied[a->copies - 1], prefix_len);
                joined[prefix_len] = '/';
                memcpy(joined + prefix_len + 1, h, name_len);
                free(a->copied[a->copies - 1]);
                a->copied[a->copies - 1] = joined;
                a->entries[a->count - 1].name_at = (size_t)(a->copies - 1) | ((size_t)1 << 62);
                a->entries[a->count - 1].name_len = prefix_len + 1 + name_len;
            } else {
                a->entries[a->count - 1].name_at = (size_t)(h - a->buf);
                a->entries[a->count - 1].name_len = name_len;
            }
        }

        if (ov.has_mtime) e->mtime = ov.mtime;
        else e->mtime = tar_num(h + 136, 12);

        if (ov.has_link) {
            if (!tar_copy(a, (const char *)ov.link, ov.link_len)) return false;
            e->link_at = (size_t)(a->copies - 1) | ((size_t)1 << 62);
            e->link_len = ov.link_len;
        } else if (gnu_link) {
            if (!tar_copy(a, (const char *)gnu_link, gnu_link_len)) return false;
            e->link_at = (size_t)(a->copies - 1) | ((size_t)1 << 62);
            e->link_len = gnu_link_len;
        } else {
            e->link_at = (size_t)(h + 157 - a->buf);
            e->link_len = tar_field_len(h + 157, 100);
        }

        memset(&ov, 0, sizeof ov);
        gnu_name = NULL;
        gnu_link = NULL;
        pos = data_at + tar_round(stored);
    }
    return true;
}

// A name or link target as a slice: the top bit of its offset says "in the
// copied list" rather than "in the archive's bytes".
static const char *tar_slice(TarArchive *a, size_t at) {
    if (at & ((size_t)1 << 62)) return a->copied[at & ~((size_t)1 << 62)];
    return (const char *)a->buf + at;
}

Value tandem_tar_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    switch (id) {
    case M_TAR_READ: {
        // The bytes are copied because entries point into them and the Tandem
        // string they came from is the collector's to move.
        if (!is_str(a0)) {
            tandem_throw(tandem_error_new("Type error: tar.read expects the archive's bytes"));
            return V_UNDEF;
        }
        Str *s = str_view(a0);
        int slot = -1;
        for (int i = 0; i < TAR_MAX; i++)
            if (!g_tars[i].open) {
                slot = i;
                break;
            }
        if (slot < 0) {
            tandem_throw(tandem_error_new("tar: 16 archives are already open"));
            return V_UNDEF;
        }
        TarArchive *a = &g_tars[slot];
        memset(a, 0, sizeof *a);
        a->buf = (unsigned char *)malloc(s->len ? s->len : 1);
        a->copied = (char **)calloc(64, sizeof(char *));
        if (!a->buf || !a->copied) {
            free(a->buf);
            free(a->copied);
            memset(a, 0, sizeof *a);
            tandem_throw(tandem_error_new("tar: out of memory reading the archive"));
            return V_UNDEF;
        }
        memcpy(a->buf, s->data, s->len);
        a->len = s->len;
        a->open = true;
        if (!tar_parse(a)) {
            tandem_throw(tandem_error_new("tar: the archive could not be read"));
            return V_UNDEF;
        }
        return from_double((double)(slot + 1));
    }
    case M_TAR_COUNT: {
        TarArchive *a = tar_of(a0, "tar.count");
        if (!a) return V_UNDEF;
        return from_double((double)a->count);
    }
    case M_TAR_ENTRY: {
        TarArchive *a = tar_of(a0, "tar.entry");
        if (!a) return V_UNDEF;
        double d = tandem_to_number(a1, "tar.entry", 0, 0);
        int i = (int)d;
        if (d != (double)i || i < 0 || (size_t)i >= a->count) {
            tandem_throw(tandem_error_new("Range error: tar.entry: no entry at that index"));
            return V_UNDEF;
        }
        TarEntry *e = &a->entries[i];
        const char *kind = "file";
        switch (e->type) {
        case '1': kind = "hardlink"; break;
        case '2': kind = "symlink"; break;
        case '3': kind = "char"; break;
        case '4': kind = "block"; break;
        case '5': kind = "dir"; break;
        case '6': kind = "fifo"; break;
        default: break;
        }
        Value o = tandem_objmap_new();
        tandem_objmap_set(o, "name", tandem_str_new(tar_slice(a, e->name_at), e->name_len));
        tandem_objmap_set(o, "type", tandem_str_new(kind, strlen(kind)));
        tandem_objmap_set(o, "size", from_double((double)e->size));
        tandem_objmap_set(o, "mode", from_double((double)e->mode));
        tandem_objmap_set(o, "mtime", from_double(e->mtime));
        tandem_objmap_set(o, "uid", from_double(e->uid));
        tandem_objmap_set(o, "gid", from_double(e->gid));
        tandem_objmap_set(o, "link",
                          tandem_str_new(tar_slice(a, e->link_at), e->link_len));
        return o;
    }
    case M_TAR_DATA: {
        TarArchive *a = tar_of(a0, "tar.data");
        if (!a) return V_UNDEF;
        double d = tandem_to_number(a1, "tar.data", 0, 0);
        int i = (int)d;
        if (d != (double)i || i < 0 || (size_t)i >= a->count) {
            tandem_throw(tandem_error_new("Range error: tar.data: no entry at that index"));
            return V_UNDEF;
        }
        TarEntry *e = &a->entries[i];
        if (e->type != '0' && e->type != '7') return tandem_str_new("", 0);
        size_t at = e->data;
        size_t n = e->size;
        if (at >= a->len) return tandem_str_new("", 0);
        if (at + n > a->len) n = a->len - at;
        return tandem_str_new((const char *)a->buf + at, n);
    }
    case M_TAR_FIND: {
        TarArchive *a = tar_of(a0, "tar.find");
        if (!a) return V_UNDEF;
        Value name = tandem_str_from_value(a1);
        Str *want = str_view(name);
        for (size_t i = 0; i < a->count; i++) {
            TarEntry *e = &a->entries[i];
            const char *got = tar_slice(a, e->name_at);
            // A directory is written as "dir/" and named as "dir"; both answer.
            size_t n = e->name_len;
            if (n == want->len && memcmp(got, want->data, n) == 0)
                return from_double((double)i);
            if (n == want->len + 1 && got[n - 1] == '/' && memcmp(got, want->data, n - 1) == 0)
                return from_double((double)i);
        }
        return from_double(-1);
    }
    case M_TAR_CLOSE: {
        double d = tandem_to_number(a0, "tar.close", 0, 0);
        int handle = (int)d;
        if (d != (double)handle || handle < 1 || handle > TAR_MAX || !g_tars[handle - 1].open) {
            tandem_throw(tandem_error_new("tar: tar.close: no open archive handle"));
            return V_UNDEF;
        }
        TarArchive *a = &g_tars[handle - 1];
        free(a->buf);
        for (size_t i = 0; i < a->copies; i++) free(a->copied[i]);
        free(a->copied);
        free(a->entries);
        memset(a, 0, sizeof *a);
        return V_UNDEF;
    }
    case M_TAR_WRITE:
        return tar_write(a0);
    }
    return V_UNDEF;
}

// ---- writing -------------------------------------------------------------
//
// The writer emits what GNU tar emits for the same archive: ustar wherever the
// header can hold the entry, and a pax `x` record in front of the one entry it
// cannot. A reader that only knows ustar still gets every ordinary member, and
// `tar xf` -- which is the thing that has to work -- gets all of them.

typedef struct {
    unsigned char *data;
    size_t len, cap;
    bool ok;
} TarOut;

static void tar_put(TarOut *o, const void *bytes, size_t n) {
    if (!o->ok) return;
    if (o->len + n > o->cap) {
        size_t cap = o->cap ? o->cap : 4096;
        while (cap < o->len + n) cap *= 2;
        unsigned char *grown = (unsigned char *)realloc(o->data, cap);
        if (!grown) {
            o->ok = false;
            return;
        }
        o->data = grown;
        o->cap = cap;
    }
    memcpy(o->data + o->len, bytes, n);
    o->len += n;
}

// A fixed-width octal field: `digits` gives the width including its terminator.
static void tar_octal(unsigned char *field, size_t width, double value) {
    char tmp[32];
    // Truncate rather than round: a size is a count, and a timestamp is floored
    // the way tar's own writer floors it.
    unsigned long long v = value > 0 ? (unsigned long long)value : 0;
    snprintf(tmp, sizeof tmp, "%0*llo", (int)width - 1, v);
    size_t n = strlen(tmp);
    if (n > width - 1) n = width - 1;
    memcpy(field, tmp + (strlen(tmp) - n), n);
    memset(field + n, 0, width - n);
}

static void tar_header(unsigned char *h, const char *name, size_t name_len, const char *prefix,
                       size_t prefix_len, unsigned mode, double uid, double gid, size_t size,
                       double mtime, char type, const char *link, size_t link_len) {
    memset(h, 0, TAR_BLOCK);
    if (name_len > 100) name_len = 100;
    memcpy(h, name, name_len);
    tar_octal(h + 100, 8, (double)(mode & 07777));
    tar_octal(h + 108, 8, uid);
    tar_octal(h + 116, 8, gid);
    tar_octal(h + 124, 12, (double)size);
    tar_octal(h + 136, 12, mtime);
    memset(h + 148, ' ', 8); // checksum is computed with these as spaces
    h[156] = (unsigned char)type;
    if (link_len > 100) link_len = 100;
    if (link_len) memcpy(h + 157, link, link_len);
    // magic is six bytes at 257..262 -- "ustar" and a NUL -- and version is
    // two at 263..264. Reading a tar that says "ustar1" instead is how a writer
    // ends up with a prefix field nobody honours.
    memcpy(h + 257, "ustar", 6);
    h[263] = '0';
    h[264] = '0';
    if (prefix_len) memcpy(h + 345, prefix, prefix_len > 155 ? 155 : prefix_len);

    unsigned sum = 0;
    for (size_t i = 0; i < TAR_BLOCK; i++) sum += h[i];
    char chk[8];
    snprintf(chk, sizeof chk, "%06o", sum);
    memcpy(h + 148, chk, 6);
    h[154] = 0;
    h[155] = ' ';
}

// Splits a path into ustar's prefix/name pair, or answers false when it does
// not fit. The split is at a slash with name ≤ 100 and prefix ≤ 155.
static bool tar_ustar_split(const char *path, size_t len, size_t *split) {
    if (len <= 100) {
        *split = 0;
        return true;
    }
    // From the right, the shortest suffix that fits is the longest prefix.
    for (size_t i = len - 100; i < len; i++) {
        if (path[i] != '/') continue;
        if (i == 0 || path[i + 1] == 0) continue;
        if (i > 155) return false;
        *split = i;
        return true;
    }
    return false;
}

// One pax record into the record block: "<len> <key>=<value>\n", where <len>
// counts its own digits, so it is settled by iterating until it stops moving.
static void tar_pax_record(TarOut *records, const char *key, const char *value, size_t value_len) {
    size_t key_len = strlen(key);
    // The length covers the digits, the space, "key=value" and the newline, so
    // it depends on its own digit count: iterate until the two agree.
    size_t body = key_len + 1 + value_len + 1; // "key=value\n"
    size_t len = body + 2;
    for (;;) {
        char digits[24];
        int n = snprintf(digits, sizeof digits, "%zu", len);
        size_t want = 1 + body + (size_t)n; // space, body, digits
        if (want == len) break;
        len = want;
    }
    char digits[24];
    int n = snprintf(digits, sizeof digits, "%zu", len);
    tar_put(records, digits, (size_t)n);
    tar_put(records, " ", 1);
    tar_put(records, key, key_len);
    tar_put(records, "=", 1);
    tar_put(records, value, value_len);
    tar_put(records, "\n", 1);
}

static const char *opt_string(Value o, const char *key, size_t *len) {
    Value v = tandem_member_get_optional(o, key, 0, 0);
    if (!is_str(v)) {
        *len = 0;
        return NULL;
    }
    *len = str_view(v)->len;
    return str_view(v)->data;
}

static double opt_number(Value o, const char *key, double fallback) {
    Value v = tandem_member_get_optional(o, key, 0, 0);
    if (!is_num(v)) return fallback;
    return to_double(v);
}

// tar.write(entries) -> the archive's bytes.
static Value tar_write(Value entries) {
    if (!is_arr(entries)) {
        tandem_throw(tandem_error_new("Type error: tar.write expects an array of entries"));
        return V_UNDEF;
    }
    Arr *list = as_arr(entries);
    TarOut out = {NULL, 0, 0, true};

    for (uint32_t i = 0; i < list->len && out.ok; i++) {
        Value e = list->data[i];
        if (!is_objmap(e)) {
            tandem_throw(tandem_error_new("Type error: tar.write: every entry is an object"));
            free(out.data);
            return V_UNDEF;
        }
        size_t name_len = 0;
        const char *name = opt_string(e, "name", &name_len);
        if (!name || name_len == 0) {
            tandem_throw(tandem_error_new("Type error: tar.write: an entry needs a name"));
            free(out.data);
            return V_UNDEF;
        }
        size_t kind_len = 0;
        const char *kind = opt_string(e, "type", &kind_len);
        if (!kind) {
            kind = "file";
            kind_len = 4;
        }
        size_t link_len = 0;
        const char *link = opt_string(e, "link", &link_len);
        size_t data_len = 0;
        const char *data = opt_string(e, "data", &data_len);

        char type = '0';
        if (kind_len == 3 && memcmp(kind, "dir", 3) == 0) type = '5';
        else if (kind_len == 7 && memcmp(kind, "symlink", 7) == 0) type = '2';
        else if (kind_len == 8 && memcmp(kind, "hardlink", 8) == 0) type = '1';
        else if (kind_len == 4 && memcmp(kind, "fifo", 4) == 0) type = '6';
        else if (kind_len == 4 && memcmp(kind, "char", 4) == 0) type = '3';
        else if (kind_len == 5 && memcmp(kind, "block", 5) == 0) type = '4';
        else if (!(kind_len == 4 && memcmp(kind, "file", 4) == 0)) {
            char msg[96];
            snprintf(msg, sizeof msg, "tar.write: '%s' is not a kind of entry", kind);
            tandem_throw(tandem_error_new(msg));
            free(out.data);
            return V_UNDEF;
        }
        if ((type == '1' || type == '2') && (!link || link_len == 0)) {
            tandem_throw(tandem_error_new("tar.write: a link needs a link target"));
            free(out.data);
            return V_UNDEF;
        }

        // A directory's name carries its trailing slash, which is what makes
        // tar create it rather than a file.
        char *full = NULL;
        const char *path = name;
        size_t path_len = name_len;
        if (type == '5' && name[name_len - 1] != '/') {
            full = (char *)malloc(name_len + 2);
            if (!full) {
                out.ok = false;
                break;
            }
            memcpy(full, name, name_len);
            full[name_len] = '/';
            full[name_len + 1] = 0;
            path = full;
            path_len = name_len + 1;
        }

        // Links and other non-file kinds carry no data blocks.
        size_t stored = 0;
        if (type == '0' || type == '7') stored = data_len;
        unsigned mode = (unsigned)opt_number(e, "mode", type == '5' ? 0755 : 0644);
        double mtime = opt_number(e, "mtime", 0);
        double uid = opt_number(e, "uid", 0);
        double gid = opt_number(e, "gid", 0);

        size_t split = 0;
        bool fits = tar_ustar_split(path, path_len, &split);

        // pax is the fallback for everything the header cannot say.
        TarOut rec = {NULL, 0, 0, true};
        if (!fits) tar_pax_record(&rec, "path", path, path_len);
        if (link_len > 100) tar_pax_record(&rec, "linkpath", link, link_len);
        if (mtime < 0 || mtime > 8589934591.0) {
            char tmp[64];
            int n = snprintf(tmp, sizeof tmp, "%lld", (long long)mtime);
            tar_pax_record(&rec, "mtime", tmp, (size_t)n);
        }
        if (rec.ok && rec.len) {
            unsigned char h[TAR_BLOCK];
            char pax_name[32];
            snprintf(pax_name, sizeof pax_name, "PaxHeaders/%u", (unsigned)i);
            tar_header(h, pax_name, strlen(pax_name), NULL, 0, 0644, 0, 0, rec.len, 0, 'x', NULL, 0);
            tar_put(&out, h, TAR_BLOCK);
            tar_put(&out, rec.data, rec.len);
            size_t pad = tar_round(rec.len) - rec.len;
            if (pad) {
                static const unsigned char zeros[TAR_BLOCK] = {0};
                tar_put(&out, zeros, pad);
            }
        }
        free(rec.data);

        unsigned char h[TAR_BLOCK];
        // ustar's split is prefix, then the name *after* the slash: the slash
        // itself belongs to neither field.
        const char *leaf = split ? path + split + 1 : path;
        size_t leaf_len = split ? path_len - split - 1 : path_len;
        tar_header(h, leaf, leaf_len, path, split, mode, uid, gid, stored, mtime, type, link,
                   link_len);
        tar_put(&out, h, TAR_BLOCK);
        if (stored) {
            tar_put(&out, data, stored);
            size_t pad = tar_round(stored) - stored;
            if (pad) {
                static const unsigned char zeros[TAR_BLOCK] = {0};
                tar_put(&out, zeros, pad);
            }
        }
        free(full);
    }

    if (out.ok) {
        static const unsigned char zeros[TAR_BLOCK * 2] = {0};
        tar_put(&out, zeros, sizeof zeros);
    }
    if (!out.ok) {
        free(out.data);
        tandem_throw(tandem_error_new("tar: out of memory writing the archive"));
        return V_UNDEF;
    }
    Value r = tandem_str_new((const char *)out.data, out.len);
    free(out.data);
    return r;
}
