// A zip archive, read and written: the central directory is the index, and a
// member is stored or deflated.
//
// The file is a run of local headers, each followed by its member's bytes, then
// a central directory that repeats every member's record together with the
// offset of its local header, then an end record that points at the directory.
// Reading goes through the directory rather than walking the local headers,
// because the directory is the archive's own index: a self-extracting file has
// a stub in front of the first header, and the directory is what still finds
// every member. A member's bytes are checked against the CRC-32 the record
// carries, so a truncated or corrupt member fails instead of answering bytes.
//
// The two methods every tool writes are here: stored (0) and deflate (8). The
// deflate stream is the raw RFC 1951 the gzip module already carries, so this
// module is the container: names, sizes, checksums, and the offsets that tie
// the three records together. A writer chooses deflate per member and falls
// back to stored when deflate would make the member larger.

#include "tandem.h"

#include <stdlib.h>
#include <string.h>

#define ZIP_MAX 16

static uint16_t z16(const unsigned char *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t z32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void zput16(unsigned char *p, unsigned v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}

static void zput32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

typedef struct {
    size_t hdr;       // offset of the central directory record
    size_t name_at;
    size_t name_len;
    size_t data_at;   // offset of the member's bytes
    size_t csize;
    size_t usize;
    unsigned method;
    uint32_t crc;
    uint32_t time, date; // as the record stores them (DOS time and date)
} ZipEntry;

typedef struct {
    bool open;
    unsigned char *buf;
    size_t len;
    ZipEntry *entries;
    size_t count;
} ZipArchive;

static ZipArchive g_zips[ZIP_MAX];

static const char *opt_string(Value o, const char *key, size_t *len) {
    Value v = tandem_member_get_optional(o, key, 0, 0);
    if (!is_str(v)) {
        *len = 0;
        return NULL;
    }
    *len = str_view(v)->len;
    return str_view(v)->data;
}

static bool opt_number(Value o, const char *key, double *out) {
    Value v = tandem_member_get_optional(o, key, 0, 0);
    if (!is_num(v)) return false;
    *out = to_double(v);
    return true;
}

static ZipArchive *zip_of(Value v, const char *what) {
    double d = tandem_to_number(v, what, 0, 0);
    int i = (int)d;
    if (d != (double)i || i < 1 || i > ZIP_MAX || !g_zips[i - 1].open) {
        char msg[96];
        snprintf(msg, sizeof msg, "Range error: %s: not an open archive", what);
        tandem_throw(tandem_error_new(msg));
        return NULL;
    }
    return &g_zips[i - 1];
}

static void zip_release(ZipArchive *a) {
    free(a->buf);
    free(a->entries);
    memset(a, 0, sizeof *a);
}

// The end record sits at the very end but for its comment, so the search walks
// back from the tail over the largest comment a zip may carry, and a record
// whose comment length does not reach the end of the file is not the record.
static bool zip_find_end(const unsigned char *b, size_t len, size_t *at) {
    if (len < 22) return false;
    size_t low = len > 22 + 65535 ? len - 22 - 65535 : 0;
    for (size_t i = len - 22 + 1; i-- > low;) {
        if (z32(b + i) != 0x06054b50u) continue;
        if (i + 22 + z16(b + i + 20) != len) continue;
        *at = i;
        return true;
    }
    return false;
}

static bool zip_parse(ZipArchive *a) {
    size_t end = 0;
    if (!zip_find_end(a->buf, a->len, &end)) return false;
    uint16_t n = z16(a->buf + end + 10);
    size_t cd_len = z32(a->buf + end + 12);
    size_t cd_at = z32(a->buf + end + 16);
    // 0xFFFF entries or offsets mean the real values live in the zip64 records,
    // which this reader does not take; better to refuse than to read the lows.
    if (n == 0xFFFF || cd_at == 0xFFFFFFFFu || cd_len == 0xFFFFFFFFu) return false;
    if (cd_at > a->len || cd_len > a->len - cd_at) return false;

    a->entries = (ZipEntry *)calloc(n ? n : 1, sizeof(ZipEntry));
    if (!a->entries) return false;

    size_t pos = cd_at;
    for (size_t i = 0; i < n; i++) {
        if (pos + 46 > a->len || z32(a->buf + pos) != 0x02014b50u) return false;
        const unsigned char *p = a->buf + pos;
        ZipEntry *e = &a->entries[i];
        e->hdr = pos;
        e->method = z16(p + 10);
        e->time = z16(p + 12);
        e->date = z16(p + 14);
        e->crc = z32(p + 16);
        e->csize = z32(p + 20);
        e->usize = z32(p + 24);
        e->name_len = z16(p + 28);
        size_t extra = z16(p + 30);
        size_t comment = z16(p + 32);
        size_t local = z32(p + 42);
        if (e->csize == 0xFFFFFFFFu || e->usize == 0xFFFFFFFFu || local == 0xFFFFFFFFu)
            return false;
        if (pos + 46 + e->name_len > a->len) return false;
        e->name_at = pos + 46;
        // The local header's own name and extra fields decide where the bytes
        // begin: the directory's copy of those lengths may differ from it.
        if (local + 30 > a->len || z32(a->buf + local) != 0x04034b50u) return false;
        size_t l_name = z16(a->buf + local + 26);
        size_t l_extra = z16(a->buf + local + 28);
        size_t data_at = local + 30 + l_name + l_extra;
        if (data_at > a->len || e->csize > a->len - data_at) return false;
        e->data_at = data_at;
        pos += 46 + e->name_len + extra + comment;
    }
    a->count = n;
    return true;
}

// A member's bytes, inflated when it was deflated, and checked against the
// checksum the directory recorded.
static bool zip_member(ZipArchive *a, ZipEntry *e, unsigned char **out, size_t *out_len,
                       const char **why) {
    if (e->method == 0) {
        unsigned char *d = (unsigned char *)malloc(e->csize ? e->csize : 1);
        if (!d) {
            *why = "out of memory reading the member";
            return false;
        }
        if (e->csize) memcpy(d, a->buf + e->data_at, e->csize);
        *out = d;
        *out_len = e->csize;
    } else if (e->method == 8) {
        if (e->csize == 0 && e->usize == 0) {
            *out = (unsigned char *)malloc(1);
            if (!*out) {
                *why = "out of memory reading the member";
                return false;
            }
            *out_len = 0;
        } else if (!tandem_inflate_raw(a->buf + e->data_at, e->csize, out, out_len)) {
            *why = "the deflate stream could not be read";
            return false;
        }
    } else {
        char msg[96];
        snprintf(msg, sizeof msg, "compression method %u is not supported", e->method);
        *why = msg;
        return false;
    }
    if (*out_len != e->usize || tandem_crc32_run(0, *out, *out_len) != e->crc) {
        free(*out);
        *out = NULL;
        *why = "the member's checksum does not match its bytes";
        return false;
    }
    return true;
}

typedef struct {
    unsigned char *data;
    size_t len, cap;
    bool ok;
} ZipOut;

static void zput(ZipOut *o, const void *p, size_t n) {
    if (!o->ok) return;
    if (o->len + n > o->cap) {
        size_t cap = o->cap ? o->cap : 1024;
        while (cap < o->len + n) cap *= 2;
        unsigned char *d = (unsigned char *)realloc(o->data, cap);
        if (!d) {
            o->ok = false;
            return;
        }
        o->data = d;
        o->cap = cap;
    }
    if (n) memcpy(o->data + o->len, p, n);
    o->len += n;
}

// A Unix time as the DOS pair the header carries: seconds in two-second steps,
// the date counted from 1980. Times before 1980 and past 2107 clamp, which is
// what every writer does because the field cannot hold them.
static void zip_dos_time(double t, uint32_t *time, uint32_t *date) {
    long long s = (long long)t;
    if (s < 0) s = 0;
    long long days = s / 86400;
    long long secs = s % 86400;
    // Civil date from days since 1970-01-01 (Howard Hinnant's algorithm).
    long long z = days + 719468;
    long long era = (z >= 0 ? z : z - 146096) / 146097;
    long long doe = z - era * 146097;
    long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long y = yoe + era * 400;
    long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long long mp = (5 * doy + 2) / 153;
    long long d = doy - (153 * mp + 2) / 5 + 1;
    long long m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    if (y < 1980) {
        *date = (1 << 5) | 1;
        *time = 0;
        return;
    }
    if (y > 2107) y = 2107;
    *date = (uint32_t)(((y - 1980) << 9) | (m << 5) | d);
    *time = (uint32_t)(((secs / 3600) << 11) | (((secs / 60) % 60) << 5) | ((secs % 60) / 2));
}

// zip.write(entries) -> the archive's bytes. An entry is {name, data, method?,
// level?, mtime?}: method is "deflate" (the default) or "store", level is 0-9
// for the deflated ones, and mtime is seconds since 1970.
static Value zip_write(Value entries) {
    if (!is_arr(entries)) {
        tandem_throw(tandem_error_new("Type error: zip.write expects an array of entries"));
        return V_UNDEF;
    }
    Arr *list = as_arr(entries);
    ZipOut out = {NULL, 0, 0, true};
    ZipOut cd = {NULL, 0, 0, true};

    for (uint32_t i = 0; i < list->len && out.ok && cd.ok; i++) {
        Value e = list->data[i];
        if (!is_objmap(e)) {
            tandem_throw(tandem_error_new("Type error: zip.write: every entry is an object"));
            free(out.data);
            free(cd.data);
            return V_UNDEF;
        }
        size_t name_len = 0;
        const char *name = opt_string(e, "name", &name_len);
        if (!name || name_len == 0) {
            tandem_throw(tandem_error_new("Type error: zip.write: an entry needs a name"));
            free(out.data);
            free(cd.data);
            return V_UNDEF;
        }
        if (name_len > 0xFFFF) {
            tandem_throw(tandem_error_new("Range error: zip.write: the name is too long"));
            free(out.data);
            free(cd.data);
            return V_UNDEF;
        }
        size_t data_len = 0;
        const char *data = opt_string(e, "data", &data_len);
        if (!data) {
            data = "";
            data_len = 0;
        }

        size_t method_len = 0;
        const char *method = opt_string(e, "method", &method_len);
        bool want_store = false;
        if (method && method_len) {
            if (method_len == 7 && memcmp(method, "deflate", 7) == 0) want_store = false;
            else if (method_len == 5 && memcmp(method, "store", 5) == 0) want_store = true;
            else {
                char msg[96];
                snprintf(msg, sizeof msg, "zip.write: '%s' is not a compression method", method);
                tandem_throw(tandem_error_new(msg));
                free(out.data);
                free(cd.data);
                return V_UNDEF;
            }
        }

        int level = 6;
        double lv = 0;
        if (opt_number(e, "level", &lv)) {
            int n = (int)lv;
            double d = lv;
            if (d != (double)n || n < 0 || n > 9) {
                tandem_throw(tandem_error_new("Range error: zip.write: level is 0 to 9"));
                free(out.data);
                free(cd.data);
                return V_UNDEF;
            }
            level = n;
        }

        unsigned char *comp = NULL;
        size_t comp_len = 0;
        unsigned method_id = 0;
        const unsigned char *stored = (const unsigned char *)data;
        size_t stored_len = data_len;
        if (!want_store && data_len) {
            if (tandem_deflate_raw(stored, stored_len, level, &comp, &comp_len) &&
                comp_len < stored_len) {
                method_id = 8;
                stored = comp;
                stored_len = comp_len;
            }
        }
        uint32_t crc = tandem_crc32_run(0, (const unsigned char *)data, data_len);
        uint32_t tm = 0, dt = 0;
        double mv = 0;
        zip_dos_time(opt_number(e, "mtime", &mv) ? mv : 0, &tm, &dt);

        if (data_len > 0xFFFFFFFEu || stored_len > 0xFFFFFFFEu) {
            free(comp);
            tandem_throw(tandem_error_new("Range error: zip.write: a member is too large for zip"));
            free(out.data);
            free(cd.data);
            return V_UNDEF;
        }
        size_t local_at = out.len;

        unsigned char lh[30];
        memset(lh, 0, sizeof lh);
        zput32(lh + 0, 0x04034b50u);
        zput16(lh + 4, 20);
        zput16(lh + 6, 0);
        zput16(lh + 8, method_id);
        zput16(lh + 10, tm);
        zput16(lh + 12, dt);
        zput32(lh + 14, crc);
        zput32(lh + 18, (uint32_t)stored_len);
        zput32(lh + 22, (uint32_t)data_len);
        zput16(lh + 26, (unsigned)name_len);
        zput16(lh + 28, 0);
        zput(&out, lh, sizeof lh);
        zput(&out, name, name_len);
        zput(&out, stored, stored_len);
        free(comp);

        unsigned char ch[46];
        memset(ch, 0, sizeof ch);
        zput32(ch + 0, 0x02014b50u);
        zput16(ch + 4, 0x031E); // made by Unix, version 3.0, so the mode is read
        zput16(ch + 6, 20);
        zput16(ch + 8, 0);
        zput16(ch + 10, method_id);
        zput16(ch + 12, tm);
        zput16(ch + 14, dt);
        zput32(ch + 16, crc);
        zput32(ch + 20, (uint32_t)stored_len);
        zput32(ch + 24, (uint32_t)data_len);
        zput16(ch + 28, (unsigned)name_len);
        zput16(ch + 30, 0);
        zput16(ch + 32, 0);
        zput16(ch + 34, 0);
        zput16(ch + 36, 0);
        zput32(ch + 38, data_len && name[name_len - 1] == '/' ? 0x41ED0010u : 0x81A40000u);
        zput32(ch + 42, (uint32_t)local_at);
        zput(&cd, ch, sizeof ch);
        zput(&cd, name, name_len);
    }

    if (!out.ok || !cd.ok || list->len > 0xFFFFu) {
        free(out.data);
        free(cd.data);
        tandem_throw(tandem_error_new("zip: out of memory writing the archive"));
        return V_UNDEF;
    }

    unsigned char eo[22];
    memset(eo, 0, sizeof eo);
    zput32(eo + 0, 0x06054b50u);
    zput16(eo + 8, (unsigned)list->len);
    zput16(eo + 10, (unsigned)list->len);
    zput32(eo + 12, (uint32_t)cd.len);
    zput32(eo + 16, (uint32_t)out.len);
    zput(&out, cd.data, cd.len);
    zput(&out, eo, sizeof eo);
    free(cd.data);
    if (!out.ok) {
        free(out.data);
        tandem_throw(tandem_error_new("zip: out of memory writing the archive"));
        return V_UNDEF;
    }
    Value r = tandem_str_new((const char *)out.data, out.len);
    free(out.data);
    return r;
}

Value tandem_zip_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    switch (id) {
    case M_ZIP_READ: {
        if (!is_str(a0)) {
            tandem_throw(tandem_error_new("Type error: zip.read expects the archive's bytes"));
            return V_UNDEF;
        }
        Str *s = str_view(a0);
        int slot = -1;
        for (int i = 0; i < ZIP_MAX; i++)
            if (!g_zips[i].open) {
                slot = i;
                break;
            }
        if (slot < 0) {
            tandem_throw(tandem_error_new("zip: 16 archives are already open"));
            return V_UNDEF;
        }
        ZipArchive *a = &g_zips[slot];
        memset(a, 0, sizeof *a);
        a->buf = (unsigned char *)malloc(s->len ? s->len : 1);
        if (!a->buf) {
            memset(a, 0, sizeof *a);
            tandem_throw(tandem_error_new("zip: out of memory reading the archive"));
            return V_UNDEF;
        }
        memcpy(a->buf, s->data, s->len);
        a->len = s->len;
        a->open = true;
        if (!zip_parse(a)) {
            zip_release(a);
            tandem_throw(tandem_error_new("zip: the archive could not be read"));
            return V_UNDEF;
        }
        return from_double((double)(slot + 1));
    }
    case M_ZIP_COUNT: {
        ZipArchive *a = zip_of(a0, "zip.count");
        if (!a) return V_UNDEF;
        return from_double((double)a->count);
    }
    case M_ZIP_ENTRY: {
        ZipArchive *a = zip_of(a0, "zip.entry");
        if (!a) return V_UNDEF;
        double d = tandem_to_number(a1, "zip.entry", 0, 0);
        int i = (int)d;
        if (d != (double)i || i < 0 || (size_t)i >= a->count) {
            tandem_throw(tandem_error_new("Range error: zip.entry: no entry at that index"));
            return V_UNDEF;
        }
        ZipEntry *e = &a->entries[i];
        const char *name = (const char *)a->buf + e->name_at;
        Value o = tandem_objmap_new();
        tandem_objmap_set(o, "name", tandem_str_new(name, e->name_len));
        tandem_objmap_set(o, "method",
                          tandem_str_new(e->method == 8 ? "deflate" : "store", e->method == 8 ? 7 : 5));
        tandem_objmap_set(o, "size", from_double((double)e->usize));
        tandem_objmap_set(o, "packed", from_double((double)e->csize));
        tandem_objmap_set(o, "crc", from_double((double)e->crc));
        tandem_objmap_set(o, "dir",
                          e->name_len && name[e->name_len - 1] == '/' ? V_TRUE : V_FALSE);
        return o;
    }
    case M_ZIP_DATA: {
        ZipArchive *a = zip_of(a0, "zip.data");
        if (!a) return V_UNDEF;
        double d = tandem_to_number(a1, "zip.data", 0, 0);
        int i = (int)d;
        if (d != (double)i || i < 0 || (size_t)i >= a->count) {
            tandem_throw(tandem_error_new("Range error: zip.data: no entry at that index"));
            return V_UNDEF;
        }
        ZipEntry *e = &a->entries[i];
        if (e->name_len && ((const char *)a->buf)[e->name_at + e->name_len - 1] == '/')
            return tandem_str_new("", 0);
        unsigned char *out = NULL;
        size_t out_len = 0;
        const char *why = "";
        if (!zip_member(a, e, &out, &out_len, &why)) {
            char msg[160];
            snprintf(msg, sizeof msg, "zip.data: %s", why);
            tandem_throw(tandem_error_new(msg));
            return V_UNDEF;
        }
        Value r = tandem_str_new((const char *)out, out_len);
        free(out);
        return r;
    }
    case M_ZIP_FIND: {
        ZipArchive *a = zip_of(a0, "zip.find");
        if (!a) return V_UNDEF;
        if (!is_str(a1)) {
            tandem_throw(tandem_error_new("Type error: zip.find expects a name"));
            return V_UNDEF;
        }
        Str *s = str_view(a1);
        for (size_t i = 0; i < a->count; i++) {
            ZipEntry *e = &a->entries[i];
            if (e->name_len == s->len && memcmp(a->buf + e->name_at, s->data, s->len) == 0)
                return from_double((double)i);
        }
        return from_double(-1);
    }
    case M_ZIP_CLOSE: {
        ZipArchive *a = zip_of(a0, "zip.close");
        if (!a) return V_UNDEF;
        zip_release(a);
        return V_UNDEF;
    }
    case M_ZIP_WRITE:
        return zip_write(a0);
    default:
        tandem_throw(tandem_error_new("zip: unknown method"));
        return V_UNDEF;
    }
}
