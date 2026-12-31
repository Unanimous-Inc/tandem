// The generated C boundary for a C-ABI module built by the own backend.
//
// The Tandem side of the module is lowered by x64_lower_program and emitted by
// the own assembler. The C ABI surface still needs System V entry points whose
// shapes include 16-byte aggregates (tdm_str/tdm_slice) and C callback
// trampolines, so this unit writes a small C translation unit that converts
// C values through the runtime's cabi helpers and calls the module's own
// t_fn_* functions. The own backend then assembles its object and links the
// shared object with GNU ld.

#include "cabi_own.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "tandemc.h"

static const char *kind_type(CAbiKind k) {
    switch (k) {
        case CABIK_I8: return "int8_t";
        case CABIK_U8: return "uint8_t";
        case CABIK_I16: return "int16_t";
        case CABIK_U16: return "uint16_t";
        case CABIK_I32: return "int32_t";
        case CABIK_U32: return "uint32_t";
        case CABIK_I64: return "int64_t";
        case CABIK_U64: return "uint64_t";
        case CABIK_F64: return "double";
        case CABIK_BOOL: return "_Bool";
        case CABIK_CHAR: return "uint32_t";
        case CABIK_VOID: return "void";
        case CABIK_STRING: return "tdm_str";
        case CABIK_CSTRING: return "char *";
        case CABIK_PTR: return "void *";
        default: return "?";
    }
}

static const char *elem_name(CAbiKind k) {
    switch (k) {
        case CABIK_I8: return "i8";
        case CABIK_U8: return "u8";
        case CABIK_I16: return "i16";
        case CABIK_U16: return "u16";
        case CABIK_I32: return "i32";
        case CABIK_U32: return "u32";
        case CABIK_I64: return "i64";
        case CABIK_U64: return "u64";
        case CABIK_F64: return "f64";
        case CABIK_BOOL: return "bool";
        case CABIK_CHAR: return "char";
        default: return "?";
    }
}

static const char *param_type(CAbiSurface *s, CAbiExport *e, int p) {
    CAbiKind k = cabi_export_param(e, p);
    if (k == CABIK_CALLBACK)
        return str_fmt("tdm_%s_cb_%s_%d", cabi_surface_module(s), cabi_export_name(e), p);
    if (k == CABIK_SLICE)
        return str_fmt("tdm_%s_slice", elem_name(cabi_export_param_elem(e, p)));
    return kind_type(k);
}

static const char *ret_type(CAbiExport *e) {
    CAbiKind k = cabi_export_ret(e);
    if (k == CABIK_SLICE)
        return str_fmt("tdm_%s_slice", elem_name(cabi_export_ret_elem(e)));
    return kind_type(k);
}

static void emit_arg_to_value(Buf *out, CAbiSurface *s, CAbiExport *e, int p,
                              const char *src, const char *dst) {
    CAbiKind k = cabi_export_param(e, p);
    if (k == CABIK_CALLBACK) {
        CAbiCallSig *cs = cabi_export_param_cb(e, p);
        buf_printf(out,
                   "  uint64_t %s = tandem_cabi_callback_new((void *)(uintptr_t)"
                   "&tdm_cb_%s_%d, %d, (void *)(uintptr_t)%s);\n",
                   dst, cabi_export_symbol(e), p, cs ? cs->nparams : 0, src);
        return;
    }
    switch (k) {
        case CABIK_I8: case CABIK_I16: case CABIK_I32: case CABIK_I64:
            buf_printf(out, "  uint64_t %s = tandem_cabi_value_from_i64((int64_t)%s);\n",
                       dst, src);
            break;
        case CABIK_U8: case CABIK_U16: case CABIK_U32: case CABIK_U64:
            buf_printf(out, "  uint64_t %s = tandem_cabi_value_from_u64((uint64_t)%s);\n",
                       dst, src);
            break;
        case CABIK_F64:
            buf_printf(out, "  uint64_t %s = tandem_cabi_value_from_f64(%s);\n", dst, src);
            break;
        case CABIK_BOOL:
            buf_printf(out, "  uint64_t %s = tandem_cabi_value_from_bool(%s ? 1 : 0);\n",
                       dst, src);
            break;
        case CABIK_CHAR:
            buf_printf(out, "  uint64_t %s = tandem_cabi_value_from_char(%s);\n", dst, src);
            break;
        case CABIK_STRING:
            buf_printf(out,
                       "  uint64_t %s = tandem_cabi_str_from_c(%s.ptr, (uint64_t)%s.len);\n",
                       dst, src, src);
            break;
        case CABIK_CSTRING:
            buf_printf(out, "  uint64_t %s = tandem_cabi_value_from_cstring((void *)%s);\n",
                       dst, src);
            break;
        case CABIK_PTR:
            buf_printf(out, "  uint64_t %s = tandem_cabi_value_from_ptr((void *)%s);\n",
                       dst, src);
            break;
        case CABIK_SLICE:
            buf_printf(out,
                       "  uint64_t %s = tandem_cabi_slice_to_array(%s.ptr, "
                       "(uint64_t)%s.len, %d);\n",
                       dst, src, src, (int)cabi_export_param_elem(e, p));
            break;
        default:
            buf_printf(out, "  uint64_t %s = 0;\n", dst);
            break;
    }
    (void)s;
}

static void emit_return_value(Buf *out, CAbiExport *e, const char *r) {
    CAbiKind k = cabi_export_ret(e);
    switch (k) {
        case CABIK_I8: case CABIK_I16: case CABIK_I32: case CABIK_I64:
            buf_printf(out, "  return (%s)tandem_cabi_i64_from_value(%s);\n", kind_type(k), r);
            break;
        case CABIK_U8: case CABIK_U16: case CABIK_U32: case CABIK_U64:
            buf_printf(out, "  return (%s)tandem_cabi_u64_from_value(%s);\n", kind_type(k), r);
            break;
        case CABIK_F64:
            buf_printf(out, "  return tandem_cabi_f64_from_value(%s);\n", r);
            break;
        case CABIK_BOOL:
            buf_printf(out, "  return tandem_cabi_bool_from_value(%s) ? 1 : 0;\n", r);
            break;
        case CABIK_CHAR:
            buf_printf(out, "  return tandem_cabi_char_from_value(%s);\n", r);
            break;
        case CABIK_STRING:
            buf_printf(out,
                       "  { const char *p_ = NULL; uint64_t l_ = 0;\n"
                       "    tandem_cabi_str_to_c(%s, &p_, &l_);\n"
                       "    return (tdm_str){ p_, (size_t)l_ }; }\n",
                       r);
            break;
        case CABIK_CSTRING:
            buf_printf(out, "  return (char *)tandem_cabi_cstring_from_value(%s);\n", r);
            break;
        case CABIK_PTR:
            buf_printf(out, "  return tandem_cabi_ptr_from_value(%s);\n", r);
            break;
        case CABIK_SLICE:
            buf_printf(out,
                       "  { const void *p_ = NULL; uint64_t l_ = 0;\n"
                       "    tandem_cabi_array_to_slice(%s, %d, &p_, &l_);\n"
                       "    return (tdm_%s_slice){ p_, (size_t)l_ }; }\n",
                       r, (int)cabi_export_ret_elem(e), elem_name(cabi_export_ret_elem(e)));
            break;
        case CABIK_VOID:
            buf_str(out, "  return;\n");
            break;
        default:
            buf_str(out, "  return;\n");
            break;
    }
}

static void emit_zero_return(Buf *out, CAbiExport *e) {
    CAbiKind k = cabi_export_ret(e);
    if (k == CABIK_VOID) {
        buf_str(out, "  return;\n");
    } else if (k == CABIK_STRING) {
        buf_str(out, "  return (tdm_str){ NULL, 0 };\n");
    } else if (k == CABIK_SLICE) {
        buf_printf(out, "  return (tdm_%s_slice){ NULL, 0 };\n",
                   elem_name(cabi_export_ret_elem(e)));
    } else if (k == CABIK_CSTRING || k == CABIK_PTR) {
        buf_str(out, "  return NULL;\n");
    } else {
        buf_str(out, "  return 0;\n");
    }
}

static void emit_trampoline(Buf *out, CAbiSurface *s, CAbiExport *e, int p) {
    CAbiCallSig *cs = cabi_export_param_cb(e, p);
    if (!cs) return;
    buf_printf(out,
               "static uint64_t tdm_cb_%s_%d(uint64_t self, uint32_t argc, uint64_t a0, "
               "uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {\n"
               "  (void)argc;\n"
               "  tdm_%s_cb_%s_%d fn = (tdm_%s_cb_%s_%d)(uintptr_t)"
               "tandem_cabi_callback_target(self);\n"
               "  if (!fn) { tandem_cabi_callback_expired(); return "
               "(uint64_t)TDM_V_UNDEF; }\n",
               cabi_export_symbol(e), p, cabi_surface_module(s), cabi_export_name(e), p,
               cabi_surface_module(s), cabi_export_name(e), p);
    for (int i = 0; i < cs->nparams; i++) {
        CAbiKind k = cs->params[i];
        const char *src = str_fmt("a%d", i);
        switch (k) {
            case CABIK_I8: case CABIK_I16: case CABIK_I32: case CABIK_I64:
                buf_printf(out, "  %s c%d = (%s)tandem_cabi_i64_from_value(%s);\n",
                           kind_type(k), i, kind_type(k), src);
                break;
            case CABIK_U8: case CABIK_U16: case CABIK_U32: case CABIK_U64:
                buf_printf(out, "  %s c%d = (%s)tandem_cabi_u64_from_value(%s);\n",
                           kind_type(k), i, kind_type(k), src);
                break;
            case CABIK_F64:
                buf_printf(out, "  double c%d = tandem_cabi_f64_from_value(%s);\n", i, src);
                break;
            case CABIK_BOOL:
                buf_printf(out, "  _Bool c%d = tandem_cabi_bool_from_value(%s) ? 1 : 0;\n", i,
                           src);
                break;
            case CABIK_CHAR:
                buf_printf(out, "  uint32_t c%d = tandem_cabi_char_from_value(%s);\n", i, src);
                break;
            case CABIK_STRING:
                buf_printf(out,
                           "  const char *p%d = NULL; uint64_t l%d = 0;\n"
                           "  tandem_cabi_str_from_value(%s, &p%d, &l%d);\n"
                           "  tdm_str c%d = { p%d, (size_t)l%d };\n",
                           i, i, src, i, i, i, i, i);
                break;
            case CABIK_CSTRING:
                buf_printf(out, "  char *c%d = (char *)tandem_cabi_cstring_from_value(%s);\n",
                           i, src);
                break;
            case CABIK_PTR:
                buf_printf(out, "  void *c%d = tandem_cabi_ptr_from_value(%s);\n", i, src);
                break;
            default:
                buf_printf(out, "  uint64_t c%d = 0;\n", i);
                break;
        }
    }
    buf_printf(out, "  ");
    if (cs->ret != CABIK_VOID) buf_printf(out, "%s r = ", kind_type(cs->ret));
    buf_printf(out, "fn(");
    for (int i = 0; i < cs->nparams; i++) {
        if (i) buf_str(out, ", ");
        buf_printf(out, "c%d", i);
    }
    buf_str(out, ");\n");
    if (cs->ret == CABIK_VOID) {
        buf_str(out, "  return (uint64_t)TDM_V_UNDEF;\n");
    } else {
        switch (cs->ret) {
            case CABIK_I8: case CABIK_I16: case CABIK_I32: case CABIK_I64:
                buf_str(out, "  return tandem_cabi_value_from_i64((int64_t)r);\n");
                break;
            case CABIK_U8: case CABIK_U16: case CABIK_U32: case CABIK_U64:
                buf_str(out, "  return tandem_cabi_value_from_u64((uint64_t)r);\n");
                break;
            case CABIK_F64:
                buf_str(out, "  return tandem_cabi_value_from_f64(r);\n");
                break;
            case CABIK_BOOL:
                buf_str(out, "  return tandem_cabi_value_from_bool(r ? 1 : 0);\n");
                break;
            case CABIK_CHAR:
                buf_str(out, "  return tandem_cabi_value_from_char(r);\n");
                break;
            case CABIK_STRING:
                buf_str(out,
                        "  return tandem_cabi_str_from_c(r.ptr, (uint64_t)r.len);\n");
                break;
            case CABIK_CSTRING:
                buf_str(out, "  return tandem_cabi_value_from_cstring((void *)r);\n");
                break;
            case CABIK_PTR:
                buf_str(out, "  return tandem_cabi_value_from_ptr(r);\n");
                break;
            default:
                buf_str(out, "  return (uint64_t)TDM_V_UNDEF;\n");
                break;
        }
    }
    buf_str(out, "}\n\n");
}

static void emit_c_string(Buf *out, const char *s) {
    buf_char(out, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p >= 32 && *p < 127 && *p != '"' && *p != '\\' && *p != '?') {
            buf_char(out, (char)*p);
        } else {
            buf_printf(out, "\\%03o", (unsigned)*p);
        }
    }
    buf_char(out, '"');
}

void cabi_own_generate_shim(CAbiSurface *s, const char *header_include, Buf *out) {
    buf_str(out,
            "#include <stddef.h>\n#include <stdint.h>\n\n"
            "#include \"");
    buf_str(out, header_include);
    buf_str(out,
            "\"\n\n"
            "#define TDM_V_UNDEF ((uint64_t)0x7FF9000000000003ULL)\n"
            "extern int tandem_exception_flag;\n"
            "extern void tandem_cabi_boot(void);\n"
            "extern void tandem_cabi_clear_error(void);\n"
            "extern void tandem_cabi_record_error(void);\n"
            "extern const char *tandem_cabi_last_error_tls(void);\n"
            "extern void tandem_cabi_free_ptr(void *p);\n"
            "extern uint64_t tandem_cabi_value_from_i64(int64_t x);\n"
            "extern uint64_t tandem_cabi_value_from_u64(uint64_t x);\n"
            "extern uint64_t tandem_cabi_value_from_f64(double d);\n"
            "extern uint64_t tandem_cabi_value_from_bool(int b);\n"
            "extern uint64_t tandem_cabi_value_from_char(uint32_t cp);\n"
            "extern uint64_t tandem_cabi_value_from_cstring(void *p);\n"
            "extern uint64_t tandem_cabi_value_from_ptr(void *p);\n"
            "extern uint64_t tandem_cabi_str_from_c(const char *p, uint64_t len);\n"
            "extern uint64_t tandem_cabi_slice_to_array(const void *p, uint64_t len, int kind);\n"
            "extern int64_t tandem_cabi_i64_from_value(uint64_t v);\n"
            "extern uint64_t tandem_cabi_u64_from_value(uint64_t v);\n"
            "extern double tandem_cabi_f64_from_value(uint64_t v);\n"
            "extern int tandem_cabi_bool_from_value(uint64_t v);\n"
            "extern uint32_t tandem_cabi_char_from_value(uint64_t v);\n"
            "extern void tandem_cabi_str_from_value(uint64_t v, const char **p, uint64_t *l);\n"
            "extern void tandem_cabi_str_to_c(uint64_t v, const char **p, uint64_t *l);\n"
            "extern void tandem_cabi_array_to_slice(uint64_t v, int kind, const void **p, "
            "uint64_t *l);\n"
            "extern void *tandem_cabi_cstring_from_value(uint64_t v);\n"
            "extern void *tandem_cabi_ptr_from_value(uint64_t v);\n"
            "extern uint64_t tandem_cabi_callback_new(void *tramp, int nparams, void *fnptr);\n"
            "extern void *tandem_cabi_callback_target(uint64_t self);\n"
            "extern void tandem_cabi_callback_release(uint64_t self);\n"
            "extern void tandem_cabi_callback_expired(void);\n"
            "extern void tandem_cabi_null_callback(const char *name);\n"
            "extern uint64_t tandem_entry(uint64_t self, uint32_t argc, uint64_t a0, uint64_t a1, "
            "uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5);\n\n");

    const char *mod = cabi_surface_module(s);
    buf_printf(out,
               "static uint64_t tdm_loaded = 0;\n"
               "static void tdm_%s_boot(void) {\n"
               "  if (tdm_loaded) return;\n"
               "  tdm_loaded = 1;\n"
               "  tandem_entry(TDM_V_UNDEF, 0, TDM_V_UNDEF, TDM_V_UNDEF, TDM_V_UNDEF, "
               "TDM_V_UNDEF, TDM_V_UNDEF, TDM_V_UNDEF);\n"
               "}\n\n",
               mod);

    for (int i = 0; i < cabi_surface_len(s); i++) {
        CAbiExport *e = cabi_surface_at(s, i);
        FnNode *target = cabi_export_fn(e);
        int np = cabi_export_nparams(e);
        buf_printf(out, "extern uint64_t t_fn_%d(", target && target->info ? target->info->id
                                                                           : -1);
        if (np == 0) buf_str(out, "void");
        for (int p = 0; p < np; p++) {
            if (p) buf_str(out, ", ");
            buf_str(out, "uint64_t");
        }
        buf_str(out, ");\n");
        for (int p = 0; p < np; p++)
            if (cabi_export_param(e, p) == CABIK_CALLBACK) emit_trampoline(out, s, e, p);
    }
    buf_str(out, "\n");

    for (int i = 0; i < cabi_surface_len(s); i++) {
        CAbiExport *e = cabi_surface_at(s, i);
        FnNode *target = cabi_export_fn(e);
        int np = cabi_export_nparams(e);
        buf_printf(out, "__attribute__((visibility(\"default\"))) %s %s(", ret_type(e),
                   cabi_export_symbol(e));
        for (int p = 0; p < np; p++) {
            if (p) buf_str(out, ", ");
            buf_printf(out, "%s a%d", param_type(s, e, p), p);
        }
        if (np == 0) buf_str(out, "void");
        buf_str(out, ") {\n  tandem_cabi_boot();\n  tandem_cabi_clear_error();\n");
        buf_printf(out, "  tdm_%s_boot();\n", mod);
        buf_str(out, "  if (tandem_exception_flag) { tandem_cabi_record_error();\n");
        emit_zero_return(out, e);
        buf_str(out, "  }\n");
        for (int p = 0; p < np; p++) {
            if (cabi_export_param(e, p) != CABIK_CALLBACK) continue;
            const char *pname =
                target && p < target->params.len ? target->params.data[p]->name : "callback";
            buf_printf(out,
                       "  if (!a%d) { tandem_cabi_null_callback(\"%s\");\n", p, pname);
            emit_zero_return(out, e);
            buf_str(out, "  }\n");
        }
        for (int p = 0; p < np; p++) {
            char src[16], dst[16];
            snprintf(src, sizeof src, "a%d", p);
            snprintf(dst, sizeof dst, "v%d", p);
            emit_arg_to_value(out, s, e, p, src, dst);
        }
        buf_printf(out, "  uint64_t r_ = t_fn_%d(",
                   target && target->info ? target->info->id : -1);
        for (int p = 0; p < np; p++) {
            if (p) buf_str(out, ", ");
            buf_printf(out, "v%d", p);
        }
        buf_str(out, ");\n");
        for (int p = 0; p < np; p++)
            if (cabi_export_param(e, p) == CABIK_CALLBACK)
                buf_printf(out, "  tandem_cabi_callback_release(v%d);\n", p);
        buf_str(out, "  if (tandem_exception_flag) { tandem_cabi_record_error();\n");
        emit_zero_return(out, e);
        buf_str(out, "  }\n");
        emit_return_value(out, e, "r_");
        buf_str(out, "}\n\n");
    }

    buf_printf(out,
               "__attribute__((visibility(\"default\"))) int tdm_%s_init(void) {\n"
               "  tandem_cabi_clear_error();\n"
               "  tandem_cabi_boot();\n"
               "  tdm_%s_boot();\n"
               "  if (tandem_exception_flag) { tandem_cabi_record_error(); return 1; }\n"
               "  return 0;\n}\n\n",
               mod, mod);
    buf_printf(out,
               "__attribute__((visibility(\"default\"))) void tdm_%s_free(void *p) {\n"
               "  tandem_cabi_free_ptr(p);\n}\n\n",
               mod);
    buf_printf(out,
               "__attribute__((visibility(\"default\"))) void tdm_%s_free_str(tdm_str s) {\n"
               "  if (s.ptr) tandem_cabi_free_ptr((void *)s.ptr);\n}\n\n",
               mod);
    buf_printf(out,
               "__attribute__((visibility(\"default\"))) void tdm_%s_free_array(tdm_slice s) "
               "{\n"
               "  if (s.ptr) tandem_cabi_free_ptr((void *)s.ptr);\n}\n\n",
               mod);
    buf_printf(out,
               "__attribute__((visibility(\"default\"))) const char *tdm_%s_last_error(void) "
               "{\n"
               "  return tandem_cabi_last_error_tls();\n}\n\n",
               mod);

    Buf man;
    buf_init(&man);
    cabi_surface_manifest(s, &man);
    buf_str(out, "__attribute__((visibility(\"default\"))) const char tdm_manifest[] = {");
    for (size_t i = 0; i <= man.len; i++) {
        if (i) buf_str(out, ", ");
        buf_printf(out, "%u", i < man.len ? (unsigned)(unsigned char)man.data[i] : 0u);
    }
    buf_str(out, "};\n");
    free(man.data);
}

// ---- the host side of an extern module -----------------------------------
//
// The own backend cannot call the C ABI directly: its IR has scalar values and
// one return register, while a declared module may return a 16-byte tdm_str or
// tdm_slice and take one by value. For every declared function this emits a C
// wrapper that opens the module once, converts Tandem values to the C shape,
// calls through the typed function pointer, converts the answer back and raises
// the module's last error as a Tandem exception. The lowered call site is then
// an ordinary one-register runtime helper call.

static const char *host_type(CAbiKind k) {
    if (k == CABIK_SLICE) return "tdm_slice";
    if (k == CABIK_CALLBACK) return "void *";
    return kind_type(k);
}

static void host_arg_to_c(Buf *out, CAbiKind k, CAbiKind elem, const char *src, int i) {
    switch (k) {
        case CABIK_I8: case CABIK_I16: case CABIK_I32: case CABIK_I64:
            buf_printf(out, "  %s c%d = (%s)tandem_cabi_i64_from_value(%s);\n",
                       kind_type(k), i, kind_type(k), src);
            break;
        case CABIK_U8: case CABIK_U16: case CABIK_U32: case CABIK_U64:
            buf_printf(out, "  %s c%d = (%s)tandem_cabi_u64_from_value(%s);\n",
                       kind_type(k), i, kind_type(k), src);
            break;
        case CABIK_F64:
            buf_printf(out, "  double c%d = tandem_cabi_f64_from_value(%s);\n", i, src);
            break;
        case CABIK_BOOL:
            buf_printf(out, "  _Bool c%d = tandem_cabi_bool_from_value(%s) ? 1 : 0;\n", i, src);
            break;
        case CABIK_CHAR:
            buf_printf(out, "  uint32_t c%d = tandem_cabi_char_from_value(%s);\n", i, src);
            break;
        case CABIK_STRING:
            buf_printf(out,
                       "  const char *p%d = NULL; uint64_t l%d = 0;\n"
                       "  tandem_cabi_str_from_value(%s, &p%d, &l%d);\n"
                       "  tdm_str c%d = { p%d, (size_t)l%d };\n",
                       i, i, src, i, i, i, i, i);
            break;
        case CABIK_CSTRING:
            buf_printf(out, "  char *c%d = (char *)tandem_cabi_cstring_from_value(%s);\n", i,
                       src);
            break;
        case CABIK_PTR:
            buf_printf(out, "  void *c%d = tandem_cabi_ptr_from_value(%s);\n", i, src);
            break;
        case CABIK_SLICE:
            buf_printf(out,
                       "  const void *p%d = NULL; uint64_t l%d = 0;\n"
                       "  tandem_cabi_array_to_slice(%s, %d, &p%d, &l%d);\n"
                       "  tdm_slice c%d = { p%d, (size_t)l%d };\n",
                       i, i, src, (int)elem, i, i, i, i, i);
            break;
        default:
            buf_printf(out, "  uint64_t c%d = 0;\n", i);
            break;
    }
}

static void host_result_to_value(Buf *out, CAbiKind k, CAbiKind elem, const char *r) {
    switch (k) {
        case CABIK_VOID:
            buf_str(out, "  return (uint64_t)TDM_V_UNDEF;\n");
            break;
        case CABIK_I8: case CABIK_I16: case CABIK_I32: case CABIK_I64:
            buf_printf(out, "  return tandem_cabi_value_from_i64((int64_t)%s);\n", r);
            break;
        case CABIK_U8: case CABIK_U16: case CABIK_U32: case CABIK_U64:
            buf_printf(out, "  return tandem_cabi_value_from_u64((uint64_t)%s);\n", r);
            break;
        case CABIK_F64:
            buf_printf(out, "  return tandem_cabi_value_from_f64(%s);\n", r);
            break;
        case CABIK_BOOL:
            buf_printf(out, "  return tandem_cabi_value_from_bool(%s ? 1 : 0);\n", r);
            break;
        case CABIK_CHAR:
            buf_printf(out, "  return tandem_cabi_value_from_char(%s);\n", r);
            break;
        case CABIK_STRING:
            buf_printf(out,
                       "  uint64_t out_ = tandem_cabi_str_from_c(%s.ptr, "
                       "(uint64_t)%s.len);\n"
                       "  tandem_cabi_free_str(h, %s.ptr, (uint64_t)%s.len);\n"
                       "  return out_;\n",
                       r, r, r, r);
            break;
        case CABIK_SLICE:
            buf_printf(out,
                       "  uint64_t out_ = tandem_cabi_slice_to_array(%s.ptr, "
                       "(uint64_t)%s.len, %d);\n"
                       "  tandem_cabi_free_array(h, %s.ptr, (uint64_t)%s.len);\n"
                       "  return out_;\n",
                       r, r, (int)elem, r, r);
            break;
        case CABIK_CSTRING:
            buf_printf(out, "  return tandem_cabi_value_from_cstring((void *)%s);\n", r);
            break;
        case CABIK_PTR:
            buf_printf(out, "  return tandem_cabi_value_from_ptr(%s);\n", r);
            break;
        default:
            buf_str(out, "  return (uint64_t)TDM_V_UNDEF;\n");
            break;
    }
}

bool cabi_own_generate_host_shim(Analyzed *a, Buf *out) {
    bool any = false;
    for (int mi = 0; mi < a->prog->modules.len; mi++) {
        Module *m = a->prog->modules.data[mi];
        for (int bi = 0; bi < m->body.len; bi++) {
            Node *st = m->body.data[bi];
            if (st->kind != N_EXTERN_MODULE || !st->as.externModule.mod) continue;
            ExternModule *em = st->as.externModule.mod;
            if (!any) {
                buf_str(out,
                        "#include <stddef.h>\n#include <stdint.h>\n#include <stdlib.h>\n\n"
                        "typedef struct { const char *ptr; size_t len; } tdm_str;\n"
                        "typedef struct { const void *ptr; size_t len; } tdm_slice;\n"
                        "#define TDM_V_UNDEF ((uint64_t)0x7FF9000000000003ULL)\n"
                        "extern void *tandem_cabi_open(const char *spec, int n, "
                        "const char *const *names, const char *const *sigs);\n"
                        "extern void *tandem_cabi_sym(void *h, const char *name);\n"
                        "extern void tandem_cabi_raise_if_error(void *h);\n"
                        "extern void tandem_cabi_free_str(void *h, const char *p, uint64_t l);\n"
                        "extern void tandem_cabi_free_array(void *h, const void *p, uint64_t l);\n"
                        "extern uint64_t tandem_cabi_value_from_i64(int64_t x);\n"
                        "extern uint64_t tandem_cabi_value_from_u64(uint64_t x);\n"
                        "extern uint64_t tandem_cabi_value_from_f64(double d);\n"
                        "extern uint64_t tandem_cabi_value_from_bool(int b);\n"
                        "extern uint64_t tandem_cabi_value_from_char(uint32_t cp);\n"
                        "extern uint64_t tandem_cabi_value_from_cstring(void *p);\n"
                        "extern uint64_t tandem_cabi_value_from_ptr(void *p);\n"
                        "extern uint64_t tandem_cabi_str_from_c(const char *p, uint64_t l);\n"
                        "extern uint64_t tandem_cabi_slice_to_array(const void *p, uint64_t l, "
                        "int kind);\n"
                        "extern int64_t tandem_cabi_i64_from_value(uint64_t v);\n"
                        "extern uint64_t tandem_cabi_u64_from_value(uint64_t v);\n"
                        "extern double tandem_cabi_f64_from_value(uint64_t v);\n"
                        "extern int tandem_cabi_bool_from_value(uint64_t v);\n"
                        "extern uint32_t tandem_cabi_char_from_value(uint64_t v);\n"
                        "extern void tandem_cabi_str_from_value(uint64_t v, const char **p, "
                        "uint64_t *l);\n"
                        "extern void tandem_cabi_array_to_slice(uint64_t v, int kind, "
                        "const void **p, uint64_t *l);\n"
                        "extern void *tandem_cabi_cstring_from_value(uint64_t v);\n"
                        "extern void *tandem_cabi_ptr_from_value(uint64_t v);\n\n");
                any = true;
            }
            buf_printf(out, "static void *own_cabi_mod_%d = NULL;\n", em->id);
            buf_printf(out, "static const char *const own_cabi_names_%d[] = {", em->id);
            for (int j = 0; j < em->nfns; j++) {
                if (j) buf_str(out, ", ");
                emit_c_string(out, em->fns[j]->name);
            }
            buf_str(out, "};\n");
            buf_printf(out, "static const char *const own_cabi_sigs_%d[] = {", em->id);
            for (int j = 0; j < em->nfns; j++) {
                if (j) buf_str(out, ", ");
                char *sig = cabi_fn_sig(em->fns[j]);
                emit_c_string(out, sig ? sig : "");
                free(sig);
            }
            buf_str(out, "};\n");
            for (int j = 0; j < em->nfns; j++) {
                FnNode *fn = em->fns[j];
                int np = fn->params.len;
                if (np > 6) np = 6;
                CAbiKind rk = CABIK_VOID;
                CAbiKind relem = CABIK_VOID;
                if (fn->ret) rk = (CAbiKind)cabi_kind_ann(fn->ret, &relem);
                buf_printf(out, "static void *own_cabi_fn_%d_%d = NULL;\n", em->id, j);
                buf_printf(out, "uint64_t own_cabi_call_%d_%d(uint64_t a0, uint64_t a1, "
                                "uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {\n",
                           em->id, j);
                buf_printf(out, "  if (!own_cabi_mod_%d) {\n", em->id);
                buf_str(out, "    void *h0 = tandem_cabi_open(");
                emit_c_string(out, em->path ? em->path : "");
                buf_printf(out, ", %d, own_cabi_names_%d, own_cabi_sigs_%d);\n",
                           em->nfns, em->id, em->id);
                buf_printf(out,
                           "    if (!h0) return (uint64_t)TDM_V_UNDEF;\n"
                           "    own_cabi_mod_%d = h0;\n  }\n"
                           "  void *h = own_cabi_mod_%d;\n",
                           em->id, em->id);
                buf_printf(out, "  if (!own_cabi_fn_%d_%d) {\n", em->id, j);
                buf_printf(out, "    void *f0 = tandem_cabi_sym(h, ");
                emit_c_string(out, fn->name);
                buf_str(out, ");\n");
                buf_printf(out,
                           "    if (!f0) return (uint64_t)TDM_V_UNDEF;\n"
                           "    own_cabi_fn_%d_%d = f0;\n  }\n",
                           em->id, j);
                for (int p = 0; p < np; p++) {
                    CAbiKind elem = CABIK_VOID;
                    CAbiKind k = (CAbiKind)cabi_kind_ann(fn->params.data[p]->ann, &elem);
                    char src[16];
                    snprintf(src, sizeof src, "a%d", p);
                    host_arg_to_c(out, k, elem, src, p);
                }
                buf_printf(out, "  typedef %s (*own_cabi_ft_%d_%d)(", host_type(rk), em->id,
                           j);
                if (np == 0) buf_str(out, "void");
                for (int p = 0; p < np; p++) {
                    if (p) buf_str(out, ", ");
                    CAbiKind elem = CABIK_VOID;
                    CAbiKind k = (CAbiKind)cabi_kind_ann(fn->params.data[p]->ann, &elem);
                    buf_str(out, host_type(k));
                }
                buf_str(out, ");\n");
                buf_printf(out, "  own_cabi_ft_%d_%d f = (own_cabi_ft_%d_%d)"
                                "own_cabi_fn_%d_%d;\n",
                           em->id, j, em->id, j, em->id, j);
                if (rk == CABIK_VOID) {
                    buf_str(out, "  f(");
                } else {
                    buf_printf(out, "  %s r = f(", host_type(rk));
                }
                for (int p = 0; p < np; p++) {
                    if (p) buf_str(out, ", ");
                    buf_printf(out, "c%d", p);
                }
                buf_str(out, ");\n");
                buf_str(out, "  tandem_cabi_raise_if_error(h);\n");
                host_result_to_value(out, rk, relem, "r");
                buf_str(out, "}\n\n");
            }
        }
    }
    return any;
}
