// Tandem runtime for the wasm32-wasip1 target: the program entry point and
// the stubs for every subsystem the browser build does not carry.
//
// Only the language core is compiled into the wasm runtime (core.c,
// builtins.c, objects.c, regex.c, unicode.c, path.c). Sockets, files,
// processes, threads, signals, dlopen and native-stack coroutines are absent:
// each entry point answers by raising a Tandem error naming the subsystem, so
// a program that reaches for one is told plainly instead of silently doing
// nothing. A virtual in-memory filesystem is planned for a later version.

#include "tandem.h"
#include "crypto.h"
#include <stdlib.h>
#include <time.h>

#if defined(__wasm__)

// ---- fetch bridge ---------------------------------------------------------
//
// The host (playground/wasi-shim.js) implements a suspending fetch import:
// the call yields the flow while fetch() is in flight, then returns a pointer
// to a result buffer it allocated with the exported tandem_wasm_fetch_alloc.
// Layout: int32 status, bodyLen, errLen, statusTextLen, then body, error and
// status text bytes. Only GET/POST/request are bridged; no streaming, no
// request headers, no response headers.
__attribute__((import_module("tandem"), import_name("tandem_wasm_fetch")))
int32_t tandem_wasm_fetch(const char *method, int32_t method_len,
                          const char *url, int32_t url_len,
                          const char *body, int32_t body_len);

// Streaming: open a response (headers returned, body left in the host's
// reader), then pull chunks one suspending import at a time until a call says
// done. Open's buffer is [status, handle, errLen, textLen, err..., text...];
// next's is [done, chunkLen, errLen, chunk..., err...].
__attribute__((import_module("tandem"), import_name("tandem_wasm_fetch_open")))
int32_t tandem_wasm_fetch_open(const char *method, int32_t method_len,
                               const char *url, int32_t url_len,
                               const char *body, int32_t body_len);
__attribute__((import_module("tandem"), import_name("tandem_wasm_fetch_next")))
int32_t tandem_wasm_fetch_next(int32_t handle);
__attribute__((import_module("tandem"), import_name("tandem_wasm_fetch_close")))
void tandem_wasm_fetch_close(int32_t handle);

__attribute__((export_name("tandem_wasm_fetch_alloc")))
void *tandem_wasm_fetch_alloc(int32_t n) { return malloc((size_t)n); }

static Str *wasm_str_arg(Value v, const char *what) {
    if (!is_str(v)) {
        char buf[96];
        snprintf(buf, sizeof buf, "http.%s expects a string", what);
        tandem_throw(tandem_error_new(buf));
        return NULL;
    }
    return str_view(v);
}

static Value wasm_fetch_on_chunk(Value options) {
    if (!is_objmap(options) || !tandem_objmap_has(options, "onChunk"))
        return V_UNDEF;
    return tandem_objmap_get(options, "onChunk", 0, 0);
}

static Value wasm_fetch_stream_call(const char *method, Value url_v, Value body_v,
                                    Value on_chunk) {
    Str *url = wasm_str_arg(url_v, "get");
    const char *body = NULL;
    size_t body_len = 0;
    if (body_v != V_UNDEF) {
        Str *b = wasm_str_arg(body_v, "post");
        body = b->data;
        body_len = b->len;
    }
    int32_t res = tandem_wasm_fetch_open(method, (int32_t)strlen(method),
                                         url->data, (int32_t)url->len,
                                         body, (int32_t)body_len);
    if (!res) {
        tandem_throw(tandem_error_new("fetch: the host returned no response"));
        return V_UNDEF;
    }
    unsigned char *p = (unsigned char *)(uintptr_t)res;
    int32_t status = 0, handle = 0, err_len = 0, text_len = 0;
    memcpy(&status, p, 4);
    memcpy(&handle, p + 4, 4);
    memcpy(&err_len, p + 8, 4);
    memcpy(&text_len, p + 12, 4);
    Value err_value = V_UNDEF;
    char *err_msg = NULL;
    if (err_len > 0) {
        err_msg = (char *)malloc((size_t)err_len + 8);
        if (err_msg) {
            memcpy(err_msg, "fetch: ", 7);
            memcpy(err_msg + 7, (const char *)(p + 16), (size_t)err_len);
            err_msg[7 + err_len] = 0;
        }
        free(p);
        if (err_msg) {
            err_value = tandem_error_new(err_msg);
            free(err_msg);
        }
        tandem_throw(err_value != V_UNDEF ? err_value
                                          : tandem_error_new("fetch: host error"));
        return V_UNDEF;
    }
    Value out = tandem_objmap_new();
    tandem_objmap_set(out, "status", from_double((double)status));
    tandem_objmap_set(out, "statusText",
                      tandem_str_new((const char *)(p + 16 + err_len), (size_t)text_len));
    tandem_objmap_set(out, "headers", tandem_objmap_new());
    tandem_objmap_set(out, "body", tandem_str_new("", 0));
    tandem_objmap_set(out, "streamed", V_TRUE);
    free(p);
    double chunks = 0;
    for (;;) {
        int32_t next = tandem_wasm_fetch_next(handle);
        if (!next) {
            tandem_wasm_fetch_close(handle);
            tandem_throw(tandem_error_new("fetch: the host returned no chunk"));
            return V_UNDEF;
        }
        unsigned char *q = (unsigned char *)(uintptr_t)next;
        int32_t done = 0, chunk_len = 0, chunk_err = 0;
        memcpy(&done, q, 4);
        memcpy(&chunk_len, q + 4, 4);
        memcpy(&chunk_err, q + 8, 4);
        if (chunk_err > 0) {
            char *msg = (char *)malloc((size_t)chunk_err + 8);
            if (msg) {
                memcpy(msg, "fetch: ", 7);
                memcpy(msg + 7, (const char *)(q + 12), (size_t)chunk_err);
                msg[7 + chunk_err] = 0;
            }
            free(q);
            tandem_wasm_fetch_close(handle);
            Value e = msg ? tandem_error_new(msg) : tandem_error_new("fetch: stream error");
            free(msg);
            tandem_throw(e);
            return V_UNDEF;
        }
        if (chunk_len > 0) {
            Value arg = tandem_str_new((const char *)(q + 12), (size_t)chunk_len);
            free(q);
            chunks += 1;
            Value argv[1] = {arg};
            tandem_call(on_chunk, 1, argv, 0, 0);
            if (tandem_exception_flag) {
                tandem_wasm_fetch_close(handle);
                return V_UNDEF;
            }
        } else {
            free(q);
        }
        if (done) break;
    }
    tandem_objmap_set(out, "chunks", from_double(chunks));
    return out;
}

static Value wasm_fetch_call(const char *method, Value url_v, Value body_v,
                             Value options) {
    Value on_chunk = wasm_fetch_on_chunk(options);
    if (on_chunk != V_UNDEF)
        return wasm_fetch_stream_call(method, url_v, body_v, on_chunk);
    Str *url = wasm_str_arg(url_v, "get");
    const char *body = NULL;
    size_t body_len = 0;
    if (body_v != V_UNDEF) {
        Str *b = wasm_str_arg(body_v, "post");
        body = b->data;
        body_len = b->len;
    }
    int32_t res = tandem_wasm_fetch(method, (int32_t)strlen(method),
                                    url->data, (int32_t)url->len,
                                    body, (int32_t)body_len);
    if (!res) {
        tandem_throw(tandem_error_new("fetch: the host returned no response"));
        return V_UNDEF;
    }
    unsigned char *p = (unsigned char *)(uintptr_t)res;
    int32_t status = 0, body_len_r = 0, err_len = 0, text_len = 0;
    memcpy(&status, p, 4);
    memcpy(&body_len_r, p + 4, 4);
    memcpy(&err_len, p + 8, 4);
    memcpy(&text_len, p + 12, 4);
    const char *body_p = (const char *)(p + 16);
    const char *err_p = body_p + body_len_r;
    const char *text_p = err_p + err_len;
    Value out;
    if (err_len > 0) {
        char msg[256];
        size_t n = (size_t)err_len < sizeof msg - 16 ? (size_t)err_len : sizeof msg - 17;
        memcpy(msg + 7, err_p, n);
        memcpy(msg, "fetch: ", 7);
        msg[7 + n] = 0;
        free(p);
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    out = tandem_objmap_new();
    tandem_objmap_set(out, "status", from_double((double)status));
    tandem_objmap_set(out, "statusText", tandem_str_new(text_p, (size_t)text_len));
    tandem_objmap_set(out, "headers", tandem_objmap_new());
    tandem_objmap_set(out, "body", tandem_str_new(body_p, (size_t)body_len_r));
    free(p);
    return out;
}

static Value wasm_unsupported(const char *what) {
    char buf[128];
    snprintf(buf, sizeof buf, "%s is not available in the wasm build", what);
    tandem_panic(buf, 0, 0);
    return V_UNDEF;
}

Value tandem_canvas_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3, Value a4, Value a5) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("canvas");
}

Value tandem_cbor_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("cbor");
}

Value tandem_csv_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("csv");
}

Value tandem_dns_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3, Value a4, Value a5) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("network (dns)");
}

Value tandem_fs_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3, Value a4, Value a5) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("filesystem");
}

Value tandem_h2_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3, Value a4, Value a5) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("network (http/2)");
}

Value tandem_http_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3, Value a4, Value a5) {
    (void)argc; (void)a4; (void)a5;
    switch (id) {
        case M_HTTP_REQUEST: {
            Str *method = wasm_str_arg(a0, "request");
            return wasm_fetch_call(method->data, a1, argc >= 4 ? a3 : V_UNDEF,
                                   argc >= 5 ? a4 : V_UNDEF);
        }
        case M_HTTP_GET:
            return wasm_fetch_call("GET", a0, V_UNDEF, argc >= 3 ? a2 : V_UNDEF);
        case M_HTTP_POST:
            return wasm_fetch_call("POST", a0, a1, argc >= 4 ? a3 : V_UNDEF);
        case M_HTTP_STATUS_TEXT: {
            // The bridge reads status text off the response when it can, and
            // the small shared phrase table is already in the language core.
            int code = is_num(a0) ? (int)to_double(a0) : 0;
            const char *text = "";
            switch (code) {
                case 200: text = "OK"; break;
                case 201: text = "Created"; break;
                case 204: text = "No Content"; break;
                case 301: text = "Moved Permanently"; break;
                case 302: text = "Found"; break;
                case 400: text = "Bad Request"; break;
                case 401: text = "Unauthorized"; break;
                case 403: text = "Forbidden"; break;
                case 404: text = "Not Found"; break;
                case 405: text = "Method Not Allowed"; break;
                case 500: text = "Internal Server Error"; break;
                case 502: text = "Bad Gateway"; break;
                case 503: text = "Service Unavailable"; break;
                default: return V_UNDEF;
            }
            return tandem_str_new(text, strlen(text));
        }
        default:
            return wasm_unsupported("network (http)");
    }
}

Value tandem_image_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3, Value a4, Value a5) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("image");
}

Value tandem_md_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("markdown");
}

Value tandem_msgpack_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("msgpack");
}

Value tandem_net_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3, Value a4, Value a5) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("network");
}

Value tandem_os_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3, Value a4, Value a5) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    switch (id) {
        case M_OS_HRTIME: {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            Value arr = tandem_array_new(2);
            tandem_array_push(arr, from_double((double)ts.tv_sec));
            tandem_array_push(arr, from_double((double)ts.tv_nsec));
            return arr;
        }
        case M_OS_GETENV: {
            if (!is_str(a0)) return V_UNDEF;
            Str *name = str_view(a0);
            char key[128];
            if (name->len >= sizeof key) return V_UNDEF;
            memcpy(key, name->data, name->len);
            key[name->len] = 0;
            const char *v = getenv(key);
            return v ? tandem_str_new(v, strlen(v)) : V_UNDEF;
        }
        default:
            return wasm_unsupported("os");
    }
}

Value tandem_process_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3, Value a4, Value a5) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("process");
}

Value tandem_proto_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("proto");
}

Value tandem_snappy_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("snappy");
}

Value tandem_sqlite_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("sqlite");
}

Value tandem_stream_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3, Value a4, Value a5) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("stream");
}

Value tandem_tar_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("tar");
}

Value tandem_toml_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("toml");
}

Value tandem_tui_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3, Value a4, Value a5) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("tui");
}

Value tandem_ws_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3, Value a4, Value a5) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("network (websocket)");
}

Value tandem_xz_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("xz");
}

Value tandem_yaml_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("yaml");
}

Value tandem_zip_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("zip");
}

Value tandem_zstd_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("zstd");
}

Value tandem_lz4_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("lz4");
}

Value tandem_crush_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    return wasm_unsupported("crush");
}

Value tandem_os_method_many(uint32_t id, int argc, Value *argv) {
    (void)id; (void)argc; (void)argv;
    return wasm_unsupported("os");
}

void tandem_builder_init(void) {}
void tandem_os_set_argv(int argc, char **argv) { (void)argc; (void)argv; }
int tandem_os_exit_status(void) { return 0; }
void tandem_os_run_exit_handlers(void) {}
void tandem_pool_shutdown(void) {}
bool tandem_pool_pending(void) { return false; }
int tandem_pool_event_fd(void) { return -1; }

Value tandem_dyn_libs(void) { return wasm_unsupported("dynamic libraries"); }
Value tandem_dyn_open(Value spec, int line, int col) { (void)spec; (void)line; (void)col; return wasm_unsupported("dynamic libraries"); }
Value tandem_dyn_sym(Value lib, Value name, Value expect, int line, int col) {
    (void)lib; (void)name; (void)expect; (void)line; (void)col;
    return wasm_unsupported("dynamic libraries");
}
Value tandem_dyn_value(Value lib, Value name, Value expect, int line, int col) {
    (void)lib; (void)name; (void)expect; (void)line; (void)col;
    return wasm_unsupported("dynamic libraries");
}

char *tandem_file_path_escape(const char *path) { (void)path; return wasm_unsupported("filesystem"), NULL; }

// The URL helpers are pure string work except for the parser; a program that
// reaches them gets the same plain refusal.
char *tandem_uri_decode(const char *s, bool component, size_t *len) {
    (void)s; (void)component; (void)len;
    tandem_panic("URL handling is not available in the wasm build", 0, 0);
    return NULL;
}
char *tandem_uri_encode(const char *s, bool component) { (void)s; (void)component; return NULL; }
char *tandem_url_decode(const char *s) { (void)s; return NULL; }
char *tandem_url_encode(const char *s, bool keep_reserved) { (void)s; (void)keep_reserved; return NULL; }
char *tandem_url_format_value(Value obj) { (void)obj; return NULL; }
Value tandem_url_parse_value(const char *s) { (void)s; return wasm_unsupported("URL"); }
void tandem_url_parts_clear(UrlParts *u) { if (u) memset(u, 0, sizeof *u); }
bool tandem_url_split(const char *s, UrlParts *u) { (void)s; (void)u; return false; }

// Crypto primitives used by the core (hashing a Map key, base64): plain C,
// but not compiled into the v1 wasm runtime, so the entry points answer false.
size_t tandem_hash_size(TandemHash algo) { (void)algo; return 0; }
bool tandem_hash_from_name(const char *name, TandemHash *out) { (void)name; (void)out; return false; }
void tandem_hash(TandemHash algo, const uint8_t *data, size_t len, uint8_t *out) {
    (void)algo; (void)data; (void)len; (void)out;
}
size_t tandem_hex_encode(const uint8_t *in, size_t len, char *out) { (void)in; (void)len; (void)out; return 0; }
long tandem_base64_encode(const uint8_t *in, size_t inlen, char *out, bool url_safe) {
    (void)in; (void)inlen; (void)out; (void)url_safe; return -1;
}
long tandem_base64_decode(const char *in, size_t inlen, uint8_t *out, bool url_safe) {
    (void)in; (void)inlen; (void)out; (void)url_safe; return -1;
}
void tandem_md5(const uint8_t *data, size_t len, uint8_t out[16]) { (void)data; (void)len; memset(out, 0, 16); }
void tandem_sha1(const uint8_t *data, size_t len, uint8_t out[20]) { (void)data; (void)len; memset(out, 0, 20); }
void tandem_sha256(const uint8_t *data, size_t len, uint8_t out[32]) { (void)data; (void)len; memset(out, 0, 32); }
void tandem_sha512(const uint8_t *data, size_t len, uint8_t out[64]) { (void)data; (void)len; memset(out, 0, 64); }
void tandem_hmac(TandemHash algo, const uint8_t *key, size_t keylen,
                 const uint8_t *msg, size_t msglen, uint8_t *out, size_t *outlen) {
    (void)algo; (void)key; (void)keylen; (void)msg; (void)msglen; (void)out;
    if (outlen) *outlen = 0;
}
void tandem_pbkdf2(TandemHash algo, const uint8_t *password, size_t pwlen,
                   const uint8_t *salt, size_t saltlen, uint32_t iter, uint8_t *out, size_t outlen) {
    (void)algo; (void)password; (void)pwlen; (void)salt; (void)saltlen; (void)iter; (void)out; (void)outlen;
}
bool tandem_aes256_gcm_encrypt(const uint8_t key[32], const uint8_t *iv, size_t ivlen,
                               const uint8_t *aad, size_t aadlen, const uint8_t *pt, size_t ptlen,
                               uint8_t *ct, uint8_t tag[16]) {
    (void)key; (void)iv; (void)ivlen; (void)aad; (void)aadlen; (void)pt; (void)ptlen; (void)ct; (void)tag;
    return false;
}
bool tandem_aes256_gcm_decrypt(const uint8_t key[32], const uint8_t *iv, size_t ivlen,
                               const uint8_t *aad, size_t aadlen, const uint8_t *ct, size_t ctlen,
                               const uint8_t tag[16], uint8_t *pt) {
    (void)key; (void)iv; (void)ivlen; (void)aad; (void)aadlen; (void)ct; (void)ctlen; (void)tag; (void)pt;
    return false;
}
uint32_t tandem_crc32_run(uint32_t seed, const unsigned char *data, size_t len) { (void)data; (void)len; return seed; }
uint32_t tandem_crc32c_run(uint32_t seed, const unsigned char *data, size_t len) { (void)data; (void)len; return seed; }
bool tandem_deflate_raw(const unsigned char *in, size_t len, int level, unsigned char **out, size_t *out_len) {
    (void)in; (void)len; (void)level; (void)out; (void)out_len; return false;
}
bool tandem_inflate_raw(const unsigned char *in, size_t len, unsigned char **out, size_t *out_len) {
    (void)in; (void)len; (void)out; (void)out_len; return false;
}
bool tandem_gzip_deflate_level(const unsigned char *in, size_t len, int level, unsigned char **out, size_t *out_len) {
    (void)in; (void)len; (void)level; (void)out; (void)out_len; return false;
}
bool tandem_gzip_inflate(const unsigned char *in, size_t len, unsigned char **out, size_t *out_len) {
    (void)in; (void)len; (void)out; (void)out_len; return false;
}
bool tandem_zlib_deflate(const unsigned char *in, size_t len, int level, unsigned char **out, size_t *out_len) {
    (void)in; (void)len; (void)level; (void)out; (void)out_len; return false;
}
bool tandem_zlib_inflate(const unsigned char *in, size_t len, unsigned char **out, size_t *out_len) {
    (void)in; (void)len; (void)out; (void)out_len; return false;
}
bool tandem_random_bytes(uint8_t *out, size_t len) { (void)out; (void)len; return false; }
uint64_t tandem_random_below(uint64_t min, uint64_t max) { (void)max; return min; }
bool tandem_uuid_v4(char *out) { (void)out; return false; }


// The builder class is built by builder.c, which the wasm runtime does not
// carry; nothing a v1 program does reaches it.
Value tandem_Builder_class = V_UNDEF;

Value tandem_fs_prop(const char *name) { (void)name; return wasm_unsupported("filesystem"); }
Value tandem_os_prop(const char *name) { (void)name; return wasm_unsupported("os"); }
void tandem_os_set_prop(const char *name, Value v, int line, int col) {
    (void)name; (void)v; (void)line; (void)col; (void)wasm_unsupported("os");
}
Value tandem_process_prop(const char *name) { (void)name; return wasm_unsupported("process"); }
Value tandem_process_stream_prop(Value self, const char *name) { (void)self; (void)name; return wasm_unsupported("process"); }

Value tandem_b_cstr(Value self, int argc, Value a0, Value a1, Value a2,
                    Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("cstr");
}
Value tandem_b_cstrfree(Value self, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("cstr");
}
Value tandem_b_cstrtext(Value self, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("cstr");
}

#endif
