// Builtin functions, host objects and methods: their ids (which must match
// the enums in runtime/tandem.h), their arity and their result types.

#ifndef TANDEM_BUILTINS_H
#define TANDEM_BUILTINS_H

#include "ast.h"

// ---- builtin functions (tandem_builtin ids) -----------------------------

enum {
    B_PRINT = 1,
    B_PRINTLN,
    B_DELAY,
    B_ASSERT,
    B_NUMBER,
    B_STRING,
    B_BOOLEAN,
    B_PARSEINT,
    B_PARSEFLOAT,
    B_FROMCHARCODE,
    B_FROMCODEPOINT,
    B_ISINTEGER,
    B_ISFINITE,
    B_ISNAN,
    B_ISSAFEINTEGER,
    B_SETTIMEOUT,
    B_SETINTERVAL,
    B_CLEARTIMEOUT,
    B_CLEARINTERVAL,
    B_ENCODEURI,
    B_ENCODEURICOMPONENT,
    B_DECODEURI,
    B_DECODEURICOMPONENT,
    B_STRUCTUREDCLONE,
    B_STRINGRAW,
    B_REGEXP,
    B_REGEXP_ESCAPE,
    // The C string conversions. They are the explicit crossing points between
    // a Tandem string and a NUL-terminated buffer, and nothing else in the
    // language converts between the two.
    B_CSTR,
    B_CSTR_FREE,
    B_CSTR_TEXT,
    B_READBYTE,
    B_WRITEBYTE,
};

typedef struct {
    const char *name;
    int id;
    int min;
    int max; // INT_MAX when variadic
    Ty *(*ret)(void);
} BuiltinInfo;

extern const BuiltinInfo BUILTINS[];
extern const int N_BUILTINS;

// Number's constants, which the checker folds to literals: they are values, not
// calls, so no runtime id is involved. `Number.MIN_VALUE` is the smallest
// positive subnormal (5e-324), which is C's DBL_TRUE_MIN and not DBL_MIN.
bool number_constant(const char *name, double *out);

// ---- host objects --------------------------------------------------------

enum {
    HOST_MATH = 16,
    HOST_JSON = 17,
    HOST_PROMISE = 18,
    // 19 was the Date host object, retired when Date became a class.
    HOST_DATE_RESERVED = 19,
    HOST_TERMINAL = 20,
    HOST_BASE64 = 21,
    HOST_CRYPTO = 22,
    HOST_GZIP = 30,
    HOST_MEMORY = 23,
    HOST_NET = 24,
    HOST_HTTP = 25,
    HOST_WS = 26,
    HOST_H2 = 27,
    HOST_FS = 28,
    HOST_OS = 29,
    HOST_ENV = 32,
    HOST_OBJECT = 33,
    HOST_ARRAY = 34,
    HOST_PATH = 35,
    HOST_URL = 36,

    HOST_PROCESS = 39,
    HOST_STDOUT = 40,
    HOST_STDERR = 41,
    HOST_DNS = 42,
    HOST_LOG = 43,
    HOST_UNICODE = 45,
    HOST_SQLITE = 46,
    HOST_ZLIB = 47,
    HOST_STREAM = 48,
    HOST_TUI = 49,
    HOST_TAR = 50,
    HOST_ZIP = 51,
    HOST_DYN = 52,
    HOST_LZ4 = 53,
    HOST_SNAPPY = 54,
    HOST_ZSTD = 55,
    HOST_XZ = 56,
    HOST_CSV = 57,
    HOST_TOML = 58,
    HOST_CBOR = 59,
    HOST_MSGPACK = 60,
    HOST_YAML = 61,
    HOST_PROTO = 62,
    HOST_MD = 63,
    HOST_IMAGE = 64,
    HOST_CANVAS = 65,
    HOST_TOON = 66,
    HOST_CRUSH = 67,
};
// ---- methods -------------------------------------------------------------

// The few methods whose body has no meaning without an argument. Everything
// else in the method tables takes whatever its runtime body accepts -- the C
// builtins read their arguments defensively and treat a missing one as
// undefined -- so listing those here would invent an arity the runtime does
// not enforce.
typedef struct {
    int id;
    int min;
    int max;           // INT_MAX when the runtime ignores extras
    const char *sig;   // one char per argument, or NULL when untyped:
                       //   s string        n number       b boolean
                       //   a array         o object       f function
                       //   d string or an array of bytes (a write payload)
                       //   p a path or a descriptor number (fs.readdir)
} MethodArity;

// What a method requires of its arguments, or NULL when the table says
// nothing about it. Absence is not permission: it means this table has no
// entry yet, and the call is left to the run time.
const MethodArity *method_arity(int id);

// Method ids the code generator special-cases; must match runtime/hostmethods.h.
enum {
    CG_M_STR_CHARCODE = 11,
    CG_M_ARR_PUSH = 24,
    CG_M_ARR_UNSHIFT = 27,
    CG_M_ARR_FILL = 44,
    CG_M_MATH_SQRT = 50,
    CG_M_MEM_ALLOC = 99,
    CG_M_MEM_FREE = 100,
    CG_M_MEM_READ = 101,
    CG_M_MEM_WRITE = 102,
    CG_M_MEM_READ_STRING = 103,
    CG_M_MEM_WRITE_STRING = 104,
    CG_M_MEM_SIZE = 105,
    CG_M_BUF_PTR = 2088,
    CG_M_MEM_VIEW = 2089,
    CG_M_BUF_GET_PTR = 2090,
    CG_M_BUF_SET_PTR = 2091,
};

typedef enum {
    FAM_STR,
    FAM_ARR,
    FAM_HOST,
    FAM_CORO,
    FAM_PROMISE,
    FAM_NUM,
    FAM_BOOL,
} MethodFamily;

typedef struct {
    const char *name;
    int id;
    MethodFamily family;
    Ty *(*ret)(Ty *self, Ty **args, int nargs);
    bool usesCallback;
} MethodInfo;

typedef struct {
    const char *name;
    Ty *(*ty)(void);
} PropInfo;

typedef struct {
    const char *name;
    int id; // the host immediate
    const MethodInfo *methods; // NULL-terminated
    const PropInfo *props;     // NULL-terminated, may be NULL
    bool dynamic;              // unknown members are looked up at run time
} HostInfo;

const MethodInfo *method_for_type(Ty *t, const char *name);
const MethodInfo *method_by_id(int id);
const HostInfo *host_info(const char *name);
const HostInfo *host_by_id(int id);
const MethodInfo *host_method(const HostInfo *h, const char *name);
const PropInfo *host_prop(const HostInfo *h, const char *name);

#endif
