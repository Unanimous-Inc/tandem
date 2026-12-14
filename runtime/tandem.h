// Tandem runtime: shared definitions.
//
// Values are 64-bit NaN-boxed words:
//
//   double    any bit pattern whose top 16 bits are not 0x7FF9 or 0x7FFA
//   immediate top 16 bits 0x7FF9, low 48 bits: 0 false, 1 true, 2 null,
//             3 undefined, 16 Math, 17 JSON, 18 Promise, 19 Date,
//             20 terminal, 21 base64, 22 crypto, 23 memory, 24 net, 25 http,
//             26 ws, 27 h2, 28 fs, 29 os
//   pointer   top 16 bits 0x7FFA, low 48 bits: heap address
//
// Tandem functions use one calling convention:
//
//   Value f(Value self, int argc, Value a0, Value a1, Value a2, Value a3,
//           Value a4, Value a5)
//
// `self` is the closure object for Tandem functions and the receiver for
// method calls. Functions with more than six parameters, or with a rest
// parameter, use the memory form instead:
//
//   Value f(Value self, int argc, Value* argv)
//
// Object layouts below are part of the ABI: the compiler writes into these
// structs directly (array elements, closure cells, instance fields), so
// tandem_layout_check verifies the offsets it relies on at start-up.

#ifndef TANDEM_H
#define TANDEM_H

#include <stdatomic.h>
#include <stdint.h>
#include <stddef.h>
// The layouts and flags the compiler and the runtime must agree on.
#include "layout.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

typedef uint64_t Value;

#define TAG_IMM ((uint64_t)0x7FF9ULL << 48)
#define TAG_PTR ((uint64_t)0x7FFAULL << 48)
#define MASK48  0x0000FFFFFFFFFFFFULL

#define V_FALSE (TAG_IMM | 0ULL)
#define V_TRUE  (TAG_IMM | 1ULL)
#define V_NULL  (TAG_IMM | 2ULL)
#define V_UNDEF (TAG_IMM | 3ULL)

#define HOST_MATH     (TAG_IMM | 16ULL)
#define HOST_JSON     (TAG_IMM | 17ULL)
#define HOST_PROMISE  (TAG_IMM | 18ULL)
#define HOST_DATE     (TAG_IMM | 19ULL)
#define HOST_TERMINAL (TAG_IMM | 20ULL)
#define HOST_BASE64   (TAG_IMM | 21ULL)
#define HOST_CRYPTO   (TAG_IMM | 22ULL)
#define HOST_MEMORY   (TAG_IMM | 23ULL)
#define HOST_NET      (TAG_IMM | 24ULL)
#define HOST_HTTP     (TAG_IMM | 25ULL)
#define HOST_WS       (TAG_IMM | 26ULL)
#define HOST_H2       (TAG_IMM | 27ULL)
#define HOST_FS       (TAG_IMM | 28ULL)
#define HOST_OS       (TAG_IMM | 29ULL)
#define HOST_GZIP     (TAG_IMM | 30ULL)
#define HOST_ENV      (TAG_IMM | 32ULL)
#define HOST_OBJECT   (TAG_IMM | 33ULL)
#define HOST_ARRAY    (TAG_IMM | 34ULL)

static inline bool is_imm(Value v) { return (v >> 48) == 0x7FF9; }
static inline bool is_ptr(Value v) { return (v >> 48) == 0x7FFA; }
static inline bool is_num(Value v) {
    uint64_t t = v >> 48;
    return t != 0x7FF9 && t != 0x7FFA;
}
static inline Value from_double(double d) {
    Value v;
    memcpy(&v, &d, 8);
    return v;
}
static inline double to_double(Value v) {
    double d;
    memcpy(&d, &v, 8);
    return d;
}
static inline Value ptr_value(const void *p) {
    return TAG_PTR | ((uint64_t)(uintptr_t)p & MASK48);
}
static inline void *to_ptr(Value v) {
    return (void *)(uintptr_t)(v & MASK48);
}
static inline uint64_t imm_code(Value v) { return v & MASK48; }

// ---- heap objects -------------------------------------------------------

enum {
    T_STR = 1,
    T_ARR = 2,
    T_CELL = 3,
    T_FN = 4,
    T_CORO = 5,
    T_PROMISE = 6,
    T_BOUND = 7,
    T_RESULT = 8,
    T_ITER = 9,
    T_FREE = 10,
    T_CLASS = 11,
    T_INST = 12,
    T_MBOUND = 13,
    T_OBJMAP = 14,
    T_MANUAL = 15,
    T_REGEX = 16,
    T_MAP = 17, // the storage behind a Map or Set instance
};

typedef struct {
    uint32_t tag;
    uint32_t size; // bytes, multiple of 8
} Obj;

// Map/Set storage: parallel key/value arrays searched linearly. Insertion
// order is preserved. A Set uses only the values.
typedef struct {
    Obj h;
    uint32_t len;
    uint32_t cap;
    Value *keys;
    Value *vals;
} TMap;

typedef struct {
    Obj h;         // 0
    uint32_t len;  // 8
    uint32_t cap;  // 12: buffer capacity in bytes; see STR_OWNED and STR_ASCII
    // The last (code point index, byte offset) pair looked up in this string,
    // packed as index << 32 | offset, or 0 when there is none. Indexing a
    // non-ASCII string decodes forward from here instead of from byte zero, so
    // a forward walk over a string is linear overall rather than quadratic. It
    // lives here rather than in a global so that it dies with the object and
    // can never be reused by a different string at the same address.
    //
    // Two workers indexing the same string would both write it, and a plain
    // 64-bit store from two threads is a data race even when the value stays
    // consistent; the accesses are relaxed atomics for that reason. The width
    // and the offset are the ones the compiler's literal encoding uses.
    _Atomic uint64_t seek; // 16
    // The code-point count, which is what `length` returns and what every
    // index means. Counting it walks the whole string, so it is cached here:
    // without this, the loop condition `i < s.length` re-walked a non-ASCII
    // string on every iteration and the most ordinary loop in the language was
    // quadratic in it. STR_CPLEN_UNKNOWN means "not counted (yet) or grown
    // since"; a literal carries the count its bytes were compiled with.
    uint32_t cplen; // 24
    uint32_t pad;   // 28
    char data[];    // 32, NUL terminated
} Str;

// The struct and the numbers the compiler emits literals with have to agree.
// Both sides read them from runtime/layout.h, and these fail the build rather
// than the program if the struct is edited on its own.
_Static_assert(OFF_STR_LEN == offsetof(Str, len), "Str.len moved");
_Static_assert(OFF_STR_CAP == offsetof(Str, cap), "Str.cap moved");
_Static_assert(OFF_STR_SEEK == offsetof(Str, seek), "Str.seek moved");
_Static_assert(OFF_STR_CPLEN == offsetof(Str, cplen), "Str.cplen moved");
_Static_assert(STR_HEADER_BYTES == offsetof(Str, data), "Str.data moved");
_Static_assert(OFF_STR_DATA == offsetof(Str, data), "Str.data moved");

// A regular expression object: the source text, its flags and the last
// global/sticky match offset.
typedef struct {
    Obj h;
    Value source; // string
    Value flags;  // string
    int lastIndex;
    int ngroups;
    bool global, ignore_case, multiline, dotall, sticky, unicode;
} Regex;

// The string flags, STR_OWNED and STR_ASCII, live in runtime/layout.h with the
// offsets, because the compiler writes literals' capacity words itself.
//
// STR_OWNED: a buffer tandem_str_append allocated that may still grow in place.
// It means "exactly one reference to this buffer exists, and it is the variable
// slot tandem_str_append was given". Generated code clears it
// (tandem_str_freeze) before any other use of that variable, so an owned buffer
// can never be observed changing through a second reference.
//
// STR_ASCII: every byte is ASCII, so a byte offset and a code-point index are
// the same number and an index costs one load instead of a walk from byte zero.
// Set when the bytes are written (tandem_str_new, tandem_str_append, and the
// compiler for a literal) and never guessed: a flag that is clear only means
// "not known to be ASCII". It costs the top capacity bits, which bounds a
// single string at 1 GiB -- far past anything this runtime can allocate.

typedef struct {
    Obj h;         // 0
    uint32_t len;  // 8
    uint32_t cap;  // 12
    Value *data;   // 16, separately allocated so the array can grow in place
} Arr;

typedef struct {
    Obj h;   // 0
    Value v; // 8
} Cell;

// Closure flags
#define FN_GEN     1u
#define FN_ASYNC   2u
#define FN_BUILTIN 4u
#define FN_MEM     8u // uses the argv calling convention

typedef struct {
    Obj h;             // 0
    uint32_t nparams;  // 8
    uint32_t flags;    // 12
    void *code;        // 16
    uint32_t ncells;   // 24
    uint32_t min_args; // 28
    uint32_t max_args; // 32, 0xFFFFFFFF when variadic
    uint32_t pad;      // 36
    Value cells[];     // 40
} Fn;

typedef struct {
    Obj h;         // 0
    Value recv;    // 8
    uint32_t method; // 16
    uint32_t pad;  // 20
} Bound;

// A class method used as a value: the receiver plus the method's closure.
typedef struct {
    Obj h;    // 0
    Value recv; // 8
    Value fn;  // 16
} MBound;

typedef struct {
    Obj h;      // 0
    Value value; // 8
    int32_t done; // 16
    int32_t pad;  // 20
} Result;

typedef struct {
    Obj h;       // 0
    int32_t kind; // 8
    int32_t done; // 12
    double index; // 16
    Value src;    // 24
    Value value;  // 32: the item the last step produced
} Iter;

// Method kinds in a class's method table.
enum {
    METHOD_INSTANCE = 0,
    METHOD_STATIC = 1,
    METHOD_GETTER = 2,
    METHOD_SETTER = 3,
};

typedef struct {
    const char *name;
    Value fn;
    int32_t kind;
    int32_t pad;
} MethodEntry;

typedef struct Class {
    Obj h;
    Value name;           // string
    Value parent;         // boxed class, or V_UNDEF
    uint32_t nfields;     // instance slots, inherited ones included
    uint32_t nstatics;    // own static slots
    const char **fields;  // field names, base class first
    const char **statics; // own static field names
    Value *staticValues;
    MethodEntry *methods;
    uint32_t nmethods;
    uint32_t capMethods;
    Value ctor;
    Value fieldInit;
    int32_t *ifaces;
    uint32_t nifaces;
    uint32_t capIfaces;
} Class;

typedef struct {
    Obj h;       // 0
    Value klass; // 8
    Value fields[]; // 16
} Inst;

// A plain object produced by an object literal or JSON.parse: an insertion-
// ordered string-keyed map.
typedef struct {
    Obj h;        // 0
    uint32_t len; // 8
    uint32_t cap; // 12
    char **keys;  // 16
    Value *vals;  // 24
} ObjMap;

Value tandem_objmap_new(void);
void tandem_objmap_set(Value obj, const char *key, Value v);
Value tandem_objmap_get(Value obj, const char *key, int line, int col);
bool tandem_objmap_has(Value obj, const char *key);
bool tandem_objmap_delete(Value obj, const char *key);
void tandem_objmap_spread(Value target, Value source, int line, int col);
Value tandem_delete_member(Value obj, const char *name, int line, int col);
Value tandem_delete_index(Value obj, Value index, int line, int col);

// ---- manual memory -------------------------------------------------------
//
// Automatic memory is the arena: everything the runtime and compiler-created
// values use is bump-allocated and reclaimed at exit. A manually managed
// buffer is different: `memory.alloc` takes it from the system allocator and
// `memory.free` gives it back, so a long-running loop can be kept flat. The
// header is kept after the release so that a second free or a use after free
// is reported instead of corrupting memory.
typedef struct {
    Obj h;         // 0
    uint32_t size; // 8
    uint32_t state; // 12: 1 alive, 0 freed
    uint8_t *data; // 16
} Manual;

#define MANUAL_ALIVE 1u
#define MANUAL_FREED 0u

Value tandem_manual_alloc(double size, int line, int col);
void tandem_manual_free(Value buf, int line, int col);
double tandem_manual_size(Value buf, int line, int col);
double tandem_manual_read(Value buf, double offset, int line, int col);
void tandem_manual_write(Value buf, double offset, double byte, int line, int col);
Value tandem_manual_read_string(Value buf, double offset, double len, int line, int col);
void tandem_manual_write_string(Value buf, double offset, Value text, int line, int col);
bool is_manual(Value v);

// Offsets the compiler relies on, in runtime/layout.h so that the literal
// encoding in compiler/irgen.c reads the same numbers.

static inline Str *as_str(Value v) { return (Str *)to_ptr(v); }
static inline Arr *as_arr(Value v) { return (Arr *)to_ptr(v); }
static inline Cell *as_cell(Value v) { return (Cell *)to_ptr(v); }
static inline Fn *as_fn(Value v) { return (Fn *)to_ptr(v); }
static inline Bound *as_bound(Value v) { return (Bound *)to_ptr(v); }
static inline MBound *as_mbound(Value v) { return (MBound *)to_ptr(v); }
static inline Result *as_result(Value v) { return (Result *)to_ptr(v); }
static inline Iter *as_iter(Value v) { return (Iter *)to_ptr(v); }
static inline Class *as_class(Value v) { return (Class *)to_ptr(v); }
static inline Inst *as_inst(Value v) { return (Inst *)to_ptr(v); }
static inline TMap *as_tmap(Value v) { return (TMap *)to_ptr(v); }

static inline bool is_str(Value v) {
    return is_ptr(v) && ((Obj *)to_ptr(v))->tag == T_STR;
}
static inline bool is_arr(Value v) {
    return is_ptr(v) && ((Obj *)to_ptr(v))->tag == T_ARR;
}
static inline bool is_coro(Value v) {
    return is_ptr(v) && ((Obj *)to_ptr(v))->tag == T_CORO;
}
static inline bool is_class(Value v) {
    return is_ptr(v) && ((Obj *)to_ptr(v))->tag == T_CLASS;
}
static inline bool is_inst(Value v) {
    return is_ptr(v) && ((Obj *)to_ptr(v))->tag == T_INST;
}
static inline bool is_objmap(Value v) {
    return is_ptr(v) && ((Obj *)to_ptr(v))->tag == T_OBJMAP;
}

// ---- type annotations ---------------------------------------------------
//
// The compiler emits two constant tables:
//
//   tandem_anns[]      AnnNode entries, referenced by index
//   tandem_annparams[] runs of annotation indices, referenced by offset
//
// kind 1..7   primitives
// kind 8      array;     a = element annotation index
// kind 9      union;     a = first option index, b = option count
// kind 10     function;  a = offset into tandem_annparams, b = parameter
//             count, pad = return annotation index (-1 for none)
// kind 11     class;     a = index into tandem_classrefs
// kind 12     interface; a = interface id
// kind 13     record;    a = value annotation index (-1 for anything)

enum {
    A_NUMBER = 1,
    A_STRING = 2,
    A_BOOLEAN = 3,
    A_VOID = 4,
    A_NULL = 5,
    A_UNDEFINED = 6,
    A_ANY = 7,
    A_ARRAY = 8,
    A_UNION = 9,
    A_FN = 10,
    A_CLASS = 11,
    A_INTERFACE = 12,
    A_OBJECT = 13,
};

typedef struct {
    int32_t kind;
    int32_t a;
    int32_t b;
    int32_t pad;
} AnnNode;

extern const AnnNode tandem_anns[];
extern const int32_t tandem_annparams[];
// Each entry points at an i64 global that holds a class value once the class
// has been created; null means "no class".
extern void *const tandem_classrefs[];
extern const char *const tandem_ifacenames[];

// ---- calling convention -------------------------------------------------

typedef Value (*TandemFn)(Value self, int argc, Value a0, Value a1, Value a2,
                          Value a3, Value a4, Value a5);
typedef Value (*TandemFnMem)(Value self, int argc, Value *argv);

// ---- runtime API used by generated code --------------------------------

void *tandem_alloc(size_t size);

// ---- garbage collector ---------------------------------------------------
// Roots the collector cannot discover on its own: global slots emitted by the
// compiler, runtime static state, and dynamic state (coroutines, timers)
// contributed through a callback.
void tandem_gc_add_root(void *slot);
void tandem_gc_add_root_range(void *base, size_t words);
void tandem_gc_add_root_fn(void (*fn)(void));
void tandem_gc_mark(Value v);
void tandem_gc_start(void *stack_top);
void tandem_gc_clear_caches(void);
void tandem_gc_collect(void);
double tandem_gc_live_bytes(void);
Value tandem_str_new(const char *data, size_t len);
// A string block with room for `len` bytes and nothing written yet: the caller
// fills data[], then sets len, the terminator and STR_ASCII itself.
Str *tandem_str_alloc(size_t len);
// Every byte below 0x80, eight at a time; the flag a filled string needs.
bool tandem_str_bytes_are_ascii(const char *data, size_t len);
Value tandem_str_concat(Value a, Value b);
Value tandem_str_append(Value *slot, Value add);
void tandem_str_freeze(Value v);
Value tandem_str_from_double(double d);
Value tandem_str_from_value(Value v);
bool tandem_str_eq(Value a, Value b);
int tandem_str_cmp(Value a, Value b);
Value tandem_str_char(Value s, double index);
int tandem_str_char_eq(Value a, double i, Value b, double j);
size_t tandem_str_byte_index(Str *s, double index);
double tandem_str_cp_len(Str *s);
double tandem_str_cp_index(Str *s, size_t at);
double tandem_str_cp_length(Value v);
double tandem_str_cp_at(Value v, double index);
const char *tandem_find_bytes(const char *hay, size_t hlen, const char *needle,
                              size_t nlen);
uint32_t tandem_utf8_next(const char *s, size_t len, size_t *i);
size_t tandem_utf8_encode(uint32_t cp, char *out);
size_t tandem_grapheme_next(const char *s, size_t len, size_t at);
Value tandem_typeof(Value v);
Value tandem_array_from_range(Value *argv, int from, int argc);

// gzip / DEFLATE decompression (runtime/gzip.c). The output is malloc'd and
// belongs to the caller; the gzip trailer's CRC and length are verified.
bool tandem_gzip_inflate(const unsigned char *in, size_t len,
                         unsigned char **out, size_t *out_len);

// gzip / DEFLATE compression (runtime/gzip.c). The output is malloc'd and
// belongs to the caller; false means the input could not be compressed.
bool tandem_gzip_deflate(const unsigned char *in, size_t len,
                         unsigned char **out, size_t *out_len);

Value tandem_array_new(size_t cap);
Value tandem_array_rest(Value arr, int from);
void tandem_array_push(Value arr, Value v);
void tandem_array_reserve(Value arr, size_t want);
Value tandem_array_get(Value arr, double index);
void tandem_array_set(Value arr, double index, Value v);
void tandem_array_index_panic(double index, double len, int line, int col);
double tandem_array_length(Value arr);

Value tandem_cell_new(Value v);
Value tandem_closure_new(void *code, uint32_t nparams, uint32_t flags,
                         uint32_t ncells, uint32_t min_args,
                         uint32_t max_args);

Value tandem_call(Value fn, int argc, Value *argv, int line, int col);
// Call `fn` with an explicit receiver: the closure for plain functions, the
// instance or class for methods.
Value tandem_invoke(Value self, Value fn, int argc, Value *argv, int line, int col);

bool tandem_is(Value v, int32_t ann);
void tandem_type_error(const char *what, Value v, int32_t ann, int line,
                       int col);
void tandem_panic(const char *msg, int line, int col);
void tandem_panic_value(const char *prefix, Value v, const char *suffix, int line,
                        int col);
void tandem_arity_error(const char *name, int min, int max, int got, int line,
                        int col);
bool tandem_truthy(Value v);

Value tandem_add(Value a, Value b, int line, int col);
Value tandem_sub(Value a, Value b, int line, int col);
Value tandem_mul(Value a, Value b, int line, int col);
Value tandem_div(Value a, Value b, int line, int col);
Value tandem_mod(Value a, Value b, int line, int col);
Value tandem_band(Value a, Value b);
Value tandem_bor(Value a, Value b);
Value tandem_bxor(Value a, Value b);
Value tandem_shl(Value a, Value b);
Value tandem_shr(Value a, Value b);
Value tandem_ushr(Value a, Value b);
Value tandem_bnot(Value a);
Value tandem_in(Value key, Value obj, int line, int col);
Value tandem_lt(Value a, Value b, int line, int col);
Value tandem_gt(Value a, Value b, int line, int col);
Value tandem_le(Value a, Value b, int line, int col);
Value tandem_ge(Value a, Value b, int line, int col);
double tandem_to_number(Value v, const char *what, int line, int col);

Value tandem_index_get(Value obj, Value index, int line, int col);
void tandem_index_set(Value obj, Value index, Value v, int line, int col);
Value tandem_member_get(Value obj, const char *name, int line, int col);
Value tandem_member_get_optional(Value obj, const char *name, int line, int col);
void tandem_member_set(Value obj, const char *name, Value v, int line, int col);

Value tandem_iter_begin(Value v, int line, int col);
Value tandem_iter_step(Value iter);
bool tandem_iter_done(Value iter);
Value tandem_spread(Value v, int line, int col);

Value tandem_make_result(Value value, bool done);

// classes and instances
Value tandem_class_new(const char *name, Value parent, int nfields,
                       const char **fields, int nstatics, const char **statics);
void tandem_class_add_method(Value cls, const char *name, Value fn, int kind);
void tandem_class_set_ctor(Value cls, Value fn);
void tandem_class_set_field_init(Value cls, Value fn);
void tandem_class_add_interface(Value cls, int id);
Value tandem_inst_new(Value cls);
Value tandem_new(Value cls, int argc, Value *argv, int line, int col);
void tandem_super_call(Value self, Value parent, Value cls, int argc, Value *argv,
                       int line, int col);
bool tandem_instanceof(Value v, Value cls);
Value tandem_class_static_get(Value cls, int index);
void tandem_class_static_set(Value cls, int index, Value v);
Value tandem_obj_get(Value obj, const char *name, int line, int col);
Value tandem_obj_get_optional(Value obj, const char *name, int line, int col);
bool tandem_obj_has(Value obj, const char *name);void tandem_obj_set(Value obj, const char *name, Value v, int line, int col);
Value tandem_obj_call(Value obj, const char *name, int argc, Value *argv, int line,
                      int col);
// As tandem_obj_call, and records the class and method it resolved in a
// call-site cache so the next call from the same site can skip the lookup.
// Generated code reads the cache inline and only calls this on a miss.
Value tandem_obj_call_cached(Value obj, const char *name, int argc, Value *argv,
                             int line, int col, Value *cache_cls, Value *cache_fn);
Value tandem_obj_bound(Value obj, const char *name);
Value tandem_obj_method(Value obj, const char *name);
Value tandem_method_closure(Value self, const char *name);
const char *tandem_class_name_of(Value v);
Value tandem_str_from_instance(Value v);
Value tandem_terminal_prop(const char *name, int line, int col);
void tandem_buf_add(char **out, size_t *len, size_t *cap, const char *s, size_t n);
void tandem_buf_str(char **out, size_t *len, size_t *cap, const char *s);
// Reports a stack overflow instead of a bare SIGSEGV; see runtime/guard.c.
// The generated entry point calls it once, before any tandem code runs, and
// every other thread that can fault (the worker pool's threads do) calls it as
// it starts: the alternate signal stack and the stack bounds are per thread.
void tandem_install_stack_guard(void);
void tandem_format_instance(Value v, char **out, size_t *len, size_t *cap,
                            bool quoted_strings);
void tandem_format_class(Value v, char **out, size_t *len, size_t *cap);

// coroutines
Value tandem_coro_new(Value fn, int argc, Value a0, Value a1, Value a2,
                      Value a3, Value a4, Value a5);
Value tandem_coro_newm(Value self, Value fn, int argc, Value a0, Value a1,
                       Value a2, Value a3, Value a4, Value a5);
Value tandem_coro_newv(Value fn, int argc, Value *argv);
Value tandem_coro_newv_self(Value self, Value fn, int argc, Value *argv);
Value tandem_coro_next(Value coro, Value v);
Value tandem_coro_return(Value coro, Value v);
bool tandem_coro_done(Value coro);
// Resumes a coroutine and reports the outcome without allocating a Result
// object: returns true when the coroutine has finished, and stores what it
// produced in *out. Used by `for ... of`, which steps once per iteration.
bool tandem_coro_resume_raw(Value coro, Value sent, Value *out);
Value tandem_yield(Value v);
Value tandem_yield_star(Value inner, int line, int col);

// async iteration (`for await`)
Value tandem_async_iter_begin(Value v, int line, int col);
Value tandem_async_iter_next(Value state);

// async
Value tandem_async_new(Value fn, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5);
Value tandem_async_newm(Value self, Value fn, int argc, Value a0, Value a1,
                        Value a2, Value a3, Value a4, Value a5);
Value tandem_async_newv(Value fn, int argc, Value *argv);
Value tandem_async_newv_self(Value self, Value fn, int argc, Value *argv);
Value tandem_await(Value v, int line, int col);
Value tandem_promise_new(void);
void tandem_promise_resolve(Value p, Value v);
void tandem_promise_reject(Value p, Value v);
Value tandem_promise_then(Value p, Value fn, bool is_catch);
Value tandem_promise_finally(Value p, Value fn);

// ---- native worker pool --------------------------------------------------
//
// Blocking or CPU-heavy native work runs on a small pool of pthreads while
// the coroutine event loop stays free. Tandem code never runs on a pool
// thread: a job takes plain C data and returns plain C data, and the `done`
// callback (which may touch Values) runs on the event-loop thread. See
// docs/worker-pool.md.
typedef enum {
    TANDEM_POOL_BLOCKING = 0, // DNS, fs, blocking crypto: cap 2*ncpu
    TANDEM_POOL_CPU = 1,      // encoding/rendering: cap max(1, ncpu-1)
    TANDEM_POOL_CLASSES = 2,
} TandemPoolClass;

typedef void (*TandemJobRun)(void *arg);  // worker thread: no heap, no Values
typedef void (*TandemJobDone)(void *arg); // event-loop thread: Values are safe

typedef struct {
    TandemJobRun run;
    TandemJobDone done; // optional
    void *arg;
    Value keep; // GC-rooted until done returns (often the completion promise)
} TandemPoolJob;

typedef struct {
    unsigned long submitted, completed, rejected;
    unsigned long peak_queue, peak_threads;
    int threads, queued;
} TandemPoolStats;

void tandem_pool_init(void);
void tandem_pool_shutdown(void);
bool tandem_pool_submit(TandemPoolClass cls, const TandemPoolJob *job);
void tandem_pool_submit_wait(TandemPoolClass cls, const TandemPoolJob *job);
void tandem_pool_pump(void);
bool tandem_pool_pending(void);
int tandem_pool_event_fd(void);
void tandem_pool_stats(TandemPoolClass cls, TandemPoolStats *out);
void tandem_pool_set_idle_timeout_ms(int ms); // tests; default 30000

// builtin function ids, for tandem_builtin()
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
};

// method ids shared with the compiler; each family is a contiguous range
enum {
    // string methods 1..23
    M_STR_UPPER = 1, M_STR_LOWER, M_STR_TRIM, M_STR_SLICE, M_STR_INCLUDES,
    M_STR_STARTS, M_STR_ENDS, M_STR_INDEXOF, M_STR_SPLIT, M_STR_CHARAT,
    M_STR_CHARCODE, M_STR_REPLACE, M_STR_REPEAT, M_STR_CONCAT, M_STR_AT,
    M_STR_SUBSTR, M_STR_PADSTART, M_STR_PADEND, M_STR_TRIMSTART, M_STR_TRIMEND,
    M_STR_LASTINDEXOF, M_STR_TOSTRING, M_STR_REPLACEALL,

    // array methods 24..44
    M_ARR_PUSH, M_ARR_POP, M_ARR_SHIFT, M_ARR_UNSHIFT, M_ARR_MAP, M_ARR_FILTER,
    M_ARR_REDUCE, M_ARR_FOREACH, M_ARR_JOIN, M_ARR_INCLUDES, M_ARR_INDEXOF,
    M_ARR_SLICE, M_ARR_CONCAT, M_ARR_SORT, M_ARR_REVERSE, M_ARR_FIND,
    M_ARR_SOME, M_ARR_EVERY, M_ARR_AT, M_ARR_FLAT, M_ARR_FILL,

    // host: Math 45..60
    M_MATH_FLOOR, M_MATH_CEIL, M_MATH_ROUND, M_MATH_TRUNC, M_MATH_ABS,
    M_MATH_SQRT, M_MATH_POW, M_MATH_MAX, M_MATH_MIN, M_MATH_RANDOM,
    M_MATH_SIGN, M_MATH_LOG, M_MATH_EXP, M_MATH_SIN, M_MATH_COS, M_MATH_TAN,

    // host: JSON, Date, Promise 61..66
    M_JSON_STRINGIFY, M_JSON_PARSE, M_DATE_NOW, M_PROMISE_ALL,
    M_PROMISE_RESOLVE, M_PROMISE_REJECT,

    // coroutine methods 67..69
    M_CORO_NEXT, M_CORO_SEND, M_CORO_RETURN,

    // promise instance methods 70..71
    M_PROMISE_THEN, M_PROMISE_CATCH,


    // number methods 72..75
    M_NUM_TOFIXED, M_NUM_TOSTRING, M_NUM_TOPRECISION, M_NUM_TOEXPONENTIAL,

    // boolean methods 76
    M_BOOL_TOSTRING,

    // host: base64 77..80
    M_BASE64_ENCODE, M_BASE64_DECODE, M_BASE64_ENCODE_URL, M_BASE64_DECODE_URL,

    // host: crypto 81..94
    M_CRYPTO_MD5, M_CRYPTO_SHA1, M_CRYPTO_SHA256, M_CRYPTO_SHA512, M_CRYPTO_HASH,
    M_CRYPTO_HMAC, M_CRYPTO_PBKDF2, M_CRYPTO_RANDOM_BYTES, M_CRYPTO_RANDOM_HEX,
    M_CRYPTO_RANDOM_INT, M_CRYPTO_UUID, M_CRYPTO_AES_ENCRYPT, M_CRYPTO_AES_DECRYPT,
    M_CRYPTO_EQUAL,

    // extended string methods 95..98 (Unicode-aware surface)
    M_STR_BYTELENGTH, M_STR_CODEPOINTS, M_STR_CODEPOINTAT, M_STR_GRAPHEMES,

    // host: memory 99..107
    M_MEM_ALLOC, M_MEM_FREE, M_MEM_READ, M_MEM_WRITE, M_MEM_READ_STRING,
    M_MEM_WRITE_STRING, M_MEM_SIZE, M_MEM_COLLECT, M_MEM_LIVE,

    // host: net 108..131 (room reserved for more)
    M_NET_LISTEN, M_NET_ACCEPT, M_NET_CONNECT, M_NET_SEND, M_NET_RECV,
    M_NET_CLOSE, M_NET_LOCAL_PORT, M_NET_SET_TIMEOUT, M_NET_UDP_BIND,
    M_NET_UDP_CONNECT, M_NET_UDP_SEND, M_NET_UDP_RECV, M_NET_RESOLVE,
    M_NET_SHUTDOWN, M_NET_PEER_ADDRESS, M_NET_LOCAL_ADDRESS,
    M_NET_SET_BROADCAST, M_NET_RESOLVE_MX, M_NET_RESOLVE_TXT, M_NET_RESOLVE_SRV,

    // host: http 132..147
    M_HTTP_REQUEST = 132, M_HTTP_GET, M_HTTP_POST, M_HTTP_LISTEN, M_HTTP_SERVE,
    M_HTTP_SERVE_ONCE, M_HTTP_URL_ENCODE, M_HTTP_URL_DECODE, M_HTTP_PUT,
    M_HTTP_PATCH, M_HTTP_DELETE, M_HTTP_HEAD,

    // host: ws 148..155
    M_WS_CONNECT = 148, M_WS_ACCEPT, M_WS_SEND, M_WS_SEND_BINARY, M_WS_RECV,
    M_WS_PING, M_WS_CLOSE, M_WS_IS_OPEN,

    // host: h2 156..163
    M_H2_CONNECT = 156, M_H2_REQUEST, M_H2_READ, M_H2_CLOSE,

    // host: fs 164..203 (POSIX filesystem; synchronous, fd-based variants)
    M_FS_READ_FILE = 164, M_FS_READ_FILE_BYTES, M_FS_WRITE_FILE,
    M_FS_APPEND_FILE, M_FS_EXISTS, M_FS_STAT, M_FS_LSTAT, M_FS_ACCESS,
    M_FS_MKDIR, M_FS_MKDTEMP, M_FS_READDIR, M_FS_RMDIR, M_FS_RM,
    M_FS_UNLINK, M_FS_RENAME, M_FS_COPY_FILE, M_FS_CP, M_FS_REALPATH,
    M_FS_READLINK, M_FS_SYMLINK, M_FS_LINK, M_FS_CHMOD, M_FS_CHOWN,
    M_FS_LCHOWN, M_FS_UTIMES, M_FS_LUTIMES, M_FS_TRUNCATE, M_FS_OPEN,
    M_FS_CLOSE, M_FS_READ, M_FS_READ_BYTES, M_FS_WRITE, M_FS_FSTAT,
    M_FS_FSYNC, M_FS_FDATASYNC, M_FS_FTRUNCATE, M_FS_FCHMOD, M_FS_FCHOWN,
    M_FS_FUTIMES, M_FS_LSEEK,

    // extended surface 204..211
    M_FS_STATFS = 204, M_FS_READV, M_FS_WRITEV, M_FS_GLOB, M_FS_CONSTANTS,
    M_FS_WATCH, M_FS_WATCH_READ, M_FS_WATCH_CLOSE,

    // scanning reads 281..282: a second fs block, because 164..254 is full
    M_FS_SCAN_LOAD = 281, M_FS_SCAN_RELEASE,

    // regexp methods 255..261
    M_REGEX_TEST = 255, M_REGEX_EXEC, M_REGEX_MATCH, M_REGEX_MATCH_ALL,
    M_REGEX_REPLACE, M_REGEX_SPLIT, M_REGEX_TOSTRING,

    // string helpers that accept a regexp 262..263
    M_STR_MATCH = 262, M_STR_MATCH_ALL,

    // process and POSIX extras 212..226
    M_FS_CWD = 212, M_FS_CHDIR, M_FS_UMASK, M_FS_SYNC, M_FS_SYNCFS,
    M_FS_FALLOCATE, M_FS_MKFIFO, M_FS_GETXATTR, M_FS_SETXATTR, M_FS_LISTXATTR,
    M_FS_REMOVEXATTR, M_FS_FGETXATTR, M_FS_FSETXATTR, M_FS_FLISTXATTR,
    M_FS_FREMOVEXATTR,

    // directory handles 227
    M_FS_OPENDIR = 227,

    // asynchronous (promise-returning) forms 228..254
    M_FS_ASYNC_MIN = 228,
    M_FS_READ_FILE_ASYNC = 228, M_FS_READ_FILE_BYTES_ASYNC,
    M_FS_WRITE_FILE_ASYNC, M_FS_APPEND_FILE_ASYNC, M_FS_STAT_ASYNC,
    M_FS_LSTAT_ASYNC, M_FS_READDIR_ASYNC, M_FS_MKDIR_ASYNC,
    M_FS_MKDTEMP_ASYNC, M_FS_UNLINK_ASYNC, M_FS_RENAME_ASYNC,
    M_FS_REALPATH_ASYNC, M_FS_READLINK_ASYNC, M_FS_CHMOD_ASYNC,
    M_FS_TRUNCATE_ASYNC, M_FS_OPEN_ASYNC, M_FS_CLOSE_ASYNC, M_FS_READ_ASYNC,
    M_FS_READ_BYTES_ASYNC, M_FS_WRITE_ASYNC, M_FS_FSTAT_ASYNC, M_FS_FSYNC_ASYNC,
    M_FS_FTRUNCATE_ASYNC, M_FS_STATFS_ASYNC, M_FS_RM_ASYNC, M_FS_ACCESS_ASYNC,
    M_FS_COPY_FILE_ASYNC,
    // The last id in the async block: the synchronous ids 212..227 sit below it
    // and the new fs block is above it, so routing has to test the top too.
    M_FS_ASYNC_MAX = 254,

    // promise combinators added after the first ranges were fixed 264..266
    M_PROMISE_ALL_SETTLED = 264, M_PROMISE_RACE, M_PROMISE_ANY,

    // host extras 267..279: Date formatting, Object/Array statics, env
    M_DATE_PARSE = 267, M_DATE_TO_ISO, M_DATE_UTC,
    M_OBJ_KEYS, M_OBJ_VALUES, M_OBJ_ENTRIES, M_OBJ_HASOWN, M_OBJ_ASSIGN,
    M_OBJ_FROM_ENTRIES, M_ARR_ISARRAY,
    M_ENV_GET, M_ENV_HAS, M_ENV_ALL,
    M_ARR_FROM = 280,

    // host: gzip 500..503 (compression and decompression)
    M_GZIP_COMPRESS = 500, M_GZIP_DECOMPRESS,
    M_GZIP_MAX = 519,

    // host: os 300..399. Process, system and command APIs: the C/POSIX
    // process surface and the Node `process`, `os` and `child_process` shapes.
    M_OS_MIN = 300,
    // process identity, credentials, priority, limits
    M_OS_GETPID = 300, M_OS_GETPPID, M_OS_GETPGRP, M_OS_GETPGID, M_OS_SETPGID,
    M_OS_GETSID, M_OS_SETSID, M_OS_GETUID, M_OS_GETEUID, M_OS_GETGID,
    M_OS_GETEGID, M_OS_GETGROUPS, M_OS_SETUID, M_OS_SETEUID, M_OS_SETGID,
    M_OS_SETEGID, M_OS_SETGROUPS, M_OS_GETLOGIN, M_OS_UNAME, M_OS_HOSTNAME,
    M_OS_CWD, M_OS_CHDIR, M_OS_UMASK, M_OS_NICE, M_OS_GETPRIORITY,
    M_OS_SETPRIORITY, M_OS_UPTIME, M_OS_LOADAVG, M_OS_TOTALMEM, M_OS_FREEMEM,
    M_OS_CPUS, M_OS_AVAILABLE_PARALLELISM, M_OS_CPU_USAGE, M_OS_MEMORY_USAGE,
    M_OS_RESOURCE_USAGE, M_OS_TIMES, M_OS_USER_INFO, M_OS_NETWORK_INTERFACES,
    M_OS_HRTIME, M_OS_ENDIANNESS, M_OS_TYPE, M_OS_MACHINE, M_OS_KERNEL_RELEASE,
    M_OS_KERNEL_VERSION, M_OS_SYSCONF, M_OS_GETRLIMIT, M_OS_SETRLIMIT,
    M_OS_GETRUSAGE,
    // process control and signals
    M_OS_EXIT, M_OS_ABORT, M_OS_KILL, M_OS_RAISE, M_OS_SIGNAL, M_OS_ON_SIGNAL,
    M_OS_OFF_SIGNAL, M_OS_PENDING_SIGNALS, M_OS_SIGPROCMASK, M_OS_ALARM,
    M_OS_PAUSE, M_OS_SET_EXIT_CODE,
    // environment
    M_OS_GETENV, M_OS_SETENV, M_OS_UNSETENV, M_OS_CLEARENV, M_OS_ENVIRON,
    // commands, children and descriptors
    M_OS_SYSTEM, M_OS_POPEN, M_OS_PCLOSE, M_OS_EXEC_SYNC, M_OS_EXEC_FILE_SYNC,
    M_OS_SPAWN_SYNC, M_OS_EXEC, M_OS_EXEC_FILE, M_OS_SPAWN, M_OS_SPAWN_ATTACHED,
    M_OS_FORK, M_OS_EXECV, M_OS_EXECVE, M_OS_EXECVP, M_OS_EXECVPE, M_OS_EXECL,
    M_OS_EXECLP, M_OS_WAIT, M_OS_WAITPID, M_OS_PIPE, M_OS_DUP, M_OS_DUP2,
    M_OS_CLOSE,
    // helpers
    M_OS_DECODE_STATUS, M_OS_SETHOSTNAME, M_OS_SET_TITLE, M_OS_EMIT_WARNING,
    M_OS_HRTIME_BIGINT,
    M_OS_NEXT_TICK, M_OS_ON_EXIT, M_OS_ISATTY, M_OS_TTYNAME, M_OS_GETPWNAM,
    M_OS_GETPWUID, M_OS_GETGRNAM, M_OS_GETGRGID, M_OS_CONSTRAINED_MEMORY,
    M_OS_AVAILABLE_MEMORY, M_OS_LOAD_ENV_FILE, M_OS_HOMEDIR, M_OS_TMPDIR,
    M_OS_MAX = 499,

    // Added methods carry fixed ids that no range above covers, so inserting
    // them never renumbers an id or a range bound.
    M_ARR_FLATMAP = 900, M_ARR_SPLICE, M_ARR_COPYWITHIN,
    M_PROMISE_FINALLY = 910,
    M_STR_SUBSTRING = 920,
};

#define M_STR_MIN 1
#define M_STR_MAX 23
#define M_ARR_MIN 24
#define M_ARR_MAX 44
#define M_HOST_MIN 45
#define M_HOST_MAX 66
#define M_CORO_MIN 67
#define M_CORO_MAX 69
#define M_PROMISE_MIN 70
#define M_PROMISE_MAX 71
#define M_NUM_MIN 72
#define M_NUM_MAX 75
#define M_BOOL_MIN 76
#define M_BOOL_MAX 76
#define M_HOST2_MIN 77
#define M_HOST2_MAX 94
#define M_STR2_MIN 95
#define M_STR2_MAX 98
#define M_HOST3_MIN 99
#define M_HOST3_MAX 107
#define M_NET_MIN 108
#define M_NET_MAX 131
#define M_HTTP_MIN 132
#define M_HTTP_MAX 147
#define M_WS_MIN 148
#define M_WS_MAX 155
#define M_H2_MIN 156
#define M_H2_MAX 163
#define M_FS_MIN 164
#define M_FS_MAX 254
#define M_REGEX_MIN 255
#define M_REGEX_MAX 261
#define M_STR3_MIN 262
#define M_STR3_MAX 263
#define M_PROMISE2_MIN 264
#define M_PROMISE2_MAX 266
#define M_HOST4_MIN 267
#define M_HOST4_MAX 280
#define M_GZIP_MIN 500
#define M_GZIP_MAX 519

// A range of the method table's own for additions that would otherwise
// renumber every id after them and every range bound with them.
#define M_ADDED_MIN 900
#define M_ADDED_MAX 949

static inline bool method_is_str(int id) {
    return (id >= M_STR_MIN && id <= M_STR_MAX) ||
           (id >= M_STR2_MIN && id <= M_STR2_MAX) ||
           (id >= M_STR3_MIN && id <= M_STR3_MAX) ||
           id == M_STR_SUBSTRING;
}
static inline bool method_is_arr(int id) {
    return (id >= M_ARR_MIN && id <= M_ARR_MAX) ||
           (id >= M_ARR_FLATMAP && id <= M_ARR_COPYWITHIN);
}
static inline bool method_is_host(int id) {
    return (id >= M_HOST_MIN && id <= M_HOST_MAX) ||
           (id >= M_HOST2_MIN && id <= M_HOST2_MAX) ||
           (id >= M_HOST3_MIN && id <= M_HOST3_MAX) ||
           (id >= M_PROMISE2_MIN && id <= M_PROMISE2_MAX) ||
           (id >= M_NET_MIN && id <= M_NET_MAX) ||
           (id >= M_HTTP_MIN && id <= M_HTTP_MAX) ||
           (id >= M_WS_MIN && id <= M_WS_MAX) ||
           (id >= M_H2_MIN && id <= M_H2_MAX) ||
           (id >= M_FS_MIN && id <= M_FS_MAX) ||
           (id >= M_FS_SCAN_LOAD && id <= M_FS_SCAN_RELEASE) ||
           (id >= M_OS_MIN && id <= M_OS_MAX) ||
           (id >= M_HOST4_MIN && id <= M_HOST4_MAX) ||
           (id >= M_GZIP_MIN && id <= M_GZIP_MAX);
}
static inline bool method_is_regex(int id) {
    return id >= M_REGEX_MIN && id <= M_REGEX_MAX;
}
static inline bool method_is_coro(int id) {    return id >= M_CORO_MIN && id <= M_CORO_MAX;
}
static inline bool method_is_promise(int id) {
    return (id >= M_PROMISE_MIN && id <= M_PROMISE_MAX) || id == M_PROMISE_FINALLY;
}
static inline bool method_is_num(int id) {
    return id >= M_NUM_MIN && id <= M_NUM_MAX;
}
static inline bool method_is_bool(int id) {
    return id >= M_BOOL_MIN && id <= M_BOOL_MAX;
}

Value tandem_builtin(int id);
Value tandem_bound_new(Value recv, uint32_t method);

// The command-line arguments after the program name, as a string array.
// Filled in by main before the program runs.
extern Value tandem_argv_value;

// The built-in Map and Set classes, created at start-up.
extern Value tandem_Map_class;
extern Value tandem_Set_class;
void tandem_maps_init(void);

// The built-in `Error` class (see tandem_errors_init), and the two questions
// the rest of the runtime asks about an instance of it: is this one, and what
// does it read as. `instanceof Error` is the ordinary class walk and does not
// come through here.
extern Value tandem_Error_class;
void tandem_errors_init(void);
bool tandem_is_error(Value v);
Value tandem_error_to_string(Value v);
Value tandem_error_stack(Value v);
// For `for ... of`: the array to walk for a Map (entries) or Set (values),
// or undefined for anything else.
Value tandem_map_iter_source(Value v);

// ---- networking -----------------------------------------------------------
//
// `net` and `http` are host objects (runtime/net.c). Their sockets are
// non-blocking; net_wait suspends the calling coroutine until the descriptor
// is ready, letting a server and a client coexist in one program.
enum {
    TANDEM_WAIT_READ = 1,
    TANDEM_WAIT_WRITE = 2,
};

// Suspends the current coroutine until `fd` is ready for the events (or
// returns immediately when it already is). Returns false when the timeout
// expires first; a negative timeout waits forever. With no coroutine it
// blocks in poll(2).
bool tandem_wait_fd(int fd, int events);
bool tandem_wait_fd_ms(int fd, int events, double timeout_ms);
Value tandem_net_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5);
Value tandem_http_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                         Value a3, Value a4, Value a5);
Value tandem_ws_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5);
Value tandem_h2_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5);
Value tandem_fs_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5);
Value tandem_fs_prop(const char *name);
Value tandem_os_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5);
Value tandem_os_prop(const char *name);
void tandem_os_set_prop(const char *name, Value v, int line, int col);
void tandem_os_run_exit_handlers(void);
// main() hands the process arguments to the os host object and reads back the
// exit status the program asked for (`os.setExitCode`).
void tandem_os_set_argv(int argc, char **argv);
int tandem_os_exit_status(void);
// After fork() in the child, the inherited worker pool has threads that no
// longer exist; this resets it so the runtime keeps working.
void tandem_pool_atfork_child(void);
// The scheduler polls this descriptor (when set) alongside its waiters. It
// does not keep the event loop alive on its own; `dispatch` runs on the
// event-loop thread when the descriptor is readable.
void tandem_signal_source(int fd, void (*dispatch)(void));
Value tandem_regex_new(Value pattern, Value flags, int line, int col);
Value tandem_regex_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                          Value a2, Value a3, Value a4, Value a5);
Value tandem_method_call(uint32_t method, Value recv, int argc, Value *argv,
                         int line, int col);
int tandem_method_id(Value recv, const char *name);

// method families, called with the receiver in `self`
Value tandem_str_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                        Value a2, Value a3, Value a4, Value a5);
Value tandem_arr_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                        Value a2, Value a3, Value a4, Value a5);
Value tandem_host_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                         Value a2, Value a3, Value a4, Value a5);
Value tandem_coro_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                         Value a2, Value a3, Value a4, Value a5);
Value tandem_num_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                        Value a2, Value a3, Value a4, Value a5);
Value tandem_bool_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                         Value a2, Value a3, Value a4, Value a5);

// equality
bool tandem_strict_eq(Value a, Value b);
bool tandem_loose_eq(Value a, Value b);

// promises (implemented in coro.c)
Value tandem_promise_delay(double ms);
Value tandem_promise_all(Value arr);
Value tandem_promise_all_settled(Value arr);
Value tandem_promise_race(Value arr);
Value tandem_promise_race_pair(Value a, Value b);
Value tandem_promise_any(Value arr);
Value tandem_promise_resolved(Value v);
Value tandem_promise_rejected(Value v);

// One compiled module's namespace constructor, as generated code emits it.
typedef Value (*TandemNsFn)(Value self, int argc, Value a0, Value a1, Value a2,
                            Value a3, Value a4, Value a5);
// `import(expr)` with a run-time specifier: resolve it against fromDir and
// look it up among the compiled modules. Resolves with the namespace object,
// or rejects with a message when the module is not part of the program.
Value tandem_dynamic_import(Value spec, const char *fromDir, const char **paths,
                            TandemNsFn *fns, int n);

void tandem_format_double(double d, char *buf, size_t cap);

// builtins, all with the Tandem calling convention
Value tandem_b_print(Value self, int argc, Value a0, Value a1, Value a2,
                     Value a3, Value a4, Value a5);
Value tandem_b_println(Value self, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5);
Value tandem_b_delay(Value self, int argc, Value a0, Value a1, Value a2,
                     Value a3, Value a4, Value a5);
Value tandem_b_assert(Value self, int argc, Value a0, Value a1, Value a2,
                      Value a3, Value a4, Value a5);
Value tandem_b_number(Value self, int argc, Value a0, Value a1, Value a2,
                      Value a3, Value a4, Value a5);
Value tandem_b_string(Value self, int argc, Value a0, Value a1, Value a2,
                      Value a3, Value a4, Value a5);
Value tandem_b_parseint(Value self, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5);
Value tandem_b_parsefloat(Value self, int argc, Value a0, Value a1, Value a2,
                          Value a3, Value a4, Value a5);
Value tandem_b_fromcharcode(Value self, int argc, Value a0, Value a1, Value a2,
                            Value a3, Value a4, Value a5);
Value tandem_b_fromcodepoint(Value self, int argc, Value a0, Value a1, Value a2,
                             Value a3, Value a4, Value a5);
Value tandem_b_isinteger(Value self, int argc, Value a0, Value a1, Value a2,
                         Value a3, Value a4, Value a5);
Value tandem_b_isfinite(Value self, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5);
Value tandem_b_boolean(Value self, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5);
Value tandem_bound_call(Value self, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5);

// the terminal's size, as [columns, rows]
Value tandem_terminal_size(void);

// formatting
const char *tandem_value_type_name(Value v);
void tandem_format(Value v, char **out, size_t *len, size_t *cap,
                   bool quoted_strings);

// ---- exceptions ----------------------------------------------------------
//
// Generated code defines these two globals (it is linked into every program)
// and inlines the pending check after calls; the runtime shares the state so
// that `await` and coroutine completion participate in the same mechanism.
extern int tandem_exception_flag;
extern Value tandem_exception_value;

// The statement the program is running and the module file it belongs to.
// Generated code stores the span at every statement and the file at every
// function entry, so a panic or an uncaught exception can name the statement
// that raised it.
// The assert trace: one frame per function in flight, pushed by generated
// code in programs that call assert.
void tandem_frame_push(const char *name);
void tandem_frame_pop(void);
size_t tandem_frame_trace(char *buf, size_t cap);

extern int tandem_here_line;
extern int tandem_here_col;
extern const char *tandem_here_file;
// The span captured when the pending exception was raised. Statements that run
// while it unwinds (a finally body, a defer) move the live location, so an
// uncaught exception reports this span instead.
extern int tandem_exc_line;
extern int tandem_exc_col;
extern const char *tandem_exc_file;
// The compiler's diagnostic prefix: "<file>:<line>:<col>: ", or "<file>: "
// when the statement has no span. A NULL file reads as "tandem".
void tandem_where(FILE *to, int line, int col);
// The same prefix for a pending exception: its throw site, or the statement in
// flight when nothing recorded one.
void tandem_where_exception(FILE *to);

void tandem_throw(Value v);
void tandem_rethrow(Value v);
Value tandem_exception_take(void);
void tandem_uncaught(void) __attribute__((noreturn));

// ---- coroutines ---------------------------------------------------------

typedef struct Coro Coro;
typedef struct Promise Promise;

struct Coro {
    Obj h;
    int state; // 0 not started, 1 suspended, 2 finished
    Value fn;
    Value self; // the receiver, which is the closure for plain functions
    int argc;
    Value args[6];
    Value *argv;
    void *sp;
    void *stack;
    size_t stack_size;
    Value sent;
    Value resume_value;
    int resume_error;
    Value result;
    Promise *promise;
    Promise *next_promise; // an async generator's pending next() promise
    Coro *resumer;
    Coro *next;
};

extern Coro *tandem_current_coro;
extern void *tandem_scheduler_sp;

Value tandem_entry(Value self, int argc, Value a0, Value a1, Value a2,
                   Value a3, Value a4, Value a5);
void tandem_coro_switch(void **save_sp, void *new_sp);
void *tandem_get_sp(void);
void tandem_init(void);
void tandem_run(void);
void tandem_fail_in_coro(const char *message);

#endif
