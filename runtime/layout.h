// The object layouts, value encoding and flag bits that the compiler and the
// runtime both spell out, in one place.
//
// The compiler emits string literals as constants with the Str header written
// into them by hand (compiler/irgen.c), indexes instance fields and array
// elements at fixed byte offsets, and tests the tag bits of a value to tell a
// number from a pointer or an immediate. The own backend (compiler/x64.c and
// compiler/x64_layout.c) reads the same numbers. They used to be repeated in
// runtime/tandem.h and in compiler/irgen.c, and one layout change landed on the
// runtime side only. Both sides include this file now, and runtime/tandem.h
// checks the structs against it at compile time.
//
// Everything here is a number the two sides must agree on: adding or moving a
// field means changing this file and the struct together, and the checks below
// fail the build if they disagree.

#ifndef TANDEM_LAYOUT_H
#define TANDEM_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// ---- tagged values --------------------------------------------------------
// One 64-bit word holds every Tandem value (see runtime/tandem.h for the
// prose). The top 16 bits select the class:
//
//   double    any bit pattern whose top 16 bits are not 0x7FF9..0x7FFD
//   immediate 0x7FF9, low 48 bits a small code (false/true/null/undefined/host)
//   pointer   0x7FFA, low 48 bits the heap address
//   short str 0x7FFB (up to five bytes) or 0x7FFC (six bytes)
//   integer   0x7FFD, low 48 bits two's-complement -2^47..2^47-1
//
// With the integer tag at the top of the run, both integers and doubles are
// exactly `(v >> 48) - 0x7FF9 > 3`.
// The short string tag numbers, 16-bit. The payload encoding is beside the
// short string helpers below.
#define SSTR_TAG 0x7FFBULL
#define SSTR_TAG6 0x7FFCULL

#define TAG_IMM ((uint64_t)0x7FF9ULL << 48)
#define TAG_PTR ((uint64_t)0x7FFAULL << 48)
#define TAG_INT ((uint64_t)0x7FFDULL << 48)
#define TAG_SSTR ((uint64_t)SSTR_TAG << 48)
#define TAG_SSTR6 ((uint64_t)SSTR_TAG6 << 48)
#define MASK48 0x0000FFFFFFFFFFFFULL
// One quiet NaN for every double NaN in a Value, clear of the tag space.
#define CANON_NAN ((uint64_t)0x7FF8000000000000ULL)
#define INT_PAYLOAD_MIN (-((int64_t)1 << 47))
#define INT_PAYLOAD_MAX (((int64_t)1 << 47) - 1)

#define V_FALSE (TAG_IMM | 0ULL)
#define V_TRUE (TAG_IMM | 1ULL)
#define V_NULL (TAG_IMM | 2ULL)
#define V_UNDEF (TAG_IMM | 3ULL)

// Add this to a value's top 16 bits (v >> 48) and compare unsigned against 1:
// the result is 0 for TAG_IMM, 1 for TAG_PTR and larger for anything else, so
// `ugt 1` is exactly "this is a number". The bias is the negation of the
// shifted-down tag, because what is being added to is the 16-bit field, not
// the whole word.
#define TAG_BIAS (0ULL - (TAG_IMM >> 48))

static inline uint32_t tdm_tag16(uint64_t v) { return (uint32_t)(v >> 48); }
static inline bool tdm_is_imm(uint64_t v) { return (v >> 48) == 0x7FF9u; }
static inline bool tdm_is_ptr(uint64_t v) { return (v >> 48) == 0x7FFAu; }
static inline bool tdm_is_int(uint64_t v) { return (v >> 48) == 0x7FFDu; }
static inline bool tdm_is_sstr(uint64_t v) {
    return (v >> 48) - SSTR_TAG <= 1;
}
static inline bool tdm_is_double(uint64_t v) {
    uint64_t t = v >> 48;
    return t < 0x7FF9u || t > 0x7FFDu;
}
// Both integers and doubles: the one test the emitted code uses to refuse a
// non-number before a raw double read.
static inline bool tdm_is_num(uint64_t v) {
    return (v >> 48) - 0x7FF9u > 3;
}
static inline int64_t tdm_to_int(uint64_t v) {
    return (int64_t)(v << 16) >> 16;
}
static inline uint64_t tdm_from_int(int64_t i) {
    return TAG_INT | ((uint64_t)i & MASK48);
}
static inline bool tdm_int_fits(int64_t i) {
    return i >= INT_PAYLOAD_MIN && i <= INT_PAYLOAD_MAX;
}
static inline uint64_t tdm_from_double(double d) {
    if (d != d) return CANON_NAN;
    uint64_t v;
    memcpy(&v, &d, 8);
    return v;
}
static inline double tdm_to_double(uint64_t v) {
    if (tdm_is_int(v)) return (double)tdm_to_int(v);
    double d;
    memcpy(&d, &v, 8);
    return d;
}
static inline uint64_t tdm_tag_ptr(const void *p) {
    return TAG_PTR | ((uint64_t)(uintptr_t)p & MASK48);
}
static inline void *tdm_untag_ptr(uint64_t v) {
    return (void *)(uintptr_t)(v & MASK48);
}
static inline uint64_t tdm_imm_code(uint64_t v) { return v & MASK48; }

// ---- Str ------------------------------------------------------------------
// Obj header, byte length, capacity word, the code-point seek cache, the
// code-point count, then the bytes.
#define OFF_STR_LEN 8
#define OFF_STR_CAP 12
#define OFF_STR_SEEK 16
#define OFF_STR_CPLEN 24
#define OFF_STR_DATA 32
// Str's header up to and including the code-point count: the bytes start here.
#define STR_HEADER_BYTES 32

// The top bits of Str's capacity word. See runtime/tandem.h.
#define STR_OWNED 0x80000000u
#define STR_ASCII 0x40000000u
#define STR_CAP(cap) ((cap) & ~(STR_OWNED | STR_ASCII))

// The code-point count of a string nobody has counted, or one that grew since
// it was counted. A real string cannot reach it: it would need four billion
// code points, which is sixteen gigabytes of text.
#define STR_CPLEN_UNKNOWN 0xFFFFFFFFu

// ---- inline short strings -------------------------------------------------
// A string of up to six bytes can live in the 48-bit payload of a Value
// instead of on the heap. Five bytes fit beside a 3-bit length and an ASCII
// flag (tag SSTR_TAG); the sixth byte needs the whole payload, so a six-byte
// string has its own tag (SSTR_TAG6). Every byte count from zero to six is
// therefore representable, and the four non-double tags sit in the one
// contiguous run of NaN patterns the value model reserves: 0x7FF9 immediate,
// 0x7FFA pointer, 0x7FFB/0x7FFC short strings, 0x7FFD integer. The integer tag
// at the top of that run makes "is a number" one unsigned compare in the
// emitted code and in the runtime.
#define SSTR_MAX 6
#define SSTR_LEN_SHIFT 45
#define SSTR_FIVE_MASK 0xFFFFFFFFFFULL
#define SSTR_ASCII_BIT (1ULL << 40)

// ---- heap object header and tags ------------------------------------------
#define OFF_OBJ_TAG 0
#define OFF_OBJ_SIZE 4
#define OBJ_HEADER_BYTES 8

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
    T_PARTIAL = 18, // a function bound to leading arguments: `f.bind(receiver, a)`
    T_FOREIGN = 19, // a C address: a `cstring` or a `ptr` (runtime/ffi.c)
    T_LIB = 20, // a dynamically loaded library: `dyn.open`'s handle
    T_BUILDER = 21, // the storage behind a Builder instance (runtime/builder.c)
    T_WORD = 22, // an exact 64-bit word (runtime/core.c)
};

// ---- Arr ------------------------------------------------------------------
#define OFF_ARR_LEN 8
#define OFF_ARR_CAP 12
#define OFF_ARR_DATA 16
// The whole Arr struct: Obj header, length and capacity, the data pointer and
// the flags word. Its payload buffer starts here.
#define ARR_HEADER_BYTES 32

// ---- other objects --------------------------------------------------------
#define OFF_CELL_VALUE 8
// ---- Fn (a closure, runtime/tandem.h) -------------------------------------
// The object header's tag says T_FN (4); the fields below are what an indirect
// call and a closure body read. The code pointer is the body's entry point in
// the closure calling convention (see compiler/x64_closure.h), the cells are
// tagged pointers to the captured variables' Cell objects.
#define OFF_FN_NPARAMS 8
#define OFF_FN_FLAGS 12
#define OFF_FN_CODE 16
#define OFF_FN_NCELLS 24
#define OFF_FN_MIN_ARGS 28
#define OFF_FN_MAX_ARGS 32
// The reference's Function#length: the count of a function's parameters before
// its first default or rest parameter. The compiler computes it and stores it
// here, because the runtime cannot recover it from the argument checks.
#define OFF_FN_LENGTH 36
#define OFF_FN_CELLS 40
#define OFF_INST_KLASS 8
#define OFF_INST_FIELDS 16
#define OFF_RESULT_VALUE 8
#define OFF_RESULT_DONE 16

// ---- layout arithmetic ----------------------------------------------------
// The rules the compiler and the runtime both compute from, so a size or an
// offset is written once. Every field slot in a Tandem aggregate is one
// 8-byte tagged Value, aligned to 8.

// One tagged value slot: a class field, an array element, a tuple position, a
// closure cell.
#define VALUE_BYTES 8u
#define VALUE_ALIGN 8u

// General alignment helper for a slot of a given size and alignment.
static inline size_t tdm_align_up(size_t size, size_t align) {
    return ((size + align - 1u) / align) * align;
}

// The byte offset of a class instance's field `index`, 0-based, from the start
// of the Inst object.
static inline size_t tdm_field_offset(size_t index) {
    return OFF_INST_FIELDS + VALUE_BYTES * index;
}

// The byte size of an Inst header plus `nfields` Value slots, padded to the
// slot alignment.
static inline size_t tdm_inst_bytes(size_t nfields) {
    return OFF_INST_FIELDS + VALUE_BYTES * nfields;
}

// The byte offset of array element `index` inside the element buffer.
static inline size_t tdm_elem_offset(size_t index) {
    return VALUE_BYTES * index;
}

// The byte size of a tuple of `n` values: a tuple is a fixed-length array, so
// its element buffer is `n` Value slots.
static inline size_t tdm_tuple_bytes(size_t n) {
    return tdm_align_up(VALUE_BYTES * n, VALUE_ALIGN);
}

// The byte size of the element buffer of an array with capacity `cap`.
static inline size_t tdm_array_buffer_bytes(size_t cap) {
    return tdm_tuple_bytes(cap);
}

// The byte size of an Arr object whose payload is packed directly after the
// header (an array of at most ARR_PACK_MAX elements).
static inline size_t tdm_array_packed_bytes(size_t cap) {
    return tdm_align_up(ARR_HEADER_BYTES + VALUE_BYTES * cap, VALUE_ALIGN);
}

// The byte size of a heap Str header plus `len` bytes and the NUL, padded to
// the allocation alignment.
static inline size_t tdm_str_bytes(size_t len) {
    return tdm_align_up(STR_HEADER_BYTES + len + 1u, 8u);
}

#endif
