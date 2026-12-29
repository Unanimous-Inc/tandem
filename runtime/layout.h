// The object layouts and flag bits that the compiler and the runtime both
// spell out, in one place.
//
// The compiler emits string literals as constants with the Str header written
// into them by hand (compiler/irgen.c), so the header's size and the offsets
// of its fields are compiled into every program that has a literal in it. They
// used to be repeated in runtime/tandem.h and in compiler/irgen.c, and one
// layout change landed on the runtime side only. Both sides include this file
// now, and runtime/tandem.h checks the struct against it at compile time.
//
// Everything here is a number the two sides must agree on: adding or moving a
// field means changing this file and the struct together, and the checks below
// fail the build if they disagree.

#ifndef TANDEM_LAYOUT_H
#define TANDEM_LAYOUT_H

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
#define SSTR_TAG 0x7FFBULL
#define SSTR_TAG6 0x7FFCULL
#define SSTR_MAX 6
#define SSTR_LEN_SHIFT 45
#define SSTR_FIVE_MASK 0xFFFFFFFFFFULL
#define SSTR_ASCII_BIT (1ULL << 40)

// ---- Arr ------------------------------------------------------------------
#define OFF_ARR_LEN 8
#define OFF_ARR_CAP 12
#define OFF_ARR_DATA 16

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

#endif
