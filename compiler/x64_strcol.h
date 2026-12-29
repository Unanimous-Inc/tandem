// Intrinsic call names lowered by compiler/x64_strcol.c for the own backend.
//
// The analysed program is lowered to our IR with plain calls to these
// intrinsics for the operations whose semantics are the runtime's, and
// x64_strcol_emit replaces the call with an inline fast path plus a call to
// the same runtime entry point the LLVM backend uses on the slow path.
//
// Strings
//   __tandem_str_length(s)                       -> f64  code-point length
//   __tandem_str_charcode(s, i)                  -> Value boxed char code
//   __tandem_str_concat(a, b)                    -> Value
//   __tandem_str_append(slot, add)               -> Value
//   __tandem_str_freeze(s)                       -> void
//   __tandem_str_materialize(s)                  -> Value
//   __tandem_str_eq(a, b)                        -> i64 bool
//   __tandem_str_cmp(a, b)                       -> i64
// Arrays
//   __tandem_arr_length(a)                       -> f64
//   __tandem_arr_get(a, i, line, col)            -> Value
//   __tandem_arr_set(a, i, v, line, col)         -> void
//   __tandem_arr_push(a, v)                      -> f64 new length
// Maps and Sets
//   __tandem_map_new(iterable)                   -> Value
//   __tandem_map_get(m, k)                       -> Value
//   __tandem_map_set(m, k, v)                    -> Value receiver
//   __tandem_map_has(m, k)                       -> Value boolean
//   __tandem_map_delete(m, k)                    -> Value boolean
//   __tandem_map_size(m)                         -> Value number
//   __tandem_set_new(iterable)                   -> Value
//   __tandem_set_add(s, v)                       -> Value receiver
//   __tandem_set_has(s, v)                       -> Value boolean
//   __tandem_set_delete(s, v)                    -> Value boolean
//   __tandem_set_size(s)                         -> Value number

#ifndef TANDEM_X64_STRCOL_H
#define TANDEM_X64_STRCOL_H

#define X64_STRCOL_STR_LENGTH "__tandem_str_length"
#define X64_STRCOL_STR_CHARCODE "__tandem_str_charcode"
#define X64_STRCOL_STR_CONCAT "__tandem_str_concat"
#define X64_STRCOL_STR_APPEND "__tandem_str_append"
#define X64_STRCOL_STR_FREEZE "__tandem_str_freeze"
#define X64_STRCOL_STR_MATERIALIZE "__tandem_str_materialize"
#define X64_STRCOL_STR_EQ "__tandem_str_eq"
#define X64_STRCOL_STR_CMP "__tandem_str_cmp"
#define X64_STRCOL_ARR_LENGTH "__tandem_arr_length"
#define X64_STRCOL_ARR_GET "__tandem_arr_get"
#define X64_STRCOL_ARR_SET "__tandem_arr_set"
#define X64_STRCOL_ARR_PUSH "__tandem_arr_push"
#define X64_STRCOL_MAP_NEW "__tandem_map_new"
#define X64_STRCOL_MAP_GET "__tandem_map_get"
#define X64_STRCOL_MAP_SET "__tandem_map_set"
#define X64_STRCOL_MAP_HAS "__tandem_map_has"
#define X64_STRCOL_MAP_DELETE "__tandem_map_delete"
#define X64_STRCOL_MAP_SIZE "__tandem_map_size"
#define X64_STRCOL_SET_NEW "__tandem_set_new"
#define X64_STRCOL_SET_ADD "__tandem_set_add"
#define X64_STRCOL_SET_HAS "__tandem_set_has"
#define X64_STRCOL_SET_DELETE "__tandem_set_delete"
#define X64_STRCOL_SET_SIZE "__tandem_set_size"

#endif
