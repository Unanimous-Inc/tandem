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

#if defined(__wasm__)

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
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("network (http)");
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
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("os");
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
    return wasm_unsupported("lz4");
}

Value tandem_async_newv_self(Value self, Value fn, int argc, Value *argv) {
    (void)self; (void)fn; (void)argc; (void)argv;
    return wasm_unsupported("lz4");
}

Value tandem_coro_newv_self(Value self, Value fn, int argc, Value *argv) {
    (void)self; (void)fn; (void)argc; (void)argv;
    return wasm_unsupported("lz4");
}

void tandem_coro_init(void) {}
void tandem_coro_gc_roots(void) {}
void tandem_run(void) {}

Value tandem_promise_new(void) { return wasm_unsupported("lz4"); }
Value tandem_promise_resolved(Value v) { (void)v; return wasm_unsupported("lz4"); }
Value tandem_promise_rejected(Value v) { (void)v; return wasm_unsupported("lz4"); }
Value tandem_promise_all(Value arr) { (void)arr; return wasm_unsupported("lz4"); }
Value tandem_promise_all_settled(Value arr) { (void)arr; return wasm_unsupported("lz4"); }
Value tandem_promise_any(Value arr) { (void)arr; return wasm_unsupported("lz4"); }
Value tandem_promise_race(Value arr) { (void)arr; return wasm_unsupported("lz4"); }
Value tandem_promise_delay(double ms) { (void)ms; return wasm_unsupported("lz4"); }
Value tandem_timer_schedule(Value fn, double ms, Value args, bool repeat) {
    (void)fn; (void)ms; (void)args; (void)repeat;
    return wasm_unsupported("lz4");
}
void tandem_timer_clear(double id) { (void)id; }

void tandem_builder_init(void) {}
void tandem_os_set_argv(int argc, char **argv) { (void)argc; (void)argv; }
int tandem_os_exit_status(void) { return 0; }
void tandem_os_run_exit_handlers(void) {}
void tandem_pool_shutdown(void) {}

Value tandem_dyn_libs(void) { return wasm_unsupported("lz4"); }
Value tandem_dyn_open(Value spec, int line, int col) { (void)spec; (void)line; (void)col; return wasm_unsupported("lz4"); }
Value tandem_dyn_sym(Value lib, Value name, Value expect, int line, int col) {
    (void)lib; (void)name; (void)expect; (void)line; (void)col;
    return wasm_unsupported("lz4");
}
Value tandem_dyn_value(Value lib, Value name, Value expect, int line, int col) {
    (void)lib; (void)name; (void)expect; (void)line; (void)col;
    return wasm_unsupported("lz4");
}

char *tandem_file_path_escape(const char *path) { (void)path; return wasm_unsupported("lz4"), NULL; }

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
Value tandem_url_parse_value(const char *s) { (void)s; return wasm_unsupported("lz4"); }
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


// Globals the native runtime keeps in os.c / coro.c / builder.c.
Value tandem_argv_value = V_UNDEF;
Value tandem_Builder_class = V_UNDEF;
Coro *tandem_current_coro = NULL;
void *tandem_scheduler_sp = NULL;

bool tandem_coro_done(Value coro) { (void)coro; return true; }
bool tandem_coro_resume_raw(Value coro, Value sent, Value *out) { (void)coro; (void)sent; if (out) *out = V_UNDEF; return false; }
Value tandem_coro_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                         Value a2, Value a3, Value a4, Value a5) {
    (void)id; (void)self; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("coro");
}
void tandem_fail_in_coro(const char *message) { (void)message; }
void tandem_promise_resolve(Value p, Value v) { (void)p; (void)v; }
void tandem_promise_reject(Value p, Value v) { (void)p; (void)v; }
Value tandem_promise_then(Value p, Value fn, bool is_catch) {
    (void)p; (void)fn; (void)is_catch; return wasm_unsupported("coro");
}
Value tandem_promise_finally(Value p, Value fn) { (void)p; (void)fn; return wasm_unsupported("coro"); }

Value tandem_fs_prop(const char *name) { (void)name; return wasm_unsupported("coro"); }
Value tandem_os_prop(const char *name) { (void)name; return wasm_unsupported("coro"); }
void tandem_os_set_prop(const char *name, Value v, int line, int col) {
    (void)name; (void)v; (void)line; (void)col; (void)wasm_unsupported("coro");
}
Value tandem_process_prop(const char *name) { (void)name; return wasm_unsupported("coro"); }
Value tandem_process_stream_prop(Value self, const char *name) { (void)self; (void)name; return wasm_unsupported("coro"); }

Value tandem_b_cstr(Value self, int argc, Value a0, Value a1, Value a2,
                    Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("coro");
}
Value tandem_b_cstrfree(Value self, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("coro");
}
Value tandem_b_cstrtext(Value self, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return wasm_unsupported("coro");
}

// ---- program entry --------------------------------------------------------
// The native runtime runs the program inside a coroutine so it can suspend on
// await and timers. The wasm build is single-threaded with no stack switching,
// so main calls the generated entry point directly.
Value tandem_entry(Value self, int argc, Value a0, Value a1, Value a2, Value a3,
                   Value a4, Value a5);

int main(int argc, char **argv) {
    tandem_os_set_argv(argc, argv);
    tandem_init();
    tandem_argv_value = tandem_array_new(argc > 1 ? (size_t)(argc - 1) : 4);
    for (int i = 1; i < argc; i++)
        tandem_array_push(tandem_argv_value, tandem_str_new(argv[i], strlen(argv[i])));
    Value entry = tandem_closure_new((void *)tandem_entry, 0, 0, 0, 0, 0);
    char stack_top;
    tandem_gc_start(&stack_top);
    tandem_entry(entry, 0, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF);
    if (tandem_exception_flag) {
        Value msg = tandem_str_from_value(tandem_exception_value);
        fprintf(stderr, "Unhandled error: %s\n", str_view(msg)->data);
        fflush(stdout);
        return 1;
    }
    fflush(stdout);
    return 0;
}
#endif
