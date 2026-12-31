// Tandem runtime: shared definitions.
//
// Values are 64-bit NaN-boxed words:
//
//   double    any bit pattern whose top 16 bits are not 0x7FF9..0x7FFD;
//             NaN is canonicalised to one quiet-NaN pattern
//   immediate top 16 bits 0x7FF9, low 48 bits: 0 false, 1 true, 2 null,
//             3 undefined, 16 Math, 17 JSON, 18 Promise, 19 Date,
//             20 terminal, 21 base64, 22 crypto, 23 memory, 24 net, 25 http,
//             26 ws, 27 h2, 28 fs, 29 os, 30 gzip, 47 zlib
//   pointer   top 16 bits 0x7FFA, low 48 bits: heap address
//   short str top 16 bits 0x7FFB (up to five bytes + length/ASCII) or 0x7FFC
//             (six bytes); see runtime/layout.h
//   integer   top 16 bits 0x7FFD, low 48 bits: two's-complement -2^47..2^47-1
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

// The tag bits, payload masks and the V_* immediates come from
// runtime/layout.h with the rest of the compiler/runtime ABI.

// The host tags: the immediate value that names a host object. One list is the
// record of which number belongs to which object, so two objects cannot take
// the same one -- the failure mode is a call arriving at the wrong dispatcher,
// which compiles and looks like a wrong answer rather than an error. The
// numbers below are asserted against these macros and walked for duplicates by
// tests/hostids.c.
//
// Taken: 16-30, 32-36, 39-43, 45-50. Free: 19 (was Date, retired when
// Date became a class), 31, 37, 38, 44, 46, 50-63. A new object takes a number from
// the free list and adds its row here in the same commit.
#define TANDEM_HOST_TAG_LIST(X) \
    X(HOST_MATH, 16) \
    X(HOST_JSON, 17) \
    X(HOST_PROMISE, 18) \
    X(HOST_TERMINAL, 20) \
    X(HOST_BASE64, 21) \
    X(HOST_CRYPTO, 22) \
    X(HOST_MEMORY, 23) \
    X(HOST_NET, 24) \
    X(HOST_HTTP, 25) \
    X(HOST_WS, 26) \
    X(HOST_H2, 27) \
    X(HOST_FS, 28) \
    X(HOST_OS, 29) \
    X(HOST_GZIP, 30) \
    X(HOST_ENV, 32) \
    X(HOST_OBJECT, 33) \
    X(HOST_ARRAY, 34) \
    X(HOST_PATH, 35) \
    X(HOST_URL, 36) \
    X(HOST_PROCESS, 39) \
    X(HOST_STDOUT, 40) \
    X(HOST_STDERR, 41) \
    X(HOST_DNS, 42) \
    X(HOST_LOG, 43) \
    X(HOST_UNICODE, 45) \
    X(HOST_SQLITE, 46) \
    X(HOST_ZLIB, 47) \
    X(HOST_STREAM, 48) \
    X(HOST_TUI, 49) \
    X(HOST_TAR, 50) \
    X(HOST_ZIP, 51) \
    X(HOST_DYN, 52) \
    X(HOST_LZ4, 53) \
    X(HOST_SNAPPY, 54) \
    X(HOST_ZSTD, 55) \
    X(HOST_XZ, 56) \
    X(HOST_CSV, 57) \
    X(HOST_TOML, 58) \
    X(HOST_CBOR, 59) \
    X(HOST_MSGPACK, 60) \
    X(HOST_YAML, 61) \
    X(HOST_PROTO, 62) \
    X(HOST_MD, 63) \
    X(HOST_IMAGE, 64) \
    X(HOST_CANVAS, 65) \
    X(HOST_TOON, 66)

#define HOST_MATH     (TAG_IMM | 16ULL)
#define HOST_JSON     (TAG_IMM | 17ULL)
#define HOST_PROMISE  (TAG_IMM | 18ULL)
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
#define HOST_PATH     (TAG_IMM | 35ULL)
#define HOST_URL      (TAG_IMM | 36ULL)

// The program's own namespace, and its two standard output streams, which
// carry a write method of their own.
#define HOST_PROCESS  (TAG_IMM | 39ULL)
#define HOST_STDOUT   (TAG_IMM | 40ULL)
#define HOST_STDERR   (TAG_IMM | 41ULL)
#define HOST_DNS      (TAG_IMM | 42ULL)
#define HOST_LOG      (TAG_IMM | 43ULL)
#define HOST_UNICODE  (TAG_IMM | 45ULL)
#define HOST_SQLITE   (TAG_IMM | 46ULL)
#define HOST_ZLIB     (TAG_IMM | 47ULL)
#define HOST_STREAM   (TAG_IMM | 48ULL)
#define HOST_TUI      (TAG_IMM | 49ULL)
#define HOST_TAR      (TAG_IMM | 50ULL)
#define HOST_ZIP      (TAG_IMM | 51ULL)
#define HOST_DYN  (TAG_IMM | 52ULL)
#define HOST_LZ4  (TAG_IMM | 53ULL)
#define HOST_SNAPPY   (TAG_IMM | 54ULL)
#define HOST_ZSTD   (TAG_IMM | 55ULL)
#define HOST_XZ   (TAG_IMM | 56ULL)
#define HOST_CSV   (TAG_IMM | 57ULL)
#define HOST_TOML   (TAG_IMM | 58ULL)
#define HOST_CBOR   (TAG_IMM | 59ULL)
#define HOST_MSGPACK   (TAG_IMM | 60ULL)
#define HOST_YAML   (TAG_IMM | 61ULL)
#define HOST_PROTO   (TAG_IMM | 62ULL)
#define HOST_MD   (TAG_IMM | 63ULL)
#define HOST_IMAGE   (TAG_IMM | 64ULL)
#define HOST_CANVAS  (TAG_IMM | 65ULL)
#define HOST_TOON    (TAG_IMM | 66ULL)
// The list and the macros must agree, or the record of who owns a number is
// wrong in the one file everyone reads.
#define TANDEM_HOST_TAG_ASSERT(name, num) \
    _Static_assert(((name) & MASK48) == (uint64_t)(num), \
                   #name " does not carry the number in TANDEM_HOST_TAG_LIST");
TANDEM_HOST_TAG_LIST(TANDEM_HOST_TAG_ASSERT)
#undef TANDEM_HOST_TAG_ASSERT

#ifdef TANDEM_HOST_TAGS_NAMES
typedef struct {
    const char *name;
    uint64_t tag;
} TandemHostTag;
static const TandemHostTag TANDEM_HOST_TAGS[] = {
#define TANDEM_HOST_TAG_ROW(name, num) {#name, (uint64_t)(name)},
    TANDEM_HOST_TAG_LIST(TANDEM_HOST_TAG_ROW)
#undef TANDEM_HOST_TAG_ROW
};
enum { TANDEM_HOST_TAGS_COUNT = (int)(sizeof TANDEM_HOST_TAGS / sizeof TANDEM_HOST_TAGS[0]) };
#endif

// One implementation of the value encoding, in runtime/layout.h, so the
// compiler and the runtime cannot answer a tag test differently.
static inline bool is_imm(Value v) { return tdm_is_imm(v); }
static inline bool is_ptr(Value v) { return tdm_is_ptr(v); }
static inline bool is_int(Value v) { return tdm_is_int(v); }
static inline bool is_sstr(Value v) { return tdm_is_sstr(v); }
static inline bool is_double(Value v) { return tdm_is_double(v); }
// A number for readers that do not care which side of the tag an int lives on.
static inline bool is_num(Value v) { return tdm_is_num(v); }
static inline int64_t to_int(Value v) { return tdm_to_int(v); }
static inline Value from_int(int64_t i) { return tdm_from_int(i); }
static inline bool int_fits(int64_t i) { return tdm_int_fits(i); }
static inline Value from_double(double d) { return tdm_from_double(d); }
__attribute__((noinline)) static double int_to_double_slow(Value v) {
    return (double)to_int(v);
}
static inline double to_double(Value v) {
    if (is_int(v)) return int_to_double_slow(v);
    double d;
    memcpy(&d, &v, 8);
    return d;
}
static inline Value ptr_value(const void *p) { return tdm_tag_ptr(p); }
static inline void *to_ptr(Value v) { return tdm_untag_ptr(v); }
static inline uint64_t imm_code(Value v) { return tdm_imm_code(v); }

// ---- heap objects -------------------------------------------------------

typedef struct {
    uint32_t tag;
    uint32_t size; // bytes, multiple of 8
} Obj;
_Static_assert(sizeof(Obj) == OBJ_HEADER_BYTES, "Obj header size moved");

// One entry of a Map's hash index: the top half of the key's hash, and the
// position in keys/vals it names, or -1 for an empty slot.
//
// The fingerprint is here so a probe that lands on the wrong key can be
// rejected without reading keys[at]: both arrays are indexed randomly and a
// Map at a million entries is far larger than the cache, so the second read
// costs a memory round trip of its own. Four bytes a slot buys that back.
typedef struct {
    uint32_t tag;
    int32_t at;
} TMapSlot;

// Map/Set storage: parallel key/value arrays in insertion order, plus a hash
// index into them so a lookup does not scan. A Set uses only the values.
typedef struct {
    Obj h;
    uint32_t len;
    uint32_t cap;
    Value *keys;
    Value *vals;
    // Open-addressed index from a key's hash to its position in keys/vals.
    // Insertion order stays in keys/vals, so iteration reads them in order;
    // the index only decides where a lookup starts.
    TMapSlot *slots;
    uint32_t slot_cap;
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

bool tandem_str_bytes_are_ascii(const char *data, size_t len);

// ---- inline short strings -------------------------------------------------
// The value encoding is documented in runtime/layout.h. These are the readers
// and the one constructor the runtime uses.
static inline uint32_t sstr_byte_len(Value v) {
    if ((v >> 48) == SSTR_TAG6) return 6;
    return (uint32_t)(((v & MASK48) >> SSTR_LEN_SHIFT) & 7);
}

// Copy a short string's bytes into `buf` (at least eight bytes) with a NUL
// after them, and return the byte count.
static inline uint32_t sstr_put_bytes(Value v, char *buf) {
    uint32_t n;
    uint64_t w;
    if ((v >> 48) == SSTR_TAG6) {
        n = 6;
        w = v & MASK48;
    } else {
        n = (uint32_t)(((v & MASK48) >> SSTR_LEN_SHIFT) & 7);
        w = v & SSTR_FIVE_MASK;
    }
    memcpy(buf, &w, 8);
    buf[n] = 0;
    return n;
}

static inline bool sstr_is_ascii(Value v) {
    if ((v >> 48) == SSTR_TAG) return (v & SSTR_ASCII_BIT) != 0;
    char buf[8];
    uint32_t n = sstr_put_bytes(v, buf);
    for (uint32_t i = 0; i < n; i++)
        if ((unsigned char)buf[i] & 0x80) return false;
    return true;
}

// Build the value for a string of at most SSTR_MAX bytes.
static inline Value sstr_value(const char *bytes, size_t len) {
    uint64_t w = 0;
    if (len <= 5) {
        if (len) memcpy(&w, bytes, len);
        bool ascii = true;
        for (size_t i = 0; i < len; i++)
            if ((unsigned char)bytes[i] & 0x80) ascii = false;
        return TAG_SSTR | (w & SSTR_FIVE_MASK) |
               ((uint64_t)len << SSTR_LEN_SHIFT) |
               (ascii ? SSTR_ASCII_BIT : 0);
    }
    memcpy(&w, bytes, 6);
    return TAG_SSTR6 | (w & MASK48);
}

// A stack-resident Str whose header and bytes have the exact offsets of a heap
// Str, so a reader that only reads can treat a short string as one without
// allocating. The bytes are at offset 32, the header is 32 bytes.
typedef struct {
    Obj h;
    uint32_t len;
    uint32_t cap;
    _Atomic uint64_t seek;
    uint32_t cplen;
    uint32_t pad0;
    char data[16];
} StrScratch;

_Static_assert(offsetof(StrScratch, data) == STR_HEADER_BYTES, "StrScratch layout");

static inline Str *str_scratch_sstr(Value v, StrScratch *t) {
    uint32_t n = sstr_put_bytes(v, t->data);
    bool ascii = sstr_is_ascii(v);
    t->h.tag = T_STR;
    t->h.size = (uint32_t)sizeof(StrScratch);
    t->len = n;
    t->cap = ascii ? STR_ASCII : 0;
    t->seek = 0;
    t->cplen = ascii ? n : STR_CPLEN_UNKNOWN;
    t->pad0 = 0;
    return (Str *)t;
}

static inline Str *str_scratch(Value v, StrScratch *t) {
    if (!is_sstr(v)) return (Str *)to_ptr(v);
    return str_scratch_sstr(v, t);
}

// For the cold runtime readers that were written against a heap Str pointer:
// a short string is presented through a rotating per-thread scratch, a heap
// string is its own pointer. Hot paths use str_scratch, sstr_put_bytes or the
// byte accessors directly.
static __thread StrScratch tandem_str_ring[32];
static __thread uint32_t tandem_str_ring_at;
static inline Str *str_view(Value v) {
    if (!is_sstr(v)) return (Str *)to_ptr(v);
    uint32_t at = tandem_str_ring_at++ & 31;
    return str_scratch_sstr(v, &tandem_str_ring[at]);
}

static inline uint32_t str_val_len(Value v) {
    return is_sstr(v) ? sstr_byte_len(v) : ((Str *)to_ptr(v))->len;
}

static inline const char *str_val_bytes(Value v, char *buf) {
    if (!is_sstr(v)) return ((Str *)to_ptr(v))->data;
    sstr_put_bytes(v, buf);
    return buf;
}

static inline bool str_val_ascii(Value v) {
    if (is_sstr(v)) return sstr_is_ascii(v);
    Str *s = (Str *)to_ptr(v);
    return (s->cap & STR_ASCII) != 0 ||
           (s->cap == 0 && tandem_str_bytes_are_ascii(s->data, s->len));
}

// The captures one pattern may name. The matcher's own limit is the same
// number: a name has to have a capture to point at.
#define REGEX_MAX_GROUPS 32

// A regular expression object: the source text, its flags, the last
// global/sticky match offset, and the capture names, as a map of name to
// capture number (undefined when the pattern names none). `has_indices` is the
// `d` flag: a match carries the span of every capture beside its text. The map is a Value
// so the collector traces it with the object; the parser's own name table is
// malloc'd and never escapes the parse.
typedef struct {
    Obj h;
    Value source; // string
    Value flags;  // string
    Value names;  // objmap name -> capture number, or undefined
    int lastIndex;
    size_t cp_cursor_byte;  // last byte offset converted to a code-point index
    double cp_cursor_index; // its code-point index
    int ngroups;
    bool global, ignore_case, multiline, dotall, sticky, unicode, has_indices;
    bool unicode_sets; // the `v` flag: code-point matching, set notation not yet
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
    uint32_t flags; // ARR_PACKED when the payload follows the header
} Arr;
_Static_assert(sizeof(Arr) == ARR_HEADER_BYTES, "Arr header size moved");

typedef struct {
    Obj h;   // 0
    Value v; // 8
} Cell;

// A C address in a Tandem value. `owned` says whether `cstr` allocated the
// bytes, which is the only case `cstrFree` releases: a buffer a library
// returned belongs to the library.
typedef struct {
    Obj h;         // 0
    char *p;       // 8
    size_t len;    // 16, the byte count of an owned cstring
    uint32_t owned; // 24
    uint32_t pad;  // 28
} Foreign;

// Closure flags
#define FN_GEN     1u
#define FN_ASYNC   2u
#define FN_BUILTIN 4u
#define FN_MEM     8u // uses the argv calling convention

typedef struct {
    Obj h;             // 0
    uint32_t nparams;  // 8
    uint32_t flags;    // 12
#if defined(__wasm__)
    // wasm32 pointers are four bytes; the compiler's generated code reads
    // this slot and the cell array at fixed 64-bit offsets (layout.h), so
    // the code slot keeps its eight bytes.
    union { void *code; uint64_t code_slot; }; // 16
#else
    void *code;        // 16
#endif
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

// What `f.bind(receiver, a, b)` answers: the function, and the arguments that
// run ahead of every later call. The receiver is not stored, because no body
// here can read one -- see the note on Function#call in runtime/core.c.
typedef struct {
    Obj h;
    Value fn;
    uint32_t nfixed;
    uint32_t pad;
    Value fixed[];
} Partial;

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
_Static_assert(sizeof(Inst) == OFF_INST_FIELDS, "Inst header size moved");

// A plain object produced by an object literal or JSON.parse: an insertion-
// ordered string-keyed map, with a hash index over the entries so a lookup does
// not scan them.
typedef struct {
    Obj h;          // 0
    uint32_t len;   // 8
    uint32_t cap;   // 12
    char **keys;    // 16
    Value *vals;    // 24
    uint64_t *tags; // 32: key_tag() of each key, so a lookup compares words
    // Open-addressed index from a key's hash to its position in keys/vals, or
    // -1 for an empty slot. Insertion order stays in keys/vals.
    int32_t *slots;  // 40
    uint32_t slot_cap; // 48
} ObjMap;

Value tandem_objmap_new(void);
void tandem_objmap_set(Value obj, const char *key, Value v);
// The same insertion for a key that is a span of bytes rather than a C string: a
// JSON key is a range of the document, and building a Str for it first was half
// the json-parse row's parse-side allocation for strings nothing then read.
void tandem_objmap_set_bytes(Value obj, const char *key, size_t len, Value v);
Value tandem_objmap_get(Value obj, const char *key, int line, int col);
bool tandem_objmap_has(Value obj, const char *key);

// The bound method `hasOwnProperty` or `propertyIsEnumerable` asks for, or
// V_UNDEF when the name is not one of them. Ask it only after a member read or
// a call has already missed: these are the reference's instance forms, which
// every object and instance answers without owning a method table.
Value tandem_own_method(Value recv, const char *name);
bool tandem_objmap_delete(Value obj, const char *key);
uint32_t tandem_objmap_order(ObjMap *o, uint32_t *order);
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
    Obj h;          // 0
    uint32_t size;  // 8
    uint32_t state; // 12: 1 alive, 0 freed
    uint8_t *data;  // 16
    // 1 when memory.alloc owns the bytes and memory.free releases them; 0 for
    // a view over memory a C function (or another buffer) owns.
    uint32_t owned; // 24
    uint32_t pad;   // 28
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

// The typed buffer surface: bounds-checked little-endian reads and writes at
// 8, 16, 32 and 64 bits, the length as a Tandem value, and the non-owning view
// over a pointer. The 64-bit width answers and takes an exact `word`.
Value tandem_buffer_length(Value buf, int line, int col);
Value tandem_buffer_get(Value buf, int width, double offset, int line, int col);
void tandem_buffer_set(Value buf, int width, double offset, Value value, int line,
                       int col);
Value tandem_manual_view(Value address, double size, int line, int col);
Value tandem_buffer_ptr(Value buf, int line, int col);
Value tandem_buffer_get_ptr(Value buf, double offset, int line, int col);
void tandem_buffer_set_ptr(Value buf, double offset, Value p, int line, int col);
Value tandem_ptr_to_word(Value p, int line, int col);
Value tandem_word_to_ptr(Value w, int line, int col);

// ---- exact 64-bit words --------------------------------------------------
//
// A word is a heap box of one uint64_t, so it travels in every container like
// any other value while staying exact: the tagged encoding of a number only
// carries 48 bits and a double only 53. Arithmetic wraps modulo 2^64, shifts
// are logical and a count of 64 or more answers zero, and `/` and `%` are
// unsigned integer operations.
typedef struct {
    Obj h;
    uint64_t bits;
} WordBox;

bool is_word_value(Value v);
Value tandem_word_from_u64(uint64_t bits);
uint64_t tandem_word_bits(Value v);
Value tandem_word_from_number(Value v, int line, int col);
double tandem_word_to_number(Value w, int bits, int is_signed, int line, int col);
Value tandem_word_to_value(Value w, int bits, int is_signed, int line, int col);
Value tandem_word_add(Value a, Value b);
Value tandem_word_sub(Value a, Value b);
Value tandem_word_mul(Value a, Value b);
Value tandem_word_div(Value a, Value b, int line, int col);
Value tandem_word_mod(Value a, Value b, int line, int col);
Value tandem_word_and(Value a, Value b);
Value tandem_word_or(Value a, Value b);
Value tandem_word_xor(Value a, Value b);
Value tandem_word_not(Value a);
Value tandem_word_shl(Value a, Value b);
Value tandem_word_shr(Value a, Value b);
int32_t tandem_word_cmp(Value a, Value b);
bool tandem_word_eq(Value a, Value b);

// ---- dynamically loaded libraries ---------------------------------------
//
// A handle is a heap object so the collector traces the strings it carries;
// the dlopen handle and the parsed manifest are plain pointers beside them.
// The handle is immortal for the life of the process: see runtime/dyn.c for why
// unloading cannot be made safe when the library may have installed a callback
// the host still holds, or returned a closure whose code lives in its image.
typedef struct {
    Obj h;         // 0
    Value path;    // string, the file that was loaded
    Value name;    // string, the library's name from its manifest
    Value version; // string, the tandem version it was built against
    Value exports; // array of strings, each "<name>\t<signature>"
    void *handle;  // dlopen handle
    int32_t abi;   // the ABI number the manifest declared
    int32_t pad;
} DynLib;

// A library failure: an Error subclass carrying a `code` from the closed set
// the loader documents. Declared beside the loader because every path in it
// reports this way.
void tandem_dyn_error(const char *code, const char *message);
Value tandem_dyn_open(Value spec, int line, int col);
Value tandem_dyn_sym(Value lib, Value name, Value expect, int line, int col);

// The interim Tandem-runtime bridge (runtime/dyn.c): see the comment there.
// True when TANDEM_RUNTIME_TDM=none asks every ported runtime surface to use
// its C twin (the differential harness sets it for its reference run).
bool tandem_tdm_c_twin(void);
void tandem_tdm_log(const char *what);
bool tandem_tdm_try(const char *module, uint32_t id, int argc, Value a0, Value a1,
                    Value a2, Value a3, Value a4, Value a5, Value *out);
int tandem_tdm_errno(void);
Value tandem_dyn_value(Value lib, Value name, Value expect, int line, int col);
Value tandem_dyn_libs(void);
// The manifest a compiled library carries, read out of the file without
// running any of its code. malloc'd and NUL-terminated, or NULL.
char *tandem_dyn_manifest_in_file(const char *path);

// Offsets the compiler relies on, in runtime/layout.h so that the literal
// encoding in compiler/irgen.c reads the same numbers.

static inline Arr *as_arr(Value v) { return (Arr *)to_ptr(v); }
static inline Cell *as_cell(Value v) { return (Cell *)to_ptr(v); }
static inline Fn *as_fn(Value v) { return (Fn *)to_ptr(v); }
static inline Bound *as_bound(Value v) { return (Bound *)to_ptr(v); }
static inline MBound *as_mbound(Value v) { return (MBound *)to_ptr(v); }
static inline Partial *as_partial(Value v) { return (Partial *)to_ptr(v); }
static inline Result *as_result(Value v) { return (Result *)to_ptr(v); }
static inline Iter *as_iter(Value v) { return (Iter *)to_ptr(v); }
static inline Class *as_class(Value v) { return (Class *)to_ptr(v); }
static inline Inst *as_inst(Value v) { return (Inst *)to_ptr(v); }
static inline TMap *as_tmap(Value v) { return (TMap *)to_ptr(v); }

static inline bool is_str(Value v) {
    if (is_sstr(v)) return true;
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
    // The integer widths and `char`. Each integer kind asks whether the value is
    // whole and inside that type's range; `char` asks whether it is one Unicode
    // scalar, which is the whole of that type's guarantee.
    A_I8 = 14,
    A_U8,
    A_I16,
    A_U16,
    A_I32,
    A_U32,
    A_I64,
    A_U64,
    A_CHAR,
    A_CSTRING,
    A_PTR,
    A_WORD,
    A_BUFFER,
};

typedef struct {
    int32_t kind;
    int32_t a;
    int32_t b;
    int32_t pad;
} AnnNode;

// An interface is two things at run time. A class that names it answers the
// annotation nominally, and an object that carries what the interface declares
// answers it structurally -- the same two ways the checker proved the value.
// The members below are emitted for the second way:
//
//   tandem_ifacemems[]  every interface's members, one run per interface
//   tandem_ifacerange[] that run for each id: { start, count }
//
// flags bit 0   optional: the member may be absent
// flags bit 1   method: the member is a function the value must carry
// ann -1        any value, for a member typed by a bare type parameter
typedef struct {
    const char *name;
    int32_t ann;
    int32_t flags;
} IfaceMemNode;

enum {
    IFACE_MEM_OPTIONAL = 1,
    IFACE_MEM_METHOD = 2,
};

typedef struct {
    int32_t start;
    int32_t count;
} IfaceMemRange;

extern const IfaceMemNode tandem_ifacemems[];
extern const IfaceMemRange tandem_ifacerange[];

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
void tandem_gc_block_is_atom(void *payload);
void tandem_gc_start(void *stack_top);
void tandem_gc_clear_caches(void);
void tandem_gc_collect(void);
void tandem_gc_set_stack_maps(const void *table, size_t bytes);
double tandem_gc_live_bytes(void);
Value tandem_mem_stats(void);
void tandem_heap_report(void);
Value tandem_str_new(const char *data, size_t len);

// ---- the extern surface (runtime/ffi.c) ---------------------------------

Value tandem_ffi_cstring_new(Value s);
void tandem_ffi_cstring_free(Value c);
Value tandem_ffi_cstring_text(Value c);
char *tandem_ffi_cstring_ptr(Value c);
Value tandem_ffi_cstring_view(void *p);
Value tandem_ffi_ptr_view(void *p);
void *tandem_ffi_ptr_value(Value v);
void tandem_ffi_bind(const char *lib, const char *sym, void **slot, int line, int col);
// A string block with room for `len` bytes and nothing written yet: the caller
// fills data[], then sets len, the terminator and STR_ASCII itself.
Str *tandem_str_alloc(size_t len);
// Every byte below 0x80, eight at a time; the flag a filled string needs.
bool tandem_str_bytes_are_ascii(const char *data, size_t len);
// A short piece of text moved without an out-of-line memcpy call.
void tandem_copy_short(char *dst, const char *src, size_t len);
// The same for a buffer with eight bytes of slack after the text it holds.
void tandem_copy_piece(char *dst, const char *src, size_t len);
Value tandem_str_concat(Value a, Value b);
Value tandem_str_concat_text_num(Value text, Value num);
Value tandem_map_has_text_num(Value recv, Value text, Value num, int line, int col);
Value tandem_map_set_text_num(Value recv, Value text, Value num, Value val, int line,
                              int col);
Value tandem_map_has_num(Value recv, Value key, int line, int col);
Value tandem_set_add_num(Value recv, Value key, int line, int col);
Value tandem_str_append(Value *slot, Value add);
Value tandem_str_materialize(Value v);
void tandem_str_freeze(Value v);
Value tandem_str_from_double(double d);
Value tandem_str_from_value(Value v);
Value tandem_join_item(Value e);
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
// How many columns one code point covers: 0 for a combining mark or a control
// character, 2 for a wide (East Asian) character, 1 otherwise.
int tandem_cp_width(uint32_t cp);
Value tandem_typeof(Value v);
Value tandem_array_from_range(Value *argv, int from, int argc);

// gzip / DEFLATE decompression (runtime/gzip.c). A gzip file may hold several
// members -- `cat a.gz b.gz` is one file, not a corruption -- and the answer is
// their concatenation. Every member's CRC and length are verified.
bool tandem_gzip_inflate(const unsigned char *in, size_t len,
                         unsigned char **out, size_t *out_len);

// gzip / DEFLATE compression (runtime/gzip.c). The output is malloc'd and
// belongs to the caller; false means the input could not be compressed.
// `level` is 0 (stored blocks) to 9 (longest hash-chain search); 6 is the
// default the two-argument form keeps, and it is the level whose bytes this
// has always written.
bool tandem_gzip_deflate(const unsigned char *in, size_t len,
                         unsigned char **out, size_t *out_len);
bool tandem_gzip_deflate_level(const unsigned char *in, size_t len, int level,
                               unsigned char **out, size_t *out_len);

// Raw DEFLATE (RFC 1951), with no header and no checksum, and the zlib
// container (RFC 1950) around the same stream. `level` is 0 (stored blocks) to
// 9 (longest hash-chain search); 6 is what the gzip container uses. Every
// function returns false on a bad level or a malformed input and leaves *out
// untouched.
bool tandem_deflate_raw(const unsigned char *in, size_t len, int level,
                        unsigned char **out, size_t *out_len);
bool tandem_inflate_raw(const unsigned char *in, size_t len,
                        unsigned char **out, size_t *out_len);
// The checksums `zlib.crc32` and `zlib.crc32c` answer, over the caller's running
// value: zero starts a fresh one, and a value a previous call answered carries it
// on, which is how a program checksums a stream it reads in pieces.
uint32_t tandem_crc32_run(uint32_t seed, const unsigned char *data, size_t len);
uint32_t tandem_crc32c_run(uint32_t seed, const unsigned char *data, size_t len);

bool tandem_zlib_deflate(const unsigned char *in, size_t len, int level,
                         unsigned char **out, size_t *out_len);
// The zlib header and Adler-32 trailer are verified, so a corrupt body fails.
bool tandem_zlib_inflate(const unsigned char *in, size_t len,
                         unsigned char **out, size_t *out_len);

// stream: chunked I/O over a file descriptor (runtime/stream.c). A handle is a
// small positive number the caller passes back to read, write, flush or close.
Value tandem_stream_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                           Value a3, Value a4, Value a5);

// tar: one archive, read or written as a whole, behind a handle (runtime/tar.c).
Value tandem_tar_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// zip: one archive, read through its central directory, behind a handle
// (runtime/zip.c).
Value tandem_zip_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// lz4: the frame format around the block format (runtime/lz4.c).
Value tandem_lz4_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// snappy: the raw block format libsnappy's C API reads and writes
// (runtime/snappy.c).
Value tandem_snappy_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// zstd: the system libzstd's frame format (runtime/zstd.c).
Value tandem_zstd_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// xz: the system liblzma's .xz stream (runtime/xz.c).
Value tandem_xz_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// crush: the .cr container v1 and its LZ engine (runtime/crush.c).
Value tandem_crush_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// jstream: the streaming JSON reader's handles (runtime/jsonstream.c).
Value tandem_jstream_method(uint32_t id, int argc, Value a0, Value a1, Value a2);
bool tandem_jsonwrite_is_handle(Value v);
Value tandem_jsonwrite_writer(Value opts);
Value tandem_jsonwrite_push(Value handle, Value ev);
Value tandem_jsonwrite_end(Value handle);
Value tandem_jsonwrite_close(Value handle);

// csv: records of fields, read into rows and written back out (runtime/csv.c).
Value tandem_csv_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// toml: a TOML document read into objects, arrays and scalars (runtime/toml.c).
Value tandem_toml_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// cbor: the value model written as one binary item (runtime/cbor.c).
Value tandem_cbor_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// msgpack: the value model written in the wire's type-byte form
// (runtime/msgpack.c).
Value tandem_msgpack_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// yaml: the block subset documents are written in (runtime/yaml.c).
Value tandem_yaml_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// proto: the protocol buffers wire format, driven by a schema object
// (runtime/proto.c).
Value tandem_proto_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// md: Markdown rendered to HTML (runtime/md.c).
Value tandem_md_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// toon: TOON documents read into objects, arrays and scalars (runtime/toon.c).
Value tandem_toon_method(uint32_t id, int argc, Value a0, Value a1, Value a2);

// image and canvas: codecs, resampling and the 2D drawing layer
// (runtime/image.c). Both take opaque handles, the same shape as stream's.
Value tandem_image_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                          Value a3, Value a4, Value a5);
Value tandem_canvas_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                           Value a3, Value a4, Value a5);
Value tandem_array_new(size_t cap);
Value tandem_array_rest(Value arr, int from);
void tandem_array_reserve(Value arr, size_t want);
void tandem_array_push(Value arr, Value v);
int tandem_array_fill_loop(Value arr, Value v, Value from, Value to,
                           int inclusive);
int tandem_array_fill_zero(Value arr, double from, double to, int inclusive);
int tandem_array_reserve_loop(Value arr, Value from, Value to, int inclusive);
double tandem_str_cp_length_at(Value v, int line, int col);
Value tandem_array_new_numbers(size_t cap);
void tandem_array_forget_numbers(Value arr);
void tandem_array_note_write(Value arr, Value v);
bool tandem_array_all_strings(Value arr);
void tandem_array_note_loop_strings(Value arr, int strings);
void tandem_array_forget_strings(Value arr);
void tandem_array_set_all_strings(Value arr, bool all);
void tandem_array_reserve(Value arr, size_t want);
void *tandem_alloc_coro(size_t size);
void *tandem_alloc_extend_tail(void *payload, size_t size, size_t want);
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
bool tandem_is_rt(Value v, int32_t ann, const AnnNode *anns, const int32_t *params);
void tandem_type_error_rt(const char *what, Value v, int32_t ann,
                          const AnnNode *anns, const int32_t *params, int line, int col);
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
Value tandem_index_get_inbounds(Value obj, Value index, int line, int col);
void tandem_index_set_inbounds(Value obj, Value index, Value v, int line, int col);
// A destructuring slot's read: the next element, or undefined when the source
// has none left. A pattern may name more slots than its source holds.
Value tandem_iter_slot(Value iter);
void tandem_index_set(Value obj, Value index, Value v, int line, int col);
Value tandem_member_get(Value obj, const char *name, int line, int col);
Value tandem_member_get_optional(Value obj, const char *name, int line, int col);
void tandem_member_set(Value obj, const char *name, Value v, int line, int col);

bool tandem_is_iterable(Value v);
bool tandem_iter_is_value(Value v);
// A class is walkable when it defines `iterate`. Declaring is a lookup and does
// not call it: `tandem_is_iterable` is asked more than once per loop.
bool tandem_obj_declares_iterate(Value v);
Value tandem_obj_iterate(Value v, int line, int col);
// An iterator over an array: kind 0 values, 3 keys, 4 entries.
Value tandem_iter_over_array(Value arr, int32_t kind);
// The `{ value, done }` shape a program's `next()` call answers.
Value tandem_iter_result_next(Value iter);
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
Value tandem_inst_tostring_method(Value v);
Value tandem_terminal_prop(const char *name, int line, int col);
void tandem_buf_add(char **out, size_t *len, size_t *cap, const char *s, size_t n);
void tandem_buf_str(char **out, size_t *len, size_t *cap, const char *s);
// Reports a stack overflow instead of a bare SIGSEGV; see runtime/guard.c.
// The generated entry point calls it once, before any tandem code runs, and
// every other thread that can fault (the worker pool's threads do) calls it as
// it starts: the alternate signal stack and the stack bounds are per thread.
void tandem_install_stack_guard(void);
// The SIGSEGV and SIGBUS actions stay the guard's for the program's whole life,
// because it is what knows whether a fault is a stack overflow. os.onSignal
// registers its Tandem handler here instead of replacing them: the guard reports
// an overflow, forwards a signal a process sent to this handler, and lets a
// genuine fault end the process. NULL clears it.
void tandem_guard_set_user_handler(void (*fn)(int sig));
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
    // The ids below must match compiler/builtins.h's enum exactly: a builtin's
    // closure is looked up by this number.
    B_REGEXP = 26,
    B_REGEXP_ESCAPE = 27,
    B_CSTR = 28,
    B_CSTR_FREE = 29,
    B_CSTR_TEXT = 30,
    B_READBYTE = 31,
    B_WRITEBYTE = 32,
};

// The ids themselves live in one file both sides include.
#include "hostmethods.h"

// A method id is the one thing both sides must agree on exactly, and the day
// they stop agreeing the failure is a wrong return type or an "unknown host
// method" panic rather than a compile error. These pin the ends of every range
// the dispatcher routes on.
_Static_assert(M_STR_UPPER == 1, "M_STR_UPPER moved");
_Static_assert(M_FS_READ_FILE == 164, "M_FS_READ_FILE moved");
_Static_assert(M_REGEX_TEST == 255, "M_REGEX_TEST moved");
_Static_assert(M_OS_MIN == 300, "M_OS_MIN moved");
_Static_assert(M_OS_MAX == 499, "M_OS_MAX moved");
_Static_assert(M_GZIP_COMPRESS == 500, "M_GZIP_COMPRESS moved");
_Static_assert(M_GZIP_MAX == 519, "M_GZIP_MAX moved");
_Static_assert(M_ZLIB_DEFLATE == 1150, "M_ZLIB_DEFLATE moved");
_Static_assert(M_STREAM_READER == 1160, "M_STREAM_READER moved");

// A range of the method table's own for additions that would otherwise
// renumber every id after them and every range bound with them.
#define M_ADDED_MIN 900
#define M_ADDED_MAX 949

static inline bool method_is_str(int id) {
    return (id >= M_STR_MIN && id <= M_STR_MAX) ||
           (id >= M_STR2_MIN && id <= M_STR2_MAX) ||
           (id >= M_STR3_MIN && id <= M_STR3_MAX) ||
           // Ids assigned after the ranges were fixed, so they are named one by
           // one. A receiver whose type the compiler knows calls the family
           // function directly and never consults this, but a run-time-typed
           // receiver binds the method by id and comes back through
           // tandem_method_call, which routes on this list: a method missing
           // here registers, compiles, and then fails as "unknown method" when
           // it is called. toLocaleString at 915 was added that way.
           id == M_STR_SUBSTRING || id == M_STR_TOLOCALESTRING ||
           id == M_STR_SEARCH || id == M_STR_VALUEOF ||
           id == M_STR_TRIMLEFT || id == M_STR_TRIMRIGHT ||
           id == M_STR_NORMALIZE || id == M_STR_ISWELLFORMED ||
           id == M_STR_TOWELLFORMED ||
           (id >= M_STR_HTML_MIN && id <= M_STR_HTML_MAX);
}
static inline bool method_is_arr(int id) {
    return (id >= M_ARR_MIN && id <= M_ARR_MAX) ||
           (id >= M_ARR_FLATMAP && id <= M_ARR_REDUCERIGHT) ||
           // The run that landed lastIndexOf, toString, toReversed, toSorted,
           // toSpliced, with and toLocaleString sits at 907..914, split in two
           // because 910 is Promise#finally: a single range would route a
           // promise's own method into the array dispatcher, where it would
           // read an array that is not there.
           (id >= M_ARR_LASTINDEXOF && id <= M_ARR_TOREVERSED) ||
           (id >= M_ARR_TOSORTED && id <= M_ARR_TOLOCALESTRING);
}
static inline bool method_is_host(int id) {
    return (id >= M_HOST_MIN && id <= M_HOST_MAX) ||
           (id >= M_HOST2_MIN && id <= M_HOST2_MAX) ||
           (id >= M_HOST3_MIN && id <= M_HOST3_MAX) ||
           (id >= M_PROMISE2_MIN && id <= M_PROMISE2_MAX) ||
           id == M_PROMISE_TRY || id == M_PROMISE_WITH_RESOLVERS ||
           id == M_ARR_FROM_ASYNC ||
           (id >= M_NET_MIN && id <= M_NET_MAX) ||
           (id >= M_NET2_MIN && id <= M_NET2_MAX) ||
           (id >= M_HTTP_MIN && id <= M_HTTP_MAX) ||
           (id >= M_HTTP2_MIN && id <= M_HTTP2_MAX) ||
           (id >= M_WS_MIN && id <= M_WS_MAX) ||
           (id >= M_WS2_MIN && id <= M_WS2_MAX) ||
           (id >= M_RAW_MIN && id <= M_RAW_MAX) ||
           (id >= M_H2_MIN && id <= M_H2_MAX) ||
           (id >= M_FS_MIN && id <= M_FS_MAX) ||
           (id >= M_FS2_MIN && id <= M_FS2_MAX) ||
           (id >= M_FS_SCAN_LOAD && id <= M_FS_SCAN_RELEASE) ||
           (id >= M_OS_MIN && id <= M_OS_MAX) ||
           (id >= M_HOST4_MIN && id <= M_HOST4_MAX) ||
           (id >= M_GZIP_MIN && id <= M_GZIP_MAX) ||
           (id >= M_ZLIB_MIN && id <= M_ZLIB_MAX) ||
           (id >= M_STREAM_MIN && id <= M_STREAM_MAX) ||
           (id >= M_IMAGE_MIN && id <= M_IMAGE_MAX) ||
           (id >= M_CANVAS_MIN && id <= M_CANVAS_MAX) ||

           (id >= M_PROCESS_MIN && id <= M_PROCESS_MAX) ||
           (id >= M_DNS_MIN && id <= M_DNS_MAX) ||
           (id >= M_LOG_MIN && id <= M_LOG_MAX) ||
           (id >= M_UNICODE_MIN && id <= M_UNICODE_MAX) ||
           (id >= M_SQLITE_MIN && id <= M_SQLITE_MAX) ||
           (id >= M_TUI_MIN && id <= M_TUI_MAX) ||
           (id >= M_FS_JOB_MIN && id <= M_FS_JOB_MAX) ||
           (id >= M_CRYPTO2_MIN && id <= M_CRYPTO2_MAX) ||
           (id >= M_ZLIB2_MIN && id <= M_ZLIB2_MAX) ||
           (id >= M_TAR_MIN && id <= M_TAR_MAX) ||
           (id >= M_ZIP_MIN && id <= M_ZIP_MAX) ||
           (id >= M_LZ4_MIN && id <= M_LZ4_MAX) ||
           (id >= M_SNAPPY_MIN && id <= M_SNAPPY_MAX) ||
           (id >= M_ZSTD_MIN && id <= M_ZSTD_MAX) ||
           (id >= M_XZ_MIN && id <= M_XZ_MAX) ||
           (id >= M_CSV_MIN && id <= M_CSV_MAX) ||
           (id >= M_TOML_MIN && id <= M_TOML_MAX) ||
           (id >= M_CBOR_MIN && id <= M_CBOR_MAX) ||
           (id >= M_MSGPACK_MIN && id <= M_MSGPACK_MAX) ||
           (id >= M_YAML_MIN && id <= M_YAML_MAX) ||
           (id >= M_PROTO_MIN && id <= M_PROTO_MAX) ||
           (id >= M_MD_MIN && id <= M_MD_MAX) ||
           (id >= M_TOON_MIN && id <= M_TOON_MAX) ||
           (id >= M_CRUSH_MIN && id <= M_CRUSH_MAX) ||
           (id >= M_JSTREAM_MIN && id <= M_JSTREAM_MAX) ||
           (id >= M_FS_TEMP_MIN && id <= M_FS_TEMP_MAX) ||
           (id >= M_OBJ2_MIN && id <= M_OBJ2_MAX) ||
           // The Object statics numbered one by one after the ranges were
           // fixed. Named here because a blanket range over 285..299 would
           // route a string method (search, 288) into the host router.
           id == M_OBJ_GETOWNNAMES || id == M_OBJ_IS ||
           id == M_OBJ_GROUPBY || id == M_OBJ_GETOWNDESCRIPTOR ||
           // Array.of and Array.fromAsync share the block for the same reason,
           // and are named for the same reason: 287 is not in a range at all,
           // and 299 is the last id before the fs.promises block at 2000.
           // Array.from itself is 280, the top of the host4 range above.
           id == M_ARR_OF || id == M_ARR_FROM_ASYNC ||
           (id >= M_URL2_MIN && id <= M_URL2_MAX) ||
           (id >= M_HTTP3_MIN && id <= M_HTTP3_MAX) ||
           id == M_FS_SCAN_FILES_ASYNC ||
           id == M_FS_RMDIR_ASYNC ||
           (id >= M_MATH_ASIN && id <= M_MATH_EXT_LAST) ||
           (id >= M_PATH_JOIN && id <= M_PATH_DELIMITER) ||
           id == M_MEM_STATS ||
           (id >= M_URL_PARSE && id <= M_URL_SEARCH_PARAMS) ||
           (id >= M_DYN_MIN && id <= M_DYN_MAX);
}
static inline bool method_is_regex(int id) {
    return id >= M_REGEX_MIN && id <= M_REGEX_MAX;
}
static inline bool method_is_coro(int id) {    return id >= M_CORO_MIN && id <= M_CORO_MAX;
}
static inline bool method_is_promise(int id) {
    return (id >= M_PROMISE_MIN && id <= M_PROMISE_MAX) || id == M_PROMISE_FINALLY;
}
// valueOf on the two primitives sits outside both ranges because it was numbered
// after they were fixed (293 and 294), and a receiver whose type the checker
// cannot name binds it by id and comes back through tandem_method_call, which
// routes on these two lists: without the two names here it would register,
// compile, and then fail as "unknown method".
static inline bool method_is_num(int id) {
    return (id >= M_NUM_MIN && id <= M_NUM_MAX) || id == M_NUM_VALUEOF;
}
static inline bool method_is_bool(int id) {
    return (id >= M_BOOL_MIN && id <= M_BOOL_MAX) || id == M_BOOL_VALUEOF;
}
// The members every callable carries. Their ids sit outside every family range
// because the receiver family is a tag, not a type: `f.call` resolves by the
// tag of the value, so these three are named one by one here as well as in
// runtime/core.c's t_method_id.
static inline bool method_is_fn(int id) {
    return id == M_FN_CALL || id == M_FN_APPLY || id == M_FN_BIND;
}

Value tandem_builtin(int id);

// The unicode namespace, in runtime/unicode.c: normalization, case mapping and
// display width. Called from the host-method switch with the host id.
Value tandem_unicode_method(uint32_t id, int argc, Value a0, Value a1);
// String#normalize, shared with the unicode namespace: NFC when no form is
// given, and a RangeError with the reference's text for anything else.
Value tandem_str_normalize(Value text, Value form);

// The sqlite namespace, in runtime/sqlite.c. `available` is false in a build
// where libsqlite3 was not found, and every other call answers an Error.
Value tandem_sqlite_method(uint32_t id, int argc, Value a0, Value a1, Value a2);
bool tandem_sqlite_available(void);

Value tandem_bound_new(Value recv, uint32_t method);

// The command-line arguments after the program name, as a string array.
// Filled in by main before the program runs.
extern Value tandem_argv_value;

// The built-in Map and Set classes, created at start-up.
extern Value tandem_Map_class;
extern Value tandem_Params_class;
extern Value tandem_Set_class;
void tandem_maps_init(void);
Value tandem_params_new(const char *text);

// The built-in `Error` class (see tandem_errors_init), and the two questions
// the rest of the runtime asks about an instance of it: is this one, and what
// does it read as. `instanceof Error` is the ordinary class walk and does not
// come through here.
extern Value tandem_Error_class;
extern Value tandem_TypeError_class;
extern Value tandem_RangeError_class;
extern Value tandem_SyntaxError_class;
extern Value tandem_ReferenceError_class;
extern Value tandem_EvalError_class;
extern Value tandem_URIError_class;
extern Value tandem_AggregateError_class;
void tandem_errors_init(void);

// The built-in `Date` class: one slot of milliseconds since the epoch, a
// constructor that takes no argument, milliseconds, an ISO string or calendar
// components, and the getters. Built at start-up with the host objects.
extern Value tandem_Date_class;
extern Value tandem_Builder_class;
void tandem_date_init(void);
void tandem_builder_init(void);
Value tandem_builder_new(void);
void tandem_builder_append_value(Value bv, Value piece);
void tandem_builder_append_cp(Value bv, uint32_t cp);
void tandem_builder_clear(Value bv);
double tandem_builder_len(Value bv);
Value tandem_builder_to_string(Value bv);
Value tandem_builder_take(Value bv);
size_t tandem_builder_lit_fill(Value bv, Value from_v, Value to_v, int inclusive, uint64_t bits, int lit_bytes, int ascii);
bool tandem_is_error(Value v);
Value tandem_error_new(const char *message);
Value tandem_error_to_string(Value v);
Value tandem_error_stack(Value v);
// For `for ... of`: the array to walk for a Map (entries) or Set (values),
// or undefined for anything else.
Value tandem_map_iter_source(Value v);

// Direct Map and Set entry points for the own backend lowering. They answer
// the same operations the class methods do, without going through the method
// dispatch machinery, and keep the same insertion order and equality rules.
Value tandem_map_new(Value iterable);
Value tandem_map_get(Value map, Value key);
Value tandem_map_set(Value map, Value key, Value value);
Value tandem_map_has(Value map, Value key);
Value tandem_map_delete(Value map, Value key);
Value tandem_map_size(Value map);
Value tandem_set_new(Value iterable);
Value tandem_set_add(Value set, Value value);
Value tandem_set_has(Value set, Value value);
Value tandem_set_delete(Value set, Value value);
Value tandem_set_size(Value set);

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
// The `dns` host object (runtime/net.c): names to addresses and back.
Value tandem_dns_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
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
// Signal names and the os.constants.signals map, so `process` reports the same
// names `os` accepts.
const char *tandem_os_signal_name(int sig);
Value tandem_os_signal_constants(void);
// The `process` host object (runtime/process.c): the program's arguments and
// status, its streams, and the children it starts.
Value tandem_process_method(uint32_t id, int argc, Value a0, Value a1, Value a2,
                            Value a3, Value a4, Value a5);
Value tandem_process_prop(const char *name);
Value tandem_process_stream_prop(Value self, const char *name);


// path: the POSIX path namespace. Each returns a malloc'd string the caller
// frees after copying it into a Value.
char *tandem_path_normalize(const char *path);
char *tandem_path_join(int n, const char *const *parts);
char *tandem_path_resolve(int n, const char *const *parts);
char *tandem_path_basename(const char *path);
char *tandem_path_dirname(const char *path);
char *tandem_path_extname(const char *path);
char *tandem_path_relative(const char *from, const char *to);
bool tandem_path_is_absolute(const char *path);

// url: split, join and percent-encode a URI reference. Every string in UrlParts
// is malloc'd; split fills it, join reads it, clear releases it.
typedef struct {
    char *scheme;   // without the ':'
    char *userinfo; // without the '@'
    char *host;
    char *port;     // decimal text, empty when absent
    char *path;
    char *query;    // without the '?'
    char *fragment; // without the '#'
    // The reference string carried the '//' authority marker, so it belongs in
    // the rebuilt one even when every authority component is empty. `file:///x`
    // and `file:/x` are different references and the reference keeps them apart.
    bool slashes;
} UrlParts;

bool tandem_url_split(const char *s, UrlParts *u);
char *tandem_url_join(const UrlParts *u);
void tandem_url_parts_clear(UrlParts *u);
char *tandem_url_encode(const char *s, bool keep_reserved);
char *tandem_url_decode(const char *s);
// The ECMAScript URI functions. `component` selects encodeURIComponent and
// decodeURIComponent over encodeURI and decodeURI. A decoder returns NULL
// after throwing URIError, so its caller has to return at once.
char *tandem_uri_encode(const char *s, bool component);
char *tandem_uri_decode(const char *s, bool component, size_t *len);
Value tandem_url_parse_value(const char *s);
char *tandem_url_format_value(Value obj);
// The path portion of a file URL: a filesystem path with everything that would
// change the URL's meaning ('%', '?', '#'), everything outside the unreserved
// set and the sub-delimiters, and every non-ASCII byte written as a UTF-8
// percent escape in upper case. The '/' separator stays a separator.
char *tandem_file_path_escape(const char *path);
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
Value tandem_b_regexp(Value self, int argc, Value a0, Value a1, Value a2,
                      Value a3, Value a4, Value a5);
// String#search shared with the regex engine: the code point of the first
// match, or -1.
Value tandem_regex_search(Value re, Value str);
Value tandem_regex_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                          Value a2, Value a3, Value a4, Value a5);
Value tandem_method_call(uint32_t method, Value recv, int argc, Value *argv,
                         int line, int col);
int tandem_method_id(Value recv, const char *name);

// method families, called with the receiver in `self`
Value tandem_str_charcode_inbounds(Value self, Value idx);
Value tandem_str_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                        Value a2, Value a3, Value a4, Value a5);
Value tandem_arr_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                        Value a2, Value a3, Value a4, Value a5);
Value tandem_tui_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3,
                        Value a4, Value a5);
Value tandem_host_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                         Value a2, Value a3, Value a4, Value a5);
Value tandem_coro_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                         Value a2, Value a3, Value a4, Value a5);
Value tandem_num_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                        Value a2, Value a3, Value a4, Value a5);
Value tandem_bool_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                         Value a2, Value a3, Value a4, Value a5);
// call, apply and bind answer from the whole argument list, so this one takes
// argv rather than the six named slots the families above use.
Value tandem_fn_method(uint32_t id, Value recv, int argc, Value *argv, int line,
                       int col);
// The name a function was declared under, for Function#name.
void tandem_closure_set_name(Value fn, const char *name);
// A function bound to leading arguments, as `f.bind` answers it.
Value tandem_partial_new(Value fn, Value *fixed, uint32_t nfixed);

// equality
bool tandem_strict_eq(Value a, Value b);
bool tandem_loose_eq(Value a, Value b);

// promises (implemented in coro.c)
Value tandem_promise_delay(double ms);

// setTimeout and setInterval: schedule a callback, and take it back. `args` is
// V_UNDEF or an array of the arguments the callback is given.
Value tandem_timer_schedule(Value fn, double ms, Value args, bool repeat);
void tandem_timer_clear(double id);

// A timer that calls `tick(data)` when it comes due instead of completing a
// promise: the caller re-arms from inside the tick. `keepalive` false means the
// timer does not hold the program open by itself (a polling watcher).
void tandem_timer_tick(double ms, void (*tick)(void *), void *data, bool keepalive);
Value tandem_promise_all(Value arr);
Value tandem_promise_finally(Value p, Value fn);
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
Value tandem_arr_method_many(uint32_t id, Value self, int argc, Value *argv);
Value tandem_str_method_many(uint32_t id, Value self, int argc, Value *argv);
Value tandem_path_method_many(uint32_t id, int argc, Value *argv);
// `Math.max`, `Math.min` and `Math.hypot` take any number of arguments; a call
// wider than the six slots of the host dispatch arrives here with the whole
// argv, and V_UNDEF means the method is not one of those three.
Value tandem_host_method_many(uint32_t id, Value self, int argc, Value *argv);
Value tandem_os_method_many(uint32_t id, int argc, Value *argv);
Value tandem_b_print_mem(Value self, int argc, Value *argv);
Value tandem_b_stringraw_mem(Value self, int argc, Value *argv);
Value tandem_b_fromcharcode_mem(Value self, int argc, Value *argv);
Value tandem_b_fromcodepoint_mem(Value self, int argc, Value *argv);
Value tandem_b_settimeout_mem(Value self, int argc, Value *argv);
Value tandem_b_setinterval_mem(Value self, int argc, Value *argv);
Value tandem_b_println_mem(Value self, int argc, Value *argv);
Value tandem_b_print(Value self, int argc, Value a0, Value a1, Value a2,
                     Value a3, Value a4, Value a5);
Value tandem_b_println(Value self, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5);
Value tandem_b_delay(Value self, int argc, Value a0, Value a1, Value a2,
                     Value a3, Value a4, Value a5);
Value tandem_b_assert(Value self, int argc, Value a0, Value a1, Value a2,
                      Value a3, Value a4, Value a5);
Value tandem_b_cstr(Value self, int argc, Value a0, Value a1, Value a2,
                    Value a3, Value a4, Value a5);
Value tandem_b_cstrfree(Value self, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5);
Value tandem_b_cstrtext(Value self, int argc, Value a0, Value a1, Value a2,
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
Value tandem_b_isnan(Value self, int argc, Value a0, Value a1, Value a2,
                     Value a3, Value a4, Value a5);
Value tandem_b_issafeinteger(Value self, int argc, Value a0, Value a1,
                             Value a2, Value a3, Value a4, Value a5);
Value tandem_b_boolean(Value self, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5);
Value tandem_b_settimeout(Value self, int argc, Value a0, Value a1, Value a2,
                          Value a3, Value a4, Value a5);
Value tandem_b_setinterval(Value self, int argc, Value a0, Value a1, Value a2,
                           Value a3, Value a4, Value a5);
Value tandem_b_cleartimeout(Value self, int argc, Value a0, Value a1, Value a2,
                            Value a3, Value a4, Value a5);
Value tandem_b_clearinterval(Value self, int argc, Value a0, Value a1, Value a2,
                             Value a3, Value a4, Value a5);
Value tandem_b_encodeuri(Value self, int argc, Value a0, Value a1, Value a2,
                         Value a3, Value a4, Value a5);
Value tandem_b_encodeuricomponent(Value self, int argc, Value a0, Value a1,
                                  Value a2, Value a3, Value a4, Value a5);
Value tandem_b_decodeuri(Value self, int argc, Value a0, Value a1, Value a2,
                         Value a3, Value a4, Value a5);
Value tandem_b_decodeuricomponent(Value self, int argc, Value a0, Value a1,
                                  Value a2, Value a3, Value a4, Value a5);
Value tandem_b_structuredclone(Value self, int argc, Value a0, Value a1, Value a2,
                               Value a3, Value a4, Value a5);
Value tandem_bound_call(Value self, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5);

// the terminal's size, as [columns, rows]
Value tandem_terminal_size(void);

// formatting
const char *tandem_value_type_name(Value v);
// The name a string method id belongs to, for a message about it.
const char *tandem_str_method_name(int id);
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
typedef struct Frame Frame;

// The shadow stack: one frame per function in flight, pushed by generated
// code. The frame lives in the function's own stack slot and the chain hangs
// off the running coroutine, so a suspended coroutine keeps its own frames.
// The top of the shadow stack; generated code pushes and pops it inline, and a
// coroutine switch swaps it beside the stack pointer.
extern Frame *tandem_frame_top;
void tandem_frame_push(Frame *f, const char *name);
void tandem_frame_pop(Frame *f);
void tandem_frame_pop_mismatch(Frame *f);
size_t tandem_frame_trace(char *buf, size_t cap);

// Plain object maps created, and the block census by creating site. The census
// is off unless TANDEM_BLOCK_CENSUS=1, and when it is off this costs one load
// and one test: the counter itself lives in a cold function, because a call per
// constructor measured 2.5% of the json-parse row -- a counter that perturbs
// what it measures is worse than no counter.
extern size_t stat_objmaps;
void tandem_census_record(int site, size_t bytes);
// Compiled out by default. A runtime flag was measured at 2.3% of the
// json-parse row with the census off -- twelve instructions per constructor --
// so this is a build flag instead: `-DTANDEM_BLOCK_CENSUS` on the runtime and
// the counter costs nothing in a build that does not ask for it.
#ifdef TANDEM_BLOCK_CENSUS
#define tandem_census_add(site, bytes) tandem_census_record((site), (bytes))
#else
#define tandem_census_add(site, bytes) ((void)0)
#endif
enum {
    SITE_STR_NEW, SITE_STR_ALLOC, SITE_STRING_CONCAT, SITE_ARRAY_NEW,
    SITE_ARRAY_GROW, SITE_OBJMAP, SITE_OBJMAP_ARRAY, SITE_INST,
    SITE_CLOSURE, SITE_CELL, SITE_MAP, SITE_COUNT
};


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
#if defined(__wasm__)
    void *wasm_top; // address of the start frame's first local
    void *wasm_sp;  // address where the flow last switched out
#endif
    Value sent;
    Value resume_value;
    int resume_error;
    Value result;
    Promise *promise;
    Promise *next_promise; // an async generator's pending next() promise
    Coro *resumer;
    Coro *next;
    Frame *frame_top; // the innermost frame this coroutine is inside
};

extern Coro *tandem_current_coro;
extern void *tandem_scheduler_sp;

Value tandem_entry(Value self, int argc, Value a0, Value a1, Value a2,
                   Value a3, Value a4, Value a5);
void tandem_coro_switch(void **save_sp, void *new_sp);
void *tandem_get_sp(void);
void tandem_init(void);
bool tandem_exe_path(char *buf, size_t cap);
void tandem_dotenv_load(void);
const char *tandem_env_value(const char *name);
size_t tandem_dotenv_count(void);
const char *tandem_dotenv_key(size_t index);
const char *tandem_dotenv_value_at(size_t index);
void tandem_run(void);
void tandem_fail_in_coro(const char *message);

#endif
