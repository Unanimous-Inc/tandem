// XZ: the system liblzma behind two calls.
//
// The container is the .xz stream, so `xz -d` reads what this writes and the
// files `xz` writes are read here. Writing uses the library's easy encoder at
// a preset level with a CRC64 check; reading grows an output buffer until the
// stream decoder reports the whole stream consumed, which handles a stream
// whose size the footer states only at the end.
//
// The build links the system liblzma when the machine has it. Without it this
// file still compiles and every call answers the same Error saying the build
// has no xz, so a program that cannot run says so at the call instead of
// failing to link.

#define _GNU_SOURCE
#include "tandem.h"

#include <stdlib.h>
#include <string.h>

#ifdef TANDEM_NO_LZMA

Value tandem_xz_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    tandem_throw(tandem_error_new(
        "xz: this Tandem build has no xz support (liblzma was not found at "
        "build time)"));
    return V_UNDEF;
}

#else

#include <lzma.h>

static Value xz_compress(Value v, Value a1) {
    if (!is_str(v)) {
        tandem_throw(tandem_error_new("Type error: xz.compress expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(v);
    uint32_t preset = 6;
    if (is_num(a1)) {
        double d = tandem_to_number(a1, "xz.compress level", 0, 0);
        int n = (int)d;
        if (d != (double)n || n < 0 || n > 9) {
            tandem_throw(tandem_error_new("Range error: xz.compress: level is 0 to 9"));
            return V_UNDEF;
        }
        preset = (uint32_t)n;
    }
    size_t bound = lzma_stream_buffer_bound(s->len);
    unsigned char *out = (unsigned char *)malloc(bound ? bound : 1);
    if (!out) {
        tandem_throw(tandem_error_new("xz: out of memory compressing"));
        return V_UNDEF;
    }
    size_t out_pos = 0;
    lzma_ret rc = lzma_easy_buffer_encode(preset, LZMA_CHECK_CRC64, NULL,
                                          (const uint8_t *)s->data, s->len, out,
                                          &out_pos, bound);
    if (rc != LZMA_OK) {
        free(out);
        char msg[120];
        snprintf(msg, sizeof msg, "xz.compress: liblzma error %d", (int)rc);
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    Value r = tandem_str_new((const char *)out, out_pos);
    free(out);
    return r;
}

static Value xz_decompress(Value v) {
    if (!is_str(v)) {
        tandem_throw(tandem_error_new("Type error: xz.decompress expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(v);
    size_t cap = s->len < 1024 ? 4096 : s->len * 4;
    for (int tries = 0; tries < 24; tries++) {
        unsigned char *out = (unsigned char *)malloc(cap);
        if (!out) {
            tandem_throw(tandem_error_new("xz: out of memory decompressing"));
            return V_UNDEF;
        }
        uint64_t memlimit = UINT64_MAX;
        size_t in_pos = 0, out_pos = 0;
        lzma_ret rc = lzma_stream_buffer_decode(&memlimit, 0, NULL,
                                                (const uint8_t *)s->data, &in_pos, s->len,
                                                out, &out_pos, cap);
        if (rc == LZMA_OK) {
            Value r = tandem_str_new((const char *)out, out_pos);
            free(out);
            return r;
        }
        free(out);
        if (rc == LZMA_BUF_ERROR) {
            cap *= 2;
            continue;
        }
        char msg[120];
        snprintf(msg, sizeof msg, "xz.decompress: liblzma error %d", (int)rc);
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    tandem_throw(tandem_error_new("xz.decompress: the stream is too large"));
    return V_UNDEF;
}

Value tandem_xz_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a2;
    switch (id) {
    case M_XZ_COMPRESS:
        return xz_compress(a0, a1);
    case M_XZ_DECOMPRESS:
        return xz_decompress(a0);
    default:
        tandem_throw(tandem_error_new("xz: unknown method"));
        return V_UNDEF;
    }
}

#endif
