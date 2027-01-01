// Runtime call lowering for the own x86-64 backend: the canonical runtime
// function list, System V argument marshalling, result handling and the
// safepoint property of each call (docs/without-llvm.md §2, S3).
//
// The table below is the runtime side of irgen.c's `declare(g, ...)` list plus
// the builtin dispatchers, with each signature taken from the C prototype in
// runtime/tandem.h (or runtime/cabi.c where the runtime declares no header
// prototype). tests/x64_rt_test.c pins the prototypes with _Static_assert so a
// runtime signature change fails the test instead of lowering the wrong width
// or register class.

#include "x64_rt.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const X64RtSig RUNTIME_CALLS[] = {
    {"tandem_add", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_arity_error", IR_T_VOID, 6, {IR_T_PTR, IR_T_I32, IR_T_I32, IR_T_I32, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_arr_method", IR_T_I64, 9, {IR_T_I32, IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_array_all_strings", IR_T_I1, 1, {IR_T_I64}, false, false},
    {"tandem_array_fill_loop", IR_T_I32, 5, {IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I32}, false, true},
    {"tandem_array_fill_zero", IR_T_I32, 4, {IR_T_I64, IR_T_F64, IR_T_F64, IR_T_I32}, false, true},
    {"tandem_array_forget_numbers", IR_T_VOID, 1, {IR_T_I64}, false, false},
    {"tandem_array_forget_strings", IR_T_VOID, 1, {IR_T_I64}, false, false},
    {"tandem_array_from_range", IR_T_I64, 3, {IR_T_PTR, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_array_index_panic", IR_T_VOID, 4, {IR_T_F64, IR_T_F64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_array_new", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_array_new_numbers", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_array_note_loop_strings", IR_T_VOID, 2, {IR_T_I64, IR_T_I32}, false, false},
    {"tandem_array_push", IR_T_VOID, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_array_reserve_loop", IR_T_I32, 4, {IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I32}, false, true},
    {"tandem_array_rest", IR_T_I64, 2, {IR_T_I64, IR_T_I32}, false, true},
    {"tandem_array_set_all_strings", IR_T_VOID, 2, {IR_T_I64, IR_T_I1}, false, false},
    {"tandem_async_iter_begin", IR_T_I64, 3, {IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_async_iter_next", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_async_new", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_async_newm", IR_T_I64, 9, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_await", IR_T_I64, 3, {IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_b_assert", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_boolean", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_clearinterval", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_cleartimeout", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_cstr", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_cstrfree", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_cstrtext", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_decodeuri", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_decodeuricomponent", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_delay", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_encodeuri", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_encodeuricomponent", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_fromcharcode", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_fromcodepoint", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_isfinite", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_isinteger", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_isnan", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_issafeinteger", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_number", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_parsefloat", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_parseint", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_print", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_println", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_regexp", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_regexpescape", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_setinterval", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_settimeout", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_string", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_stringraw", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_b_structuredclone", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_band", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_bnot", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_bool_method", IR_T_I64, 9, {IR_T_I32, IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_bor", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_buffer_length", IR_T_I64, 3, {IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_builder_lit_fill", IR_T_I64, 7, {IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_builtin", IR_T_I64, 1, {IR_T_I32}, false, true},
    {"tandem_bxor", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_cabi_array_to_slice", IR_T_VOID, 4, {IR_T_I64, IR_T_I32, IR_T_PTR, IR_T_PTR}, false, false},
    {"tandem_cabi_bool_from_value", IR_T_I32, 1, {IR_T_I64}, false, false},
    {"tandem_cabi_boot", IR_T_VOID, 0, {}, false, false},
    {"tandem_cabi_callback_expired", IR_T_VOID, 0, {}, false, true},
    {"tandem_cabi_callback_new", IR_T_I64, 3, {IR_T_PTR, IR_T_I32, IR_T_PTR}, false, true},
    {"tandem_cabi_callback_release", IR_T_VOID, 1, {IR_T_I64}, false, false},
    {"tandem_cabi_callback_target", IR_T_PTR, 1, {IR_T_I64}, false, false},
    {"tandem_cabi_char_from_value", IR_T_I32, 1, {IR_T_I64}, false, false},
    {"tandem_cabi_clear_error", IR_T_VOID, 0, {}, false, false},
    {"tandem_cabi_cstring_from_value", IR_T_PTR, 1, {IR_T_I64}, false, true},
    {"tandem_cabi_f64_from_value", IR_T_F64, 1, {IR_T_I64}, false, false},
    {"tandem_cabi_free_array", IR_T_VOID, 3, {IR_T_PTR, IR_T_PTR, IR_T_I64}, false, false},
    {"tandem_cabi_free_ptr", IR_T_VOID, 1, {IR_T_PTR}, false, false},
    {"tandem_cabi_free_str", IR_T_VOID, 3, {IR_T_PTR, IR_T_PTR, IR_T_I64}, false, false},
    {"tandem_cabi_i64_from_value", IR_T_I64, 1, {IR_T_I64}, false, false},
    {"tandem_cabi_last_error_tls", IR_T_PTR, 0, {}, false, false},
    {"tandem_cabi_null_callback", IR_T_VOID, 1, {IR_T_PTR}, false, true},
    {"tandem_cabi_open", IR_T_PTR, 4, {IR_T_PTR, IR_T_I32, IR_T_PTR, IR_T_PTR}, false, true},
    {"tandem_cabi_ptr_from_value", IR_T_PTR, 1, {IR_T_I64}, false, false},
    {"tandem_cabi_raise_if_error", IR_T_VOID, 1, {IR_T_PTR}, false, true},
    {"tandem_cabi_record_error", IR_T_VOID, 0, {}, false, false},
    {"tandem_cabi_slice_to_array", IR_T_I64, 3, {IR_T_PTR, IR_T_I64, IR_T_I32}, false, true},
    {"tandem_cabi_str_from_c", IR_T_I64, 2, {IR_T_PTR, IR_T_I64}, false, true},
    {"tandem_cabi_str_from_value", IR_T_VOID, 3, {IR_T_I64, IR_T_PTR, IR_T_PTR}, false, true},
    {"tandem_cabi_str_to_c", IR_T_VOID, 3, {IR_T_I64, IR_T_PTR, IR_T_PTR}, false, false},
    {"tandem_cabi_sym", IR_T_PTR, 2, {IR_T_PTR, IR_T_PTR}, false, false},
    {"tandem_cabi_u64_from_value", IR_T_I64, 1, {IR_T_I64}, false, false},
    {"tandem_cabi_value_from_bool", IR_T_I64, 1, {IR_T_I32}, false, true},
    {"tandem_cabi_value_from_char", IR_T_I64, 1, {IR_T_I32}, false, true},
    {"tandem_cabi_value_from_cstring", IR_T_I64, 1, {IR_T_PTR}, false, true},
    {"tandem_cabi_value_from_f64", IR_T_I64, 1, {IR_T_F64}, false, true},
    {"tandem_cabi_value_from_i64", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_cabi_value_from_ptr", IR_T_I64, 1, {IR_T_PTR}, false, true},
    {"tandem_cabi_value_from_u64", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_call", IR_T_I64, 5, {IR_T_I64, IR_T_I32, IR_T_PTR, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_cell_new", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_class_add_interface", IR_T_VOID, 2, {IR_T_I64, IR_T_I32}, false, true},
    {"tandem_class_add_method", IR_T_VOID, 4, {IR_T_I64, IR_T_PTR, IR_T_I64, IR_T_I32}, false, true},
    {"tandem_class_new", IR_T_I64, 6, {IR_T_PTR, IR_T_I64, IR_T_I32, IR_T_PTR, IR_T_I32, IR_T_PTR}, false, true},
    {"tandem_class_set_ctor", IR_T_VOID, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_class_set_field_init", IR_T_VOID, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_class_static_get", IR_T_I64, 2, {IR_T_I64, IR_T_I32}, false, true},
    {"tandem_class_static_set", IR_T_VOID, 3, {IR_T_I64, IR_T_I32, IR_T_I64}, false, true},
    {"tandem_closure_new", IR_T_I64, 6, {IR_T_PTR, IR_T_I32, IR_T_I32, IR_T_I32, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_closure_set_name", IR_T_VOID, 2, {IR_T_I64, IR_T_PTR}, false, true},
    {"tandem_coro_method", IR_T_I64, 9, {IR_T_I32, IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_coro_new", IR_T_I64, 8, {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_coro_newm", IR_T_I64, 9, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_coro_resume_raw", IR_T_I1, 3, {IR_T_I64, IR_T_I64, IR_T_PTR}, false, true},
    {"tandem_delete_index", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_delete_member", IR_T_I64, 4, {IR_T_I64, IR_T_PTR, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_div", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_dynamic_import", IR_T_I64, 5, {IR_T_I64, IR_T_PTR, IR_T_PTR, IR_T_PTR, IR_T_I32}, false, true},
    {"tandem_ffi_bind", IR_T_VOID, 5, {IR_T_PTR, IR_T_PTR, IR_T_PTR, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_ffi_cstring_ptr", IR_T_PTR, 1, {IR_T_I64}, false, false},
    {"tandem_ffi_cstring_view", IR_T_I64, 1, {IR_T_PTR}, false, true},
    {"tandem_ffi_ptr_value", IR_T_PTR, 1, {IR_T_I64}, false, false},
    {"tandem_ffi_ptr_view", IR_T_I64, 1, {IR_T_PTR}, false, true},
    {"tandem_frame_pop", IR_T_VOID, 1, {IR_T_PTR}, false, false},
    {"tandem_frame_pop_mismatch", IR_T_VOID, 1, {IR_T_PTR}, false, false},
    {"tandem_frame_push", IR_T_VOID, 2, {IR_T_PTR, IR_T_PTR}, false, false},
    {"tandem_gc_add_root", IR_T_VOID, 1, {IR_T_PTR}, false, false},
    {"tandem_ge", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_gt", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_host_method", IR_T_I64, 9, {IR_T_I32, IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_in", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_index_get", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_index_set", IR_T_VOID, 5, {IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_init", IR_T_VOID, 0, {}, false, true},
    {"tandem_inst_new", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_instanceof", IR_T_I1, 2, {IR_T_I64, IR_T_I64}, false, false},
    {"tandem_invoke", IR_T_I64, 6, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_PTR, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_is", IR_T_I1, 2, {IR_T_I64, IR_T_I32}, false, false},
    {"tandem_iter_begin", IR_T_I64, 3, {IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_iter_done", IR_T_I1, 1, {IR_T_I64}, false, false},
    {"tandem_iter_slot", IR_T_I64, 1, {IR_T_I64}, false, false},
    {"tandem_iter_step", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_le", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_loose_eq", IR_T_I1, 2, {IR_T_I64, IR_T_I64}, false, false},
    {"tandem_lt", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_member_get", IR_T_I64, 4, {IR_T_I64, IR_T_PTR, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_member_get_optional", IR_T_I64, 4, {IR_T_I64, IR_T_PTR, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_method_call", IR_T_I64, 6, {IR_T_I32, IR_T_I64, IR_T_I32, IR_T_PTR, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_method_closure", IR_T_I64, 2, {IR_T_I64, IR_T_PTR}, false, true},
    {"tandem_mod", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_mul", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_new", IR_T_I64, 5, {IR_T_I64, IR_T_I32, IR_T_PTR, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_num_method", IR_T_I64, 9, {IR_T_I32, IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_obj_bound", IR_T_I64, 2, {IR_T_I64, IR_T_PTR}, false, true},
    {"tandem_obj_call", IR_T_I64, 6, {IR_T_I64, IR_T_PTR, IR_T_I32, IR_T_PTR, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_obj_call_cached", IR_T_I64, 8, {IR_T_I64, IR_T_PTR, IR_T_I32, IR_T_PTR, IR_T_I32, IR_T_I32, IR_T_PTR, IR_T_PTR}, false, true},
    {"tandem_obj_get", IR_T_I64, 4, {IR_T_I64, IR_T_PTR, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_obj_method", IR_T_I64, 2, {IR_T_I64, IR_T_PTR}, false, true},
    {"tandem_obj_set", IR_T_VOID, 5, {IR_T_I64, IR_T_PTR, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_objmap_delete", IR_T_I1, 2, {IR_T_I64, IR_T_PTR}, false, true},
    {"tandem_objmap_new", IR_T_I64, 0, {}, false, true},
    {"tandem_objmap_set", IR_T_VOID, 3, {IR_T_I64, IR_T_PTR, IR_T_I64}, false, true},
    {"tandem_objmap_spread", IR_T_VOID, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_panic_value", IR_T_VOID, 5, {IR_T_PTR, IR_T_I64, IR_T_PTR, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_promise_resolved", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_ptr_to_word", IR_T_I64, 3, {IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_regex_new", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_shl", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_shr", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_spread", IR_T_I64, 3, {IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_str_append", IR_T_I64, 2, {IR_T_PTR, IR_T_I64}, false, true},
    {"tandem_str_char", IR_T_I64, 2, {IR_T_I64, IR_T_F64}, false, true},
    {"tandem_str_char_eq", IR_T_I32, 4, {IR_T_I64, IR_T_F64, IR_T_I64, IR_T_F64}, false, false},
    {"tandem_str_concat", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_str_concat_num_text", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_str_concat_text_num", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_str_cp_at", IR_T_F64, 2, {IR_T_I64, IR_T_F64}, false, false},
    {"tandem_str_cp_length", IR_T_F64, 1, {IR_T_I64}, false, false},
    {"tandem_str_cp_length_at", IR_T_F64, 3, {IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_str_eq", IR_T_I1, 2, {IR_T_I64, IR_T_I64}, false, false},
    {"tandem_str_freeze", IR_T_VOID, 1, {IR_T_I64}, false, false},
    {"tandem_str_from_value", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_str_materialize", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_str_method", IR_T_I64, 9, {IR_T_I32, IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64}, false, true},
    {"tandem_str_new", IR_T_I64, 2, {IR_T_PTR, IR_T_I64}, false, true},
    {"tandem_strict_eq", IR_T_I1, 2, {IR_T_I64, IR_T_I64}, false, false},
    {"tandem_sub", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_super_call", IR_T_VOID, 7, {IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I32, IR_T_PTR, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_truthy", IR_T_I1, 1, {IR_T_I64}, false, false},
    {"tandem_type_error", IR_T_VOID, 5, {IR_T_PTR, IR_T_I64, IR_T_I32, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_typeof", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_ushr", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_word_add", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_word_and", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_word_cmp", IR_T_I32, 2, {IR_T_I64, IR_T_I64}, false, false},
    {"tandem_word_div", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_word_eq", IR_T_I1, 2, {IR_T_I64, IR_T_I64}, false, false},
    {"tandem_word_from_number", IR_T_I64, 3, {IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_word_from_u64", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_word_mod", IR_T_I64, 4, {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_word_mul", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_word_not", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_word_or", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_word_shl", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_word_shr", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_word_sub", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_word_to_number", IR_T_F64, 5, {IR_T_I64, IR_T_I32, IR_T_I32, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_word_to_ptr", IR_T_I64, 3, {IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_word_to_value", IR_T_I64, 5, {IR_T_I64, IR_T_I32, IR_T_I32, IR_T_I32, IR_T_I32}, false, true},
    {"tandem_word_xor", IR_T_I64, 2, {IR_T_I64, IR_T_I64}, false, true},
    {"tandem_yield", IR_T_I64, 1, {IR_T_I64}, false, true},
    {"tandem_yield_star", IR_T_I64, 3, {IR_T_I64, IR_T_I32, IR_T_I32}, false, true},
};

#define RUNTIME_COUNT (sizeof(RUNTIME_CALLS) / sizeof(RUNTIME_CALLS[0]))

uint32_t x64_rt_count(void) { return (uint32_t)RUNTIME_COUNT; }

const X64RtSig *x64_rt_at(uint32_t index) {
    if (index >= RUNTIME_COUNT) return NULL;
    return &RUNTIME_CALLS[index];
}

const X64RtSig *x64_rt_find(const char *name) {
    if (!name) return NULL;
    uint32_t lo = 0, hi = (uint32_t)RUNTIME_COUNT;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        int c = strcmp(name, RUNTIME_CALLS[mid].name);
        if (c == 0) return &RUNTIME_CALLS[mid];
        if (c < 0) hi = mid;
        else lo = mid + 1;
    }
    return NULL;
}

bool x64_rt_is_runtime(const char *name) { return x64_rt_find(name) != NULL; }

// ---- argument classification ---------------------------------------------

static const char *const GP_ARG_REGS[6] = {"%rdi", "%rsi", "%rdx",
                                           "%rcx", "%r8",  "%r9"};
static const char *const FP_ARG_REGS[8] = {"%xmm0", "%xmm1", "%xmm2", "%xmm3",
                                           "%xmm4", "%xmm5", "%xmm6", "%xmm7"};

typedef enum { ARG_GPR, ARG_SSE, ARG_STACK } ArgClass;

typedef struct {
    ArgClass cls;
    uint8_t reg;       // register index within its class (unused for STACK)
    uint32_t stack_off; // offset from %rsp in the outgoing argument area
} ArgPlace;

// Which register class an IR type travels in: f64 in SSE, every integer and
// pointer type in a GPR.
static bool is_sse_arg(IrType t) { return t == IR_T_F64; }

// A call's declared type and the runtime table's type must agree on the
// register class (integer widths share the GPR class; f64 is its own); the ABI
// cares about the class, and the verifier already pins the exact width.
static bool same_abi_class(IrType a, IrType b) {
    if (a == IR_T_VOID || b == IR_T_VOID) return a == b;
    if (a == IR_T_F64 || b == IR_T_F64) return a == b;
    return true;
}

static bool validate_call(const X64RtSig *e, const IrInst *i, char *err,
                          size_t errcap) {
    uint32_t nargs = i->u.call.nargs;
    if (!e->variadic) {
        if (nargs != e->nparams) {
            if (err && errcap)
                snprintf(err, errcap,
                         "%s expects %u argument%s, the call passes %u", e->name,
                         (unsigned)e->nparams, e->nparams == 1 ? "" : "s",
                         (unsigned)nargs);
            return false;
        }
    } else if (nargs < e->nparams) {
        if (err && errcap)
            snprintf(err, errcap, "%s needs at least %u arguments, got %u",
                     e->name, (unsigned)e->nparams, (unsigned)nargs);
        return false;
    }

    const IrSig *sig = i->u.call.sig;
    if (!sig) return true; // the table supplies the whole signature
    if (sig->variadic != e->variadic) {
        if (err && errcap)
            snprintf(err, errcap, "%s is %svariadic in the runtime, declared %s",
                     e->name, e->variadic ? "" : "not ",
                     sig->variadic ? "variadic" : "fixed");
        return false;
    }
    if (!same_abi_class(sig->ret, e->ret)) {
        if (err && errcap)
            snprintf(err, errcap, "%s returns %s in the runtime, declared %s",
                     e->name, ir_type_name(e->ret), ir_type_name(sig->ret));
        return false;
    }
    uint32_t fixed = e->nparams;
    uint32_t declared = sig->nparams;
    if (!e->variadic && declared != fixed) {
        if (err && errcap)
            snprintf(err, errcap, "%s takes %u parameters, declared %u",
                     e->name, (unsigned)fixed, (unsigned)declared);
        return false;
    }
    if (e->variadic && declared > fixed) {
        if (err && errcap)
            snprintf(err, errcap,
                     "%s has %u fixed parameters, declared %u before ...",
                     e->name, (unsigned)fixed, (unsigned)declared);
        return false;
    }
    for (uint32_t k = 0; k < declared && k < fixed; k++) {
        if (!same_abi_class(sig->params[k], e->params[k])) {
            if (err && errcap)
                snprintf(err, errcap,
                         "%s argument %u is %s in the runtime, declared %s",
                         e->name, (unsigned)(k + 1), ir_type_name(e->params[k]),
                         ir_type_name(sig->params[k]));
            return false;
        }
    }
    return true;
}

// Fill `places` for the call's arguments, returning the number of outgoing
// argument bytes the stack area must reserve (already a multiple of 16) and
// the number of SSE registers used (the value %al carries for a variadic call).
static uint32_t classify_args(const X64Ctx *ctx, const X64RtSig *e,
                              const IrInst *i, ArgPlace *places,
                              uint32_t *stack_bytes_out, uint32_t *sse_count) {
    uint32_t gp = 0, fp = 0, stack_words = 0;
    for (uint32_t k = 0; k < i->u.call.nargs; k++) {
        IrType t = k < e->nparams ? e->params[k]
                                  : ir_val_type(ctx->fn, i->u.call.args[k]);
        ArgPlace *p = &places[k];
        memset(p, 0, sizeof *p);
        if (is_sse_arg(t)) {
            if (fp < 8) {
                p->cls = ARG_SSE;
                p->reg = (uint8_t)fp++;
            } else {
                p->cls = ARG_STACK;
                p->stack_off = stack_words++ * 8;
            }
        } else {
            if (gp < 6) {
                p->cls = ARG_GPR;
                p->reg = (uint8_t)gp++;
            } else {
                p->cls = ARG_STACK;
                p->stack_off = stack_words++ * 8;
            }
        }
    }
    uint32_t stack_bytes = stack_words * 8;
    uint32_t area = (stack_bytes + 15u) & ~15u;
    *stack_bytes_out = area;
    *sse_count = fp;
    return area;
}

// ---- the lowering entry point --------------------------------------------

bool x64_rt_lower_call(X64Ctx *ctx, const IrInst *i, char *err, size_t errcap) {
    if (!ctx || !i) return false;
    if (i->op != IR_CALL) return false; // calli is the closure unit's
    const char *name = i->u.call.callee;
    if (!name) return false;
    const X64RtSig *e = x64_rt_find(name);
    if (!e) {
        if (err && errcap && strncmp(name, "tandem_", 7) == 0)
            snprintf(err, errcap,
                     "unknown runtime function '%s': add its signature to "
                     "compiler/x64_rt.c",
                     name);
        return false;
    }
    if (!validate_call(e, i, err, errcap)) return false;

    uint32_t nargs = i->u.call.nargs;
    ArgPlace *places = nargs ? (ArgPlace *)calloc(nargs, sizeof(ArgPlace)) : NULL;
    if (nargs && !places) {
        if (err && errcap) snprintf(err, errcap, "out of memory");
        return false;
    }
    uint32_t area = 0, sse_used = 0;
    classify_args(ctx, e, i, places, &area, &sse_used);

    if (area) x64_line(ctx, "\tsubq $%u, %%rsp", area);

    // Stack arguments first: the outgoing area now sits at %rsp.
    for (uint32_t k = 0; k < nargs; k++) {
        if (places[k].cls != ARG_STACK) continue;
        x64_load_slot(ctx, i->u.call.args[k], "%rax");
        x64_line(ctx, "\tmovq %%rax, %u(%%rsp)", places[k].stack_off);
    }

    // Register arguments: integer/pointer in rdi..r9, f64 in xmm0..xmm7. An
    // f64 slot is moved through %rax with movq so the bit pattern is copied
    // unchanged (movsd would do the same load, but this needs no SSE opcode
    // for the integer path).
    for (uint32_t k = 0; k < nargs; k++) {
        if (places[k].cls == ARG_GPR) {
            x64_load_slot(ctx, i->u.call.args[k], GP_ARG_REGS[places[k].reg]);
        } else if (places[k].cls == ARG_SSE) {
            x64_load_slot(ctx, i->u.call.args[k], "%rax");
            x64_line(ctx, "\tmovq %%rax, %s", FP_ARG_REGS[places[k].reg]);
        }
    }

    const IrSig *sig = i->u.call.sig;
    if (e->variadic || (sig && sig->variadic))
        x64_line(ctx, "\tmovl $%u, %%eax", sse_used);

    x64_line(ctx, "\tcall %s", e->name);
    if (area) x64_line(ctx, "\taddq $%u, %%rsp", area);

    // Result handling. The System V ABI leaves the upper bits of a narrow
    // integer return undefined, so widen it to the 64-bit slot the frame-slot
    // backend compares with: bool zero-extended, C int sign-extended. The f64
    // result arrives in xmm0 and is stored here because x64.c's hook path
    // leaves the f64 spilling to the unit that lowered the call.
    switch (e->ret) {
        case IR_T_I1: x64_line(ctx, "\tmovzbq %%al, %%rax"); break;
        case IR_T_I8: x64_line(ctx, "\tmovsbq %%al, %%rax"); break;
        case IR_T_I16: x64_line(ctx, "\tmovswq %%ax, %%rax"); break;
        case IR_T_I32: x64_line(ctx, "\tmovslq %%eax, %%rax"); break;
        case IR_T_F64:
            if (i->id != IR_NOVAL) {
                x64_line(ctx, "\tmovq %%xmm0, %%rax");
                x64_store_slot(ctx, i->id, "%rax");
            }
            break;
        default: break; // i64/ptr already fill rax; void has no result
    }
    free(places);
    return true;
}

bool x64_rt_call_is_safepoint(const IrInst *i) {
    if (!i || (i->op != IR_CALL && i->op != IR_CALLI)) return false;
    if (i->u.call.flags & IR_CALL_SAFEPOINT) return true;
    if (i->op == IR_CALLI) return true; // unknown target
    const X64RtSig *e = x64_rt_find(i->u.call.callee);
    if (!e) return true; // a Tandem function may allocate
    return e->safepoint;
}
