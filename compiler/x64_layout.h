// Tagged value representation and aggregate layout lowering for the own
// x86-64 backend (docs/without-llvm.md §2 and §9, S3).
//
// Two halves, both reading the one shared description in runtime/layout.h so
// the compiler and the runtime cannot disagree:
//
//   - layout arithmetic: the byte offset of a class instance's field, the
//     size of an instance / tuple / array payload / heap string, for a struct
//     whose header precedes a run of 8-byte Value slots aligned to 8;
//   - the tagged-value intrinsics the lowering emits as IR calls and
//     x64_layout_emit() turns into inline x86-64: boxing and unboxing a
//     number, the tag tests, pointer tagging, and field/element addressing.
//
// Values are NaN-boxed 64-bit words (runtime/layout.h): a double is its own
// bits, an integer lives behind tag 0x7FFD, immediates behind 0x7FF9,
// pointers behind 0x7FFA and short strings behind 0x7FFB/0x7FFC. The
// intrinsics preserve that encoding exactly; runtime/tandem.h implements the
// same operations in C and tests/layout-tests.sh pins the two together.

#ifndef TANDEM_X64_LAYOUT_H
#define TANDEM_X64_LAYOUT_H

#include "x64.h"
#include "../runtime/layout.h"

// The IR symbol names the front end (or any lowering) calls for a layout
// operation. A call with one of these exact names and the expected argument
// count is handled inline by x64_layout_emit(), never by the runtime.
#define X64_INTR_BOX_F64 "__tdm_box_f64"     // (f64) -> i64
#define X64_INTR_UNBOX_F64 "__tdm_unbox_f64" // (i64) -> f64
#define X64_INTR_BOX_INT "__tdm_box_int"     // (i64) -> i64
#define X64_INTR_IS_NUM "__tdm_is_num"       // (i64) -> i1
#define X64_INTR_IS_DOUBLE "__tdm_is_double" // (i64) -> i1
#define X64_INTR_IS_INT "__tdm_is_int"       // (i64) -> i1
#define X64_INTR_TAG_OF "__tdm_tag_of"       // (i64) -> i64
#define X64_INTR_TAG_PTR "__tdm_tag_ptr"     // (ptr) -> i64
#define X64_INTR_UNTAG_PTR "__tdm_untag_ptr" // (i64) -> ptr
#define X64_INTR_FIELD_PTR "__tdm_field_ptr" // (ptr Inst, i64 field) -> ptr
#define X64_INTR_ELEM_PTR "__tdm_elem_ptr"   // (ptr values, i64 index) -> ptr
#define X64_INTR_INST_BYTES "__tdm_inst_bytes"               // (i64 nfields) -> i64
#define X64_INTR_TUPLE_BYTES "__tdm_tuple_bytes"             // (i64 n) -> i64
#define X64_INTR_ARRAY_PACKED_BYTES "__tdm_array_packed_bytes" // (i64 cap) -> i64
#define X64_INTR_STR_BYTES "__tdm_str_bytes"                 // (i64 len) -> i64

// True when `name` is one of the intrinsics above and `nargs` is the argument
// count it takes; an IR verifier or lowering can refuse a bad call early.
bool x64_layout_intrinsic_sig(const char *name, uint32_t nargs);

// The layout arithmetic, in bytes. They wrap the shared rules in
// runtime/layout.h; the runtime's allocations use the same functions.
size_t x64_layout_field_offset(size_t field_index);
size_t x64_layout_inst_bytes(size_t nfields);
size_t x64_layout_elem_offset(size_t index);
size_t x64_layout_tuple_bytes(size_t n);
size_t x64_layout_array_packed_bytes(size_t cap);
size_t x64_layout_str_bytes(size_t len);
size_t x64_layout_align_up(size_t size, size_t align);

// The unit's entry point: x64.c calls this for every instruction before its
// integer fallback. Emits tagged-value and layout intrinsics; returns false
// for every other instruction so the generic lowering runs.
bool x64_layout_emit(X64Ctx *ctx, const IrInst *i);

#endif
