// The builtin tables: ids, arities and result types.

#include "builtins.h"

#define RET_CONST(name, value)                                                \
    static Ty *name(Ty *self, Ty **args, int nargs) {                         \
        (void)self;                                                           \
        (void)args;                                                           \
        (void)nargs;                                                          \
        return value;                                                         \
    }

RET_CONST(ret_string, T_string)
RET_CONST(ret_number, T_number)
RET_CONST(ret_boolean, T_boolean)
RET_CONST(ret_undefined, T_undefined)
RET_CONST(ret_unknown, T_unknown)
RET_CONST(ret_object, T_object)
static Ty *ret_string_array(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    return ty_array(T_string);
}

static Ty *ret_unknown_array(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    return ty_array(T_unknown);
}

static Ty *ret_number_array(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    return ty_array(T_number);
}

static Ty *ret_string_or_undefined(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    Ty *options[2] = {T_string, T_undefined};
    return ty_union(options, 2);
}

static Ty *ret_promise_unknown(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    return ty_promise(T_unknown);
}

static Ty *ret_promise_array(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    return ty_promise(ty_array(T_unknown));
}

static Ty *elem_of(Ty *self) {
    return self && self->k == TY_ARRAY ? self->elem : T_unknown;
}

static Ty *ret_elem(Ty *self, Ty **args, int nargs) {
    (void)args;
    (void)nargs;
    return ty_array(elem_of(self));
}

static Ty *ret_elem_or_undefined(Ty *self, Ty **args, int nargs) {
    (void)args;
    (void)nargs;
    Ty *options[2] = {elem_of(self), T_undefined};
    return ty_union(options, 2);
}

static Ty *ret_string_or_undefined_elem(Ty *self, Ty **args, int nargs) {
    (void)self;
    (void)args;
    (void)nargs;
    Ty *options[2] = {T_string, T_undefined};
    return ty_union(options, 2);
}

static Ty *ret_mapped(Ty *self, Ty **args, int nargs) {
    (void)self;
    Ty *cb = nargs > 0 ? args[0] : NULL;
    return ty_array(cb && cb->k == TY_FN ? cb->ret : T_unknown);
}

// ---- builtin functions ---------------------------------------------------

static Ty *b_undefined(void) { return T_undefined; }
static Ty *b_boolean(void) { return T_boolean; }
static Ty *b_number(void) { return T_number; }
static Ty *b_string(void) { return T_string; }
static Ty *b_promise(void) { return ty_promise(T_undefined); }

const BuiltinInfo BUILTINS[] = {
    {"print", B_PRINT, 0, INT_MAX, b_undefined},
    {"println", B_PRINTLN, 0, INT_MAX, b_undefined},
    {"delay", B_DELAY, 1, 1, b_promise},
    {"assert", B_ASSERT, 1, 2, b_boolean},
    {"Number", B_NUMBER, 1, 1, b_number},
    {"String", B_STRING, 1, 1, b_string},
    {"Boolean", B_BOOLEAN, 1, 1, b_boolean},
    {NULL, 0, 0, 0, NULL},
};

const int N_BUILTINS = (int)(sizeof(BUILTINS) / sizeof(BUILTINS[0])) - 1;

// ---- method ids (must match runtime/tandem.h) ----------------------------

enum {
    M_STR_UPPER = 1, M_STR_LOWER, M_STR_TRIM, M_STR_SLICE, M_STR_INCLUDES,
    M_STR_STARTS, M_STR_ENDS, M_STR_INDEXOF, M_STR_SPLIT, M_STR_CHARAT,
    M_STR_CHARCODE, M_STR_REPLACE, M_STR_REPEAT, M_STR_CONCAT, M_STR_AT,
    M_STR_SUBSTR, M_STR_PADSTART, M_STR_PADEND, M_STR_TRIMSTART, M_STR_TRIMEND,
    M_STR_LASTINDEXOF, M_STR_TOSTRING, M_STR_REPLACEALL,

    M_ARR_PUSH, M_ARR_POP, M_ARR_SHIFT, M_ARR_UNSHIFT, M_ARR_MAP, M_ARR_FILTER,
    M_ARR_REDUCE, M_ARR_FOREACH, M_ARR_JOIN, M_ARR_INCLUDES, M_ARR_INDEXOF,
    M_ARR_SLICE, M_ARR_CONCAT, M_ARR_SORT, M_ARR_REVERSE, M_ARR_FIND,
    M_ARR_SOME, M_ARR_EVERY, M_ARR_AT, M_ARR_FLAT, M_ARR_FILL,

    M_MATH_FLOOR, M_MATH_CEIL, M_MATH_ROUND, M_MATH_TRUNC, M_MATH_ABS,
    M_MATH_SQRT, M_MATH_POW, M_MATH_MAX, M_MATH_MIN, M_MATH_RANDOM,
    M_MATH_SIGN, M_MATH_LOG, M_MATH_EXP, M_MATH_SIN, M_MATH_COS, M_MATH_TAN,

    M_JSON_STRINGIFY, M_JSON_PARSE, M_DATE_NOW, M_PROMISE_ALL,
    M_PROMISE_RESOLVE, M_PROMISE_REJECT,

    M_CORO_NEXT, M_CORO_SEND, M_CORO_RETURN, M_PROMISE_THEN, M_PROMISE_CATCH,

    M_NUM_TOFIXED, M_NUM_TOSTRING, M_NUM_TOPRECISION, M_NUM_TOEXPONENTIAL,
    M_BOOL_TOSTRING,

    M_BASE64_ENCODE, M_BASE64_DECODE, M_BASE64_ENCODE_URL, M_BASE64_DECODE_URL,

    M_CRYPTO_MD5, M_CRYPTO_SHA1, M_CRYPTO_SHA256, M_CRYPTO_SHA512, M_CRYPTO_HASH,
    M_CRYPTO_HMAC, M_CRYPTO_PBKDF2, M_CRYPTO_RANDOM_BYTES, M_CRYPTO_RANDOM_HEX,
    M_CRYPTO_RANDOM_INT, M_CRYPTO_UUID, M_CRYPTO_AES_ENCRYPT, M_CRYPTO_AES_DECRYPT,
    M_CRYPTO_EQUAL,

    M_STR_BYTELENGTH, M_STR_CODEPOINTS, M_STR_CODEPOINTAT, M_STR_GRAPHEMES,

    M_MEM_ALLOC, M_MEM_FREE, M_MEM_READ, M_MEM_WRITE, M_MEM_READ_STRING,
    M_MEM_WRITE_STRING, M_MEM_SIZE, M_MEM_COLLECT, M_MEM_LIVE,

    M_NET_LISTEN, M_NET_ACCEPT, M_NET_CONNECT, M_NET_SEND, M_NET_RECV,
    M_NET_CLOSE, M_NET_LOCAL_PORT, M_NET_SET_TIMEOUT, M_NET_UDP_BIND,
    M_NET_UDP_CONNECT, M_NET_UDP_SEND, M_NET_UDP_RECV, M_NET_RESOLVE,
    M_NET_SHUTDOWN, M_NET_PEER_ADDRESS, M_NET_LOCAL_ADDRESS,
    M_NET_SET_BROADCAST, M_NET_RESOLVE_MX, M_NET_RESOLVE_TXT, M_NET_RESOLVE_SRV,

    M_HTTP_REQUEST = 132, M_HTTP_GET, M_HTTP_POST, M_HTTP_LISTEN, M_HTTP_SERVE,
    M_HTTP_SERVE_ONCE, M_HTTP_URL_ENCODE, M_HTTP_URL_DECODE, M_HTTP_PUT,
    M_HTTP_PATCH, M_HTTP_DELETE, M_HTTP_HEAD,

    M_WS_CONNECT = 148, M_WS_ACCEPT, M_WS_SEND, M_WS_SEND_BINARY, M_WS_RECV,
    M_WS_PING, M_WS_CLOSE, M_WS_IS_OPEN,

    M_H2_CONNECT = 156, M_H2_REQUEST, M_H2_READ, M_H2_CLOSE,
};

static const MethodInfo STR_METHODS[] = {
    {"toUpperCase", M_STR_UPPER, FAM_STR, ret_string, false},
    {"toLowerCase", M_STR_LOWER, FAM_STR, ret_string, false},
    {"trim", M_STR_TRIM, FAM_STR, ret_string, false},
    {"slice", M_STR_SLICE, FAM_STR, ret_string, false},
    {"includes", M_STR_INCLUDES, FAM_STR, ret_boolean, false},
    {"startsWith", M_STR_STARTS, FAM_STR, ret_boolean, false},
    {"endsWith", M_STR_ENDS, FAM_STR, ret_boolean, false},
    {"indexOf", M_STR_INDEXOF, FAM_STR, ret_number, false},
    {"split", M_STR_SPLIT, FAM_STR, ret_string_array, false},
    {"charAt", M_STR_CHARAT, FAM_STR, ret_string, false},
    {"charCodeAt", M_STR_CHARCODE, FAM_STR, ret_number, false},
    {"replace", M_STR_REPLACE, FAM_STR, ret_string, false},
    {"repeat", M_STR_REPEAT, FAM_STR, ret_string, false},
    {"concat", M_STR_CONCAT, FAM_STR, ret_string, false},
    {"at", M_STR_AT, FAM_STR, ret_string_or_undefined_elem, false},
    {"substr", M_STR_SUBSTR, FAM_STR, ret_string, false},
    {"substring", M_STR_SUBSTR, FAM_STR, ret_string, false},
    {"padStart", M_STR_PADSTART, FAM_STR, ret_string, false},
    {"padEnd", M_STR_PADEND, FAM_STR, ret_string, false},
    {"trimStart", M_STR_TRIMSTART, FAM_STR, ret_string, false},
    {"trimEnd", M_STR_TRIMEND, FAM_STR, ret_string, false},
    {"lastIndexOf", M_STR_LASTINDEXOF, FAM_STR, ret_number, false},
    {"toString", M_STR_TOSTRING, FAM_STR, ret_string, false},
    {"replaceAll", M_STR_REPLACEALL, FAM_STR, ret_string, false},
    {"byteLength", M_STR_BYTELENGTH, FAM_STR, ret_number, false},
    {"codePoints", M_STR_CODEPOINTS, FAM_STR, ret_number_array, false},
    {"codePointAt", M_STR_CODEPOINTAT, FAM_STR, ret_number, false},
    {"graphemes", M_STR_GRAPHEMES, FAM_STR, ret_string_array, false},
    {NULL, 0, FAM_STR, NULL, false},
};

static const MethodInfo ARR_METHODS[] = {
    {"push", M_ARR_PUSH, FAM_ARR, ret_number, false},
    {"pop", M_ARR_POP, FAM_ARR, ret_elem_or_undefined, false},
    {"shift", M_ARR_SHIFT, FAM_ARR, ret_elem_or_undefined, false},
    {"unshift", M_ARR_UNSHIFT, FAM_ARR, ret_number, false},
    {"map", M_ARR_MAP, FAM_ARR, ret_mapped, true},
    {"filter", M_ARR_FILTER, FAM_ARR, ret_elem, true},
    {"reduce", M_ARR_REDUCE, FAM_ARR, ret_unknown, true},
    {"forEach", M_ARR_FOREACH, FAM_ARR, ret_undefined, true},
    {"join", M_ARR_JOIN, FAM_ARR, ret_string, false},
    {"includes", M_ARR_INCLUDES, FAM_ARR, ret_boolean, false},
    {"indexOf", M_ARR_INDEXOF, FAM_ARR, ret_number, false},
    {"slice", M_ARR_SLICE, FAM_ARR, ret_elem, false},
    {"concat", M_ARR_CONCAT, FAM_ARR, ret_unknown_array, false},
    {"sort", M_ARR_SORT, FAM_ARR, ret_elem, true},
    {"reverse", M_ARR_REVERSE, FAM_ARR, ret_elem, false},
    {"find", M_ARR_FIND, FAM_ARR, ret_elem_or_undefined, true},
    {"some", M_ARR_SOME, FAM_ARR, ret_boolean, true},
    {"every", M_ARR_EVERY, FAM_ARR, ret_boolean, true},
    {"at", M_ARR_AT, FAM_ARR, ret_elem_or_undefined, false},
    {"flat", M_ARR_FLAT, FAM_ARR, ret_unknown_array, false},
    {"fill", M_ARR_FILL, FAM_ARR, ret_elem, false},
    {NULL, 0, FAM_ARR, NULL, false},
};

static const MethodInfo NUM_METHODS[] = {
    {"toFixed", M_NUM_TOFIXED, FAM_NUM, ret_string, false},
    {"toString", M_NUM_TOSTRING, FAM_NUM, ret_string, false},
    {"toPrecision", M_NUM_TOPRECISION, FAM_NUM, ret_string, false},
    {"toExponential", M_NUM_TOEXPONENTIAL, FAM_NUM, ret_string, false},
    {NULL, 0, FAM_NUM, NULL, false},
};

static const MethodInfo BOOL_METHODS[] = {
    {"toString", M_BOOL_TOSTRING, FAM_BOOL, ret_string, false},
    {NULL, 0, FAM_BOOL, NULL, false},
};

static const MethodInfo CORO_METHODS[] = {
    {"next", M_CORO_NEXT, FAM_CORO, ret_object, false},
    {"send", M_CORO_SEND, FAM_CORO, ret_object, false},
    {"return", M_CORO_RETURN, FAM_CORO, ret_object, false},
    {NULL, 0, FAM_CORO, NULL, false},
};

static const MethodInfo PROMISE_INSTANCE_METHODS[] = {
    {"then", M_PROMISE_THEN, FAM_PROMISE, ret_promise_unknown, false},
    {"catch", M_PROMISE_CATCH, FAM_PROMISE, ret_promise_unknown, false},
    {NULL, 0, FAM_PROMISE, NULL, false},
};

static const MethodInfo MATH_METHODS[] = {
    {"floor", M_MATH_FLOOR, FAM_HOST, ret_number, false},
    {"ceil", M_MATH_CEIL, FAM_HOST, ret_number, false},
    {"round", M_MATH_ROUND, FAM_HOST, ret_number, false},
    {"trunc", M_MATH_TRUNC, FAM_HOST, ret_number, false},
    {"abs", M_MATH_ABS, FAM_HOST, ret_number, false},
    {"sqrt", M_MATH_SQRT, FAM_HOST, ret_number, false},
    {"pow", M_MATH_POW, FAM_HOST, ret_number, false},
    {"max", M_MATH_MAX, FAM_HOST, ret_number, false},
    {"min", M_MATH_MIN, FAM_HOST, ret_number, false},
    {"random", M_MATH_RANDOM, FAM_HOST, ret_number, false},
    {"sign", M_MATH_SIGN, FAM_HOST, ret_number, false},
    {"log", M_MATH_LOG, FAM_HOST, ret_number, false},
    {"exp", M_MATH_EXP, FAM_HOST, ret_number, false},
    {"sin", M_MATH_SIN, FAM_HOST, ret_number, false},
    {"cos", M_MATH_COS, FAM_HOST, ret_number, false},
    {"tan", M_MATH_TAN, FAM_HOST, ret_number, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo JSON_METHODS[] = {
    {"stringify", M_JSON_STRINGIFY, FAM_HOST, ret_string_or_undefined, false},
    {"parse", M_JSON_PARSE, FAM_HOST, ret_unknown, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo DATE_METHODS[] = {
    {"now", M_DATE_NOW, FAM_HOST, ret_number, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo PROMISE_METHODS[] = {
    {"all", M_PROMISE_ALL, FAM_HOST, ret_promise_array, false},
    {"resolve", M_PROMISE_RESOLVE, FAM_HOST, ret_promise_unknown, false},
    {"reject", M_PROMISE_REJECT, FAM_HOST, ret_promise_unknown, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static Ty *prop_number_array(void) { return ty_array(T_number); }
static Ty *prop_number(void) { return T_number; }
static Ty *prop_boolean(void) { return T_boolean; }

static const PropInfo TERMINAL_PROPS[] = {
    {"size", prop_number_array},
    {"columns", prop_number},
    {"rows", prop_number},
    {"isTTY", prop_boolean},
    {NULL, NULL},
};

static const MethodInfo BASE64_METHODS[] = {
    {"encode", M_BASE64_ENCODE, FAM_HOST, ret_string, false},
    {"decode", M_BASE64_DECODE, FAM_HOST, ret_string, false},
    {"encodeUrl", M_BASE64_ENCODE_URL, FAM_HOST, ret_string, false},
    {"decodeUrl", M_BASE64_DECODE_URL, FAM_HOST, ret_string, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo CRYPTO_METHODS[] = {
    {"md5", M_CRYPTO_MD5, FAM_HOST, ret_string, false},
    {"sha1", M_CRYPTO_SHA1, FAM_HOST, ret_string, false},
    {"sha256", M_CRYPTO_SHA256, FAM_HOST, ret_string, false},
    {"sha512", M_CRYPTO_SHA512, FAM_HOST, ret_string, false},
    {"hash", M_CRYPTO_HASH, FAM_HOST, ret_string, false},
    {"hmac", M_CRYPTO_HMAC, FAM_HOST, ret_string, false},
    {"pbkdf2", M_CRYPTO_PBKDF2, FAM_HOST, ret_string, false},
    {"randomBytes", M_CRYPTO_RANDOM_BYTES, FAM_HOST, ret_number_array, false},
    {"randomHex", M_CRYPTO_RANDOM_HEX, FAM_HOST, ret_string, false},
    {"randomInt", M_CRYPTO_RANDOM_INT, FAM_HOST, ret_number, false},
    {"uuid", M_CRYPTO_UUID, FAM_HOST, ret_string, false},
    {"aesEncrypt", M_CRYPTO_AES_ENCRYPT, FAM_HOST, ret_string, false},
    {"aesDecrypt", M_CRYPTO_AES_DECRYPT, FAM_HOST, ret_string, false},
    {"equal", M_CRYPTO_EQUAL, FAM_HOST, ret_boolean, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// Manual memory: explicit allocation and release, checked at run time.
static const MethodInfo MEMORY_METHODS[] = {
    {"alloc", M_MEM_ALLOC, FAM_HOST, ret_object, false},
    {"free", M_MEM_FREE, FAM_HOST, ret_undefined, false},
    {"read", M_MEM_READ, FAM_HOST, ret_number, false},
    {"write", M_MEM_WRITE, FAM_HOST, ret_undefined, false},
    {"readString", M_MEM_READ_STRING, FAM_HOST, ret_string, false},
    {"writeString", M_MEM_WRITE_STRING, FAM_HOST, ret_undefined, false},
    {"size", M_MEM_SIZE, FAM_HOST, ret_number, false},
    {"collect", M_MEM_COLLECT, FAM_HOST, ret_undefined, false},
    {"liveBytes", M_MEM_LIVE, FAM_HOST, ret_number, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// TCP sockets: descriptors are plain numbers, so they compose with the rest
// of the language.
static const MethodInfo NET_METHODS[] = {
    {"listen", M_NET_LISTEN, FAM_HOST, ret_number, false},
    {"accept", M_NET_ACCEPT, FAM_HOST, ret_number, false},
    {"connect", M_NET_CONNECT, FAM_HOST, ret_number, false},
    {"send", M_NET_SEND, FAM_HOST, ret_number, false},
    {"recv", M_NET_RECV, FAM_HOST, ret_string, false},
    {"close", M_NET_CLOSE, FAM_HOST, ret_undefined, false},
    {"localPort", M_NET_LOCAL_PORT, FAM_HOST, ret_number, false},
    {"setTimeout", M_NET_SET_TIMEOUT, FAM_HOST, ret_undefined, false},
    {"udpBind", M_NET_UDP_BIND, FAM_HOST, ret_number, false},
    {"udpConnect", M_NET_UDP_CONNECT, FAM_HOST, ret_number, false},
    {"udpSend", M_NET_UDP_SEND, FAM_HOST, ret_number, false},
    {"udpRecv", M_NET_UDP_RECV, FAM_HOST, ret_object, false},
    {"resolve", M_NET_RESOLVE, FAM_HOST, ret_string_array, false},
    {"shutdown", M_NET_SHUTDOWN, FAM_HOST, ret_undefined, false},
    {"peerAddress", M_NET_PEER_ADDRESS, FAM_HOST, ret_object, false},
    {"localAddress", M_NET_LOCAL_ADDRESS, FAM_HOST, ret_object, false},
    {"setBroadcast", M_NET_SET_BROADCAST, FAM_HOST, ret_undefined, false},
    {"resolveMx", M_NET_RESOLVE_MX, FAM_HOST, ret_unknown_array, false},
    {"resolveTxt", M_NET_RESOLVE_TXT, FAM_HOST, ret_string_array, false},
    {"resolveSrv", M_NET_RESOLVE_SRV, FAM_HOST, ret_unknown_array, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const MethodInfo HTTP_METHODS[] = {
    {"request", M_HTTP_REQUEST, FAM_HOST, ret_object, false},
    {"get", M_HTTP_GET, FAM_HOST, ret_object, false},
    {"post", M_HTTP_POST, FAM_HOST, ret_object, false},
    {"listen", M_HTTP_LISTEN, FAM_HOST, ret_number, false},
    {"serve", M_HTTP_SERVE, FAM_HOST, ret_undefined, true},
    {"serveOnce", M_HTTP_SERVE_ONCE, FAM_HOST, ret_object, true},
    {"urlEncode", M_HTTP_URL_ENCODE, FAM_HOST, ret_string, false},
    {"urlDecode", M_HTTP_URL_DECODE, FAM_HOST, ret_string, false},
    {"put", M_HTTP_PUT, FAM_HOST, ret_object, false},
    {"patch", M_HTTP_PATCH, FAM_HOST, ret_object, false},
    {"delete", M_HTTP_DELETE, FAM_HOST, ret_object, false},
    {"head", M_HTTP_HEAD, FAM_HOST, ret_object, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// WebSocket connections are addressed by their socket descriptor, like the
// TCP ones they are built on.
static const MethodInfo WS_METHODS[] = {
    {"connect", M_WS_CONNECT, FAM_HOST, ret_number, false},
    {"accept", M_WS_ACCEPT, FAM_HOST, ret_number, false},
    {"send", M_WS_SEND, FAM_HOST, ret_number, false},
    {"sendBinary", M_WS_SEND_BINARY, FAM_HOST, ret_number, false},
    {"recv", M_WS_RECV, FAM_HOST, ret_string, false},
    {"ping", M_WS_PING, FAM_HOST, ret_undefined, false},
    {"close", M_WS_CLOSE, FAM_HOST, ret_undefined, false},
    {"isOpen", M_WS_IS_OPEN, FAM_HOST, ret_boolean, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

// Explicit HTTP/2 sessions: several streams share one connection.
static const MethodInfo H2_METHODS[] = {
    {"connect", M_H2_CONNECT, FAM_HOST, ret_number, false},
    {"request", M_H2_REQUEST, FAM_HOST, ret_number, false},
    {"read", M_H2_READ, FAM_HOST, ret_object, false},
    {"close", M_H2_CLOSE, FAM_HOST, ret_undefined, false},
    {NULL, 0, FAM_HOST, NULL, false},
};

static const HostInfo HOSTS[] = {
    {"Math", HOST_MATH, MATH_METHODS, NULL},
    {"JSON", HOST_JSON, JSON_METHODS, NULL},
    {"Date", HOST_DATE, DATE_METHODS, NULL},
    {"Promise", HOST_PROMISE, PROMISE_METHODS, NULL},
    {"terminal", HOST_TERMINAL, NULL, TERMINAL_PROPS},
    {"base64", HOST_BASE64, BASE64_METHODS, NULL},
    {"crypto", HOST_CRYPTO, CRYPTO_METHODS, NULL},
    {"memory", HOST_MEMORY, MEMORY_METHODS, NULL},
    {"net", HOST_NET, NET_METHODS, NULL},
    {"http", HOST_HTTP, HTTP_METHODS, NULL},
    {"ws", HOST_WS, WS_METHODS, NULL},
    {"h2", HOST_H2, H2_METHODS, NULL},
    {NULL, 0, NULL, NULL},
};

static const MethodInfo *const ALL_TABLES[] = {
    STR_METHODS, ARR_METHODS, NUM_METHODS, BOOL_METHODS, CORO_METHODS,
    PROMISE_INSTANCE_METHODS, MATH_METHODS, JSON_METHODS, DATE_METHODS,
    PROMISE_METHODS, BASE64_METHODS, CRYPTO_METHODS, MEMORY_METHODS,
    NET_METHODS, HTTP_METHODS, WS_METHODS, H2_METHODS, NULL,
};

static const MethodInfo *find_in(const MethodInfo *table, const char *name) {
    if (!table) return NULL;
    for (const MethodInfo *m = table; m->name; m++) {
        if (strcmp(m->name, name) == 0) return m;
    }
    return NULL;
}

const MethodInfo *method_for_type(Ty *t, const char *name) {
    switch (t->k) {
        case TY_STRING: return find_in(STR_METHODS, name);
        case TY_ARRAY: return find_in(ARR_METHODS, name);
        case TY_NUMBER: return find_in(NUM_METHODS, name);
        case TY_BOOLEAN: return find_in(BOOL_METHODS, name);
        case TY_COROUTINE: return find_in(CORO_METHODS, name);
        case TY_PROMISE: return find_in(PROMISE_INSTANCE_METHODS, name);
        default: return NULL;
    }
}

const MethodInfo *method_by_id(int id) {
    for (int i = 0; ALL_TABLES[i]; i++) {
        for (const MethodInfo *m = ALL_TABLES[i]; m->name; m++) {
            if (m->id == id) return m;
        }
    }
    return NULL;
}

const HostInfo *host_info(const char *name) {
    for (const HostInfo *h = HOSTS; h->name; h++) {
        if (strcmp(h->name, name) == 0) return h;
    }
    return NULL;
}

const HostInfo *host_by_id(int id) {
    for (const HostInfo *h = HOSTS; h->name; h++) {
        if (h->id == id) return h;
    }
    return NULL;
}

const MethodInfo *host_method(const HostInfo *h, const char *name) {
    return h ? find_in(h->methods, name) : NULL;
}

const PropInfo *host_prop(const HostInfo *h, const char *name) {
    if (!h || !h->props) return NULL;
    for (const PropInfo *p = h->props; p->name; p++) {
        if (strcmp(p->name, name) == 0) return p;
    }
    return NULL;
}
