// Zstandard: the system libzstd behind two calls.
//
// The frame format is zstd's own, so `zstd -d` reads what this writes and the
// frames the `zstd` command writes are read here. Writing takes a level (3 by
// default, the library's own default) and reading takes any frame whose
// content size the header states, falling back to a streaming decode for a
// frame that does not state one.
//
// The build links the system libzstd when the machine has it. Without it this
// file still compiles and every call answers the same Error saying the build
// has no zstd, so a program that cannot run says so at the call instead of
// failing to link.

#define _GNU_SOURCE
#include "tandem.h"

#include <stdlib.h>
#include <string.h>

#ifdef TANDEM_NO_ZSTD

Value tandem_zstd_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    tandem_throw(tandem_error_new(
        "zstd: this Tandem build has no zstd support (libzstd was not found at "
        "build time)"));
    return V_UNDEF;
}

#else

#include <zstd.h>

static Value zstd_compress(Value v, Value a1) {
    if (!is_str(v)) {
        tandem_throw(tandem_error_new("Type error: zstd.compress expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(v);
    int level = 3;
    if (is_num(a1)) {
        double d = tandem_to_number(a1, "zstd.compress level", 0, 0);
        int n = (int)d;
        if (d != (double)n || n < -131072 || n > 22) {
            tandem_throw(tandem_error_new("Range error: zstd.compress: level out of range"));
            return V_UNDEF;
        }
        level = n;
    }
    size_t bound = ZSTD_compressBound(s->len);
    unsigned char *out = (unsigned char *)malloc(bound ? bound : 1);
    if (!out) {
        tandem_throw(tandem_error_new("zstd: out of memory compressing"));
        return V_UNDEF;
    }
    size_t got = ZSTD_compress(out, bound, s->data, s->len, level);
    if (ZSTD_isError(got)) {
        free(out);
        char msg[160];
        snprintf(msg, sizeof msg, "zstd.compress: %s", ZSTD_getErrorName(got));
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    Value r = tandem_str_new((const char *)out, got);
    free(out);
    return r;
}

static Value zstd_decompress(Value v) {
    if (!is_str(v)) {
        tandem_throw(tandem_error_new("Type error: zstd.decompress expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(v);
    const unsigned char *in = (const unsigned char *)s->data;
    size_t n = s->len;
    unsigned long long want = ZSTD_getFrameContentSize(in, n);
    if (want == ZSTD_CONTENTSIZE_ERROR) {
        tandem_throw(tandem_error_new("zstd.decompress: not a zstd frame"));
        return V_UNDEF;
    }
    if (want != ZSTD_CONTENTSIZE_UNKNOWN) {
        if (want > (unsigned long long)0x7FFFFFFF) {
            tandem_throw(tandem_error_new("zstd.decompress: the frame is too large"));
            return V_UNDEF;
        }
        size_t cap = (size_t)want;
        unsigned char *out = (unsigned char *)malloc(cap ? cap : 1);
        if (!out) {
            tandem_throw(tandem_error_new("zstd: out of memory decompressing"));
            return V_UNDEF;
        }
        size_t got = ZSTD_decompress(out, cap, in, n);
        if (ZSTD_isError(got)) {
            free(out);
            char msg[160];
            snprintf(msg, sizeof msg, "zstd.decompress: %s", ZSTD_getErrorName(got));
            tandem_throw(tandem_error_new(msg));
            return V_UNDEF;
        }
        Value r = tandem_str_new((const char *)out, got);
        free(out);
        return r;
    }
    // A frame that does not state its size: stream it into a growing buffer.
    ZSTD_DStream *ds = ZSTD_createDStream();
    if (!ds) {
        tandem_throw(tandem_error_new("zstd: out of memory decompressing"));
        return V_UNDEF;
    }
    ZSTD_initDStream(ds);
    size_t cap = 65536, len = 0;
    unsigned char *out = (unsigned char *)malloc(cap);
    if (!out) {
        ZSTD_freeDStream(ds);
        tandem_throw(tandem_error_new("zstd: out of memory decompressing"));
        return V_UNDEF;
    }
    ZSTD_inBuffer ib = {in, n, 0};
    size_t ret = 1;
    while (ib.pos < ib.size) {
        if (len == cap) {
            cap *= 2;
            unsigned char *bigger = (unsigned char *)realloc(out, cap);
            if (!bigger) {
                free(out);
                ZSTD_freeDStream(ds);
                tandem_throw(tandem_error_new("zstd: out of memory decompressing"));
                return V_UNDEF;
            }
            out = bigger;
        }
        ZSTD_outBuffer ob = {out, cap, len};
        ret = ZSTD_decompressStream(ds, &ob, &ib);
        if (ZSTD_isError(ret)) {
            char msg[160];
            snprintf(msg, sizeof msg, "zstd.decompress: %s", ZSTD_getErrorName(ret));
            free(out);
            ZSTD_freeDStream(ds);
            tandem_throw(tandem_error_new(msg));
            return V_UNDEF;
        }
        len = ob.pos;
    }
    ZSTD_freeDStream(ds);
    Value r = tandem_str_new((const char *)out, len);
    free(out);
    return r;
}

Value tandem_zstd_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a2;
    switch (id) {
    case M_ZSTD_COMPRESS:
        return zstd_compress(a0, a1);
    case M_ZSTD_DECOMPRESS:
        return zstd_decompress(a0);
    default:
        tandem_throw(tandem_error_new("zstd: unknown method"));
        return V_UNDEF;
    }
}

#endif
