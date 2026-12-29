// String, array and collection lowering for the own x86-64 backend
// (docs/without-llvm.md §2-§3).
//
// Each entry in x64_strcol.h is an intrinsic call the AST lowering emits when
// it needs a Tandem string, array, Map or Set operation. This unit lowers the
// call to an inline fast path when the value has the shape the fast path is
// written for, and falls back to the runtime entry point the existing backend
// uses for every other shape. The fast paths mirror compiler/irgen.c exactly:
// - string charCodeAt is the ASCII byte load from emit_str_charcode, with the
//   code-point read and the method switch as its fallbacks;
// - array get/set is the typed-index guard (0 <= i < length, whole number),
//   with tandem_index_get/set as its fallback;
// - array push is the spare-capacity store, with tandem_array_push as its
//   fallback and tandem_array_note_write keeping the payload flags honest;
// - string length reads the header's ASCII fast path and tandem_str_cp_length
//   otherwise;
// - Map and Set operations call the direct runtime entry points, which run
//   the same natives the class methods do.
//
// The runtime keeps all tagged values in i64 slots: a pointer is tagged
// 0x7FFA in its top 16 bits, an inline short string 0x7FFB/0x7FFC, an integer
// 0x7FFD, and doubles are their raw bits.

#include "x64_strcol.h"

#if defined(__has_include)
#if __has_include("x64.h")
#define TANDEM_HAVE_X64 1
#endif
#endif

#ifndef TANDEM_HAVE_X64

// The x64 backend unit has not landed in this tree yet; the file stays a valid
// translation unit so the wildcard compiler build is green until it does.
int x64_strcol_placeholder;

#else

#include "x64.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// Local emission helpers. Keeping them in this unit means its object file can
// be compiled and linked on its own, before the x64 core unit's definitions
// of the same helpers exist; the output is the same GAS text into ctx->out.
static void sc_line(X64Ctx *ctx, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(ctx->out, fmt, ap);
    va_end(ap);
    buf_str(ctx->out, "\n");
}
static int64_t sc_slot(const X64Ctx *ctx, IrVal v) {
    if (v == IR_NOVAL || v >= ctx->nslots) return 0;
    return ctx->slot[v];
}
static void sc_load_slot(X64Ctx *ctx, IrVal v, const char *reg) {
    sc_line(ctx, "\tmovq %lld(%%rbp), %s", (long long)sc_slot(ctx, v), reg);
}
static void sc_store_slot(X64Ctx *ctx, IrVal v, const char *reg) {
    sc_line(ctx, "\tmovq %s, %lld(%%rbp)", reg, (long long)sc_slot(ctx, v));
}
static int sc_new_label(X64Ctx *ctx) { return ctx->label_seq++; }

#define x64_line sc_line
#define x64_slot sc_slot
#define x64_load_slot sc_load_slot
#define x64_store_slot sc_store_slot
#define x64_new_label sc_new_label

// runtime/layout.h and runtime/tandem.h numbers the lowering depends on.
#define SC_TAG_PTR 0x7FFAULL
#define SC_TAG_SSTR 0x7FFBULL
#define SC_TAG_SSTR6 0x7FFCULL
#define SC_TAG_INT 0x7FFDULL
#define SC_TAG_RUN_BASE 0x7FF9ULL
#define SC_TAG_RUN_END 0x7FFDULL
#define SC_MASK48 0x0000FFFFFFFFFFFFULL
#define SC_V_UNDEF 0x7FF9000000000003ULL
#define SC_SSTR_ASCII_BIT 0x0000010000000000ULL

#define SC_OFF_STR_LEN 8
#define SC_OFF_STR_CAP 12
#define SC_OFF_STR_DATA 32
#define SC_STR_ASCII 0x40000000u
#define SC_OFF_ARR_LEN 8
#define SC_OFF_ARR_CAP 12
#define SC_OFF_ARR_DATA 16

#define SC_T_STR 1
#define SC_T_ARR 2

// compiler/builtins.h CG_M_STR_CHARCODE, which must match runtime/hostmethods.h.
#define SC_M_STR_CHARCODE 11

// A label local to this function. x64_new_label's counter restarts from zero
// in every function, so the sanitised function name keeps two functions from
// sharing a .L symbol.
static void sc_label(const X64Ctx *ctx, int n, char *buf, size_t cap) {
    char pfx[72];
    size_t j = 0;
    const char *src = ctx->fn && ctx->fn->name ? ctx->fn->name : "fn";
    for (size_t k = 0; src[k] && j + 1 < sizeof pfx; k++) {
        char c = src[k];
        pfx[j++] = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_')
                       ? c
                       : '_';
    }
    pfx[j] = 0;
    snprintf(buf, cap, ".Lstrcol_%s_%d", pfx, n);
}

static uint32_t sc_nargs(const IrInst *i) { return i->u.call.nargs; }

// Store an integer/pointer result from %rax into the instruction's slot.
static void sc_store_i64(X64Ctx *ctx, const IrInst *i, const char *reg) {
    if (i->id == IR_NOVAL) return;
    x64_store_slot(ctx, i->id, reg);
}

// Store an f64 result from %xmm0 into the instruction's slot as its bit
// pattern, which is how the frame-slot backend keeps f64 values.
static void sc_store_f64(X64Ctx *ctx, const IrInst *i) {
    if (i->id == IR_NOVAL) return;
    x64_line(ctx, "\tmovq %%xmm0, %%rax");
    x64_store_slot(ctx, i->id, "%rax");
}

// ---- strings --------------------------------------------------------------

// __tandem_str_length(s): code-point length. ASCII heap strings and five-byte
// short strings answer from the header; everything else asks the runtime so a
// non-ASCII string counts code points instead of bytes.
static bool sc_str_length(X64Ctx *ctx, const IrInst *i) {
    if (sc_nargs(i) != 1) return false;
    int nl = x64_new_label(ctx);
    int ns = x64_new_label(ctx);
    int nd = x64_new_label(ctx);
    char notheap[128], slow[128], done[128];
    sc_label(ctx, nl, notheap, sizeof notheap);
    sc_label(ctx, ns, slow, sizeof slow);
    sc_label(ctx, nd, done, sizeof done);

    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\tmovq %%rax, %%rcx");
    x64_line(ctx, "\tshrq $48, %%rcx");
    x64_line(ctx, "\tcmpq $0x%llX, %%rcx", (unsigned long long)SC_TAG_PTR);
    x64_line(ctx, "\tjne %s", notheap);
    x64_line(ctx, "\tmovabsq $0x%llX, %%rdx", (unsigned long long)SC_MASK48);
    x64_line(ctx, "\tandq %%rax, %%rdx");
    x64_line(ctx, "\tcmpl $%d, (%%rdx)", SC_T_STR);
    x64_line(ctx, "\tjne %s", slow);
    x64_line(ctx, "\tmovl %d(%%rdx), %%ecx", SC_OFF_STR_CAP);
    x64_line(ctx, "\ttestl $0x%X, %%ecx", SC_STR_ASCII);
    x64_line(ctx, "\tjz %s", slow);
    x64_line(ctx, "\tmovl %d(%%rdx), %%eax", SC_OFF_STR_LEN);
    x64_line(ctx, "\tcvtsi2sdq %%rax, %%xmm0");
    x64_line(ctx, "\tjmp %s", done);

    x64_line(ctx, "%s:", notheap);
    x64_line(ctx, "\tcmpq $0x%llX, %%rcx", (unsigned long long)SC_TAG_SSTR);
    x64_line(ctx, "\tjne %s", slow);
    x64_line(ctx, "\tmovabsq $0x%llX, %%rdx", (unsigned long long)SC_SSTR_ASCII_BIT);
    x64_line(ctx, "\ttestq %%rdx, %%rax");
    x64_line(ctx, "\tjz %s", slow);
    x64_line(ctx, "\tmovq %%rax, %%rcx");
    x64_line(ctx, "\tshrq $45, %%rcx");
    x64_line(ctx, "\tandq $7, %%rcx");
    x64_line(ctx, "\tcvtsi2sdq %%rcx, %%xmm0");
    x64_line(ctx, "\tjmp %s", done);

    x64_line(ctx, "%s:", slow);
    x64_load_slot(ctx, i->u.call.args[0], "%rdi");
    x64_line(ctx, "\tcall tandem_str_cp_length");

    x64_line(ctx, "%s:", done);
    sc_store_f64(ctx, i);
    return true;
}

// __tandem_str_charcode(s, i): the ASCII byte read, else the code-point read
// for an index inside a wide string, else the method call that enforces every
// rule this path does not (short strings, non-numbers, fractional and
// out-of-range indices). The range tests run on the doubles before any
// conversion, so NaN, -infinity and an index past the length never reach
// cvttsd2si.
static bool sc_str_charcode_of(X64Ctx *ctx, const IrInst *i, IrVal s_val,
                               IrVal idx_val) {
    int ns = x64_new_label(ctx);
    int nw = x64_new_label(ctx);
    int nd = x64_new_label(ctx);
    char slow[128], wide[128], done[128];
    sc_label(ctx, ns, slow, sizeof slow);
    sc_label(ctx, nw, wide, sizeof wide);
    sc_label(ctx, nd, done, sizeof done);

    x64_load_slot(ctx, s_val, "%rax");
    x64_line(ctx, "\tmovq %%rax, %%rcx");
    x64_line(ctx, "\tshrq $48, %%rcx");
    x64_line(ctx, "\tcmpq $0x%llX, %%rcx", (unsigned long long)SC_TAG_PTR);
    x64_line(ctx, "\tjne %s", slow);
    x64_line(ctx, "\tmovabsq $0x%llX, %%rdx", (unsigned long long)SC_MASK48);
    x64_line(ctx, "\tandq %%rax, %%rdx");
    x64_line(ctx, "\tcmpl $%d, (%%rdx)", SC_T_STR);
    x64_line(ctx, "\tjne %s", slow);
    x64_line(ctx, "\tmovl %d(%%rdx), %%ecx", SC_OFF_STR_LEN);
    x64_line(ctx, "\tcvtsi2sdq %%rcx, %%xmm1");
    x64_line(ctx, "\tmovl %d(%%rdx), %%r8d", SC_OFF_STR_CAP);
    x64_line(ctx, "\tandl $0x%X, %%r8d", SC_STR_ASCII);
    x64_load_slot(ctx, idx_val, "%r9");
    // Numbers are TAG_INT or a double; the top 16 bits minus 0x7FF9 leave a
    // value above 3 for both, matching irgen's is_num test.
    x64_line(ctx, "\tmovq %%r9, %%rcx");
    x64_line(ctx, "\tshrq $48, %%rcx");
    x64_line(ctx, "\tsubq $0x%llX, %%rcx", (unsigned long long)SC_TAG_RUN_BASE);
    x64_line(ctx, "\tcmpq $3, %%rcx");
    x64_line(ctx, "\tjbe %s", slow);
    x64_line(ctx, "\tmovq %%r9, %%xmm0");
    x64_line(ctx, "\tmovabsq $0xBFF0000000000000, %%rax"); // -1.0
    x64_line(ctx, "\tmovq %%rax, %%xmm2");
    x64_line(ctx, "\tucomisd %%xmm2, %%xmm0");
    x64_line(ctx, "\tjbe %s", slow);
    x64_line(ctx, "\tucomisd %%xmm1, %%xmm0");
    x64_line(ctx, "\tjae %s", slow);
    x64_line(ctx, "\ttestl %%r8d, %%r8d");
    x64_line(ctx, "\tjz %s", wide);
    x64_line(ctx, "\tcvttsd2siq %%xmm0, %%rcx");
    x64_line(ctx, "\tmovzbl %d(%%rdx,%%rcx), %%eax", SC_OFF_STR_DATA);
    x64_line(ctx, "\tcvtsi2sdq %%rax, %%xmm0");
    x64_line(ctx, "\tmovq %%xmm0, %%rax");
    sc_store_i64(ctx, i, "%rax");
    x64_line(ctx, "\tjmp %s", done);

    x64_line(ctx, "%s:", wide);
    x64_line(ctx, "\tcvttsd2siq %%xmm0, %%rcx");
    x64_line(ctx, "\tcvtsi2sdq %%rcx, %%xmm0");
    x64_load_slot(ctx, s_val, "%rdi");
    x64_line(ctx, "\tcall tandem_str_cp_at");
    x64_line(ctx, "\tmovq %%xmm0, %%rax");
    sc_store_i64(ctx, i, "%rax");
    x64_line(ctx, "\tjmp %s", done);

    x64_line(ctx, "%s:", slow);
    x64_line(ctx, "\tsubq $32, %%rsp");
    x64_line(ctx, "\tmovabsq $0x%llX, %%rax", (unsigned long long)SC_V_UNDEF);
    x64_line(ctx, "\tmovq %%rax, 0(%%rsp)");
    x64_line(ctx, "\tmovq %%rax, 8(%%rsp)");
    x64_line(ctx, "\tmovq %%rax, 16(%%rsp)");
    x64_line(ctx, "\tmovl $%d, %%edi", SC_M_STR_CHARCODE);
    x64_load_slot(ctx, s_val, "%rsi");
    x64_line(ctx, "\tmovl $1, %%edx");
    x64_load_slot(ctx, idx_val, "%rcx");
    x64_line(ctx, "\tmovabsq $0x%llX, %%r8", (unsigned long long)SC_V_UNDEF);
    x64_line(ctx, "\tmovq %%r8, %%r9");
    x64_line(ctx, "\tcall tandem_str_method");
    x64_line(ctx, "\taddq $32, %%rsp");
    sc_store_i64(ctx, i, "%rax");

    x64_line(ctx, "%s:", done);
    return true;
}

static bool sc_str_charcode(X64Ctx *ctx, const IrInst *i) {
    if (sc_nargs(i) != 2) return false;
    return sc_str_charcode_of(ctx, i, i->u.call.args[0], i->u.call.args[1]);
}

// A call the existing lowering emits for `s.charCodeAt(i)` is
// tandem_str_method(11, s, 1, i, undefined...). When the id and argc are
// literal constants the same fast path serves it; the slow path re-emits the
// same runtime call.
static bool sc_str_method_charcode(X64Ctx *ctx, const IrInst *i) {
    if (sc_nargs(i) < 5) return false;
    IrVal idv = i->u.call.args[0];
    IrVal acv = i->u.call.args[2];
    const IrInst *iddef = idv < ctx->fn->nvalues ? ctx->fn->values[idv].def : NULL;
    const IrInst *acdef = acv < ctx->fn->nvalues ? ctx->fn->values[acv].def : NULL;
    if (!iddef || iddef->op != IR_CONST || iddef->u.c.i != SC_M_STR_CHARCODE)
        return false;
    if (!acdef || acdef->op != IR_CONST || acdef->u.c.i != 1) return false;
    return sc_str_charcode_of(ctx, i, i->u.call.args[1], i->u.call.args[3]);
}

static bool sc_str_binary_call(X64Ctx *ctx, const IrInst *i, const char *fn,
                               bool returns_bool, bool returns_int) {
    if (sc_nargs(i) != 2) return false;
    x64_load_slot(ctx, i->u.call.args[0], "%rdi");
    x64_load_slot(ctx, i->u.call.args[1], "%rsi");
    x64_line(ctx, "\tcall %s", fn);
    if (returns_bool) {
        x64_line(ctx, "\tmovzbl %%al, %%eax");
    } else if (returns_int) {
        x64_line(ctx, "\tmovslq %%eax, %%rax");
    }
    sc_store_i64(ctx, i, "%rax");
    return true;
}

static bool sc_str_unary_call(X64Ctx *ctx, const IrInst *i, const char *fn,
                              bool returns_void) {
    if (sc_nargs(i) != 1) return false;
    x64_load_slot(ctx, i->u.call.args[0], "%rdi");
    x64_line(ctx, "\tcall %s", fn);
    if (!returns_void) sc_store_i64(ctx, i, "%rax");
    return true;
}

static bool sc_str_append(X64Ctx *ctx, const IrInst *i) {
    if (sc_nargs(i) != 2) return false;
    x64_load_slot(ctx, i->u.call.args[0], "%rdi");
    x64_load_slot(ctx, i->u.call.args[1], "%rsi");
    x64_line(ctx, "\tcall tandem_str_append");
    sc_store_i64(ctx, i, "%rax");
    return true;
}

// ---- arrays ---------------------------------------------------------------

// __tandem_arr_length(a): the u32 length loaded straight from the header.
static bool sc_arr_length(X64Ctx *ctx, const IrInst *i) {
    if (sc_nargs(i) != 1) return false;
    int ns = x64_new_label(ctx);
    int nd = x64_new_label(ctx);
    char slow[128], done[128];
    sc_label(ctx, ns, slow, sizeof slow);
    sc_label(ctx, nd, done, sizeof done);

    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\tmovq %%rax, %%rcx");
    x64_line(ctx, "\tshrq $48, %%rcx");
    x64_line(ctx, "\tcmpq $0x%llX, %%rcx", (unsigned long long)SC_TAG_PTR);
    x64_line(ctx, "\tjne %s", slow);
    x64_line(ctx, "\tmovabsq $0x%llX, %%rdx", (unsigned long long)SC_MASK48);
    x64_line(ctx, "\tandq %%rax, %%rdx");
    x64_line(ctx, "\tcmpl $%d, (%%rdx)", SC_T_ARR);
    x64_line(ctx, "\tjne %s", slow);
    x64_line(ctx, "\tmovl %d(%%rdx), %%eax", SC_OFF_ARR_LEN);
    x64_line(ctx, "\tcvtsi2sdq %%rax, %%xmm0");
    x64_line(ctx, "\tjmp %s", done);

    x64_line(ctx, "%s:", slow);
    x64_load_slot(ctx, i->u.call.args[0], "%rdi");
    x64_line(ctx, "\tcall tandem_array_length");

    x64_line(ctx, "%s:", done);
    sc_store_f64(ctx, i);
    return true;
}

// The typed array guard shared by get and set. On entry the array value is in
// %rax and the boxed index in %r9; on success the array pointer is in %rdx,
// the index as a signed i64 in %rcx, and control reaches `ok`. Every other
// shape branches to `slow`.
static void sc_array_index_guard(X64Ctx *ctx, int base, const char *slow,
                                 const char *ok) {
    char intpath[128], check_high[128], doublepath[128];
    sc_label(ctx, base, intpath, sizeof intpath);
    sc_label(ctx, base + 1, check_high, sizeof check_high);
    sc_label(ctx, base + 2, doublepath, sizeof doublepath);

    x64_line(ctx, "\tmovq %%rax, %%rcx");
    x64_line(ctx, "\tshrq $48, %%rcx");
    x64_line(ctx, "\tcmpq $0x%llX, %%rcx", (unsigned long long)SC_TAG_PTR);
    x64_line(ctx, "\tjne %s", slow);
    x64_line(ctx, "\tmovabsq $0x%llX, %%rdx", (unsigned long long)SC_MASK48);
    x64_line(ctx, "\tandq %%rax, %%rdx");
    x64_line(ctx, "\tcmpl $%d, (%%rdx)", SC_T_ARR);
    x64_line(ctx, "\tjne %s", slow);
    x64_line(ctx, "\tmovl %d(%%rdx), %%r8d", SC_OFF_ARR_LEN);

    x64_line(ctx, "\tmovq %%r9, %%rcx");
    x64_line(ctx, "\tshrq $48, %%rcx");
    x64_line(ctx, "\tcmpq $0x%llX, %%rcx", (unsigned long long)SC_TAG_INT);
    x64_line(ctx, "\tje %s", intpath);
    x64_line(ctx, "\tcmpq $0x%llX, %%rcx", (unsigned long long)(SC_TAG_RUN_BASE - 1));
    x64_line(ctx, "\tjbe %s", doublepath);
    x64_line(ctx, "\tjmp %s", check_high);

    x64_line(ctx, "%s:", doublepath);
    x64_line(ctx, "\tmovq %%r9, %%xmm0");
    x64_line(ctx, "\txorpd %%xmm1, %%xmm1");
    x64_line(ctx, "\tucomisd %%xmm1, %%xmm0");
    x64_line(ctx, "\tjb %s", slow); // negative or NaN
    x64_line(ctx, "\tmovl %%r8d, %%eax");
    x64_line(ctx, "\tcvtsi2sdq %%rax, %%xmm2");
    x64_line(ctx, "\tucomisd %%xmm2, %%xmm0");
    x64_line(ctx, "\tjae %s", slow); // at or past the length
    x64_line(ctx, "\tcvttsd2siq %%xmm0, %%rcx");
    x64_line(ctx, "\tcvtsi2sdq %%rcx, %%xmm1");
    x64_line(ctx, "\tucomisd %%xmm1, %%xmm0");
    x64_line(ctx, "\tjne %s", slow); // fractional
    x64_line(ctx, "\tjmp %s", ok);

    x64_line(ctx, "%s:", check_high);
    x64_line(ctx, "\tcmpq $0x%llX, %%rcx", (unsigned long long)(SC_TAG_RUN_END + 1));
    x64_line(ctx, "\tjae %s", doublepath); // tag above the immediate run: double
    x64_line(ctx, "\tjmp %s", slow);        // immediate, pointer or short string

    x64_line(ctx, "%s:", intpath);
    x64_line(ctx, "\tmovq %%r9, %%rcx");
    x64_line(ctx, "\tshlq $16, %%rcx");
    x64_line(ctx, "\tsarq $16, %%rcx");
    x64_line(ctx, "\ttestq %%rcx, %%rcx");
    x64_line(ctx, "\tjs %s", slow);
    x64_line(ctx, "\tmovl %%r8d, %%eax");
    x64_line(ctx, "\tcmpq %%rax, %%rcx");
    x64_line(ctx, "\tjae %s", slow);
    x64_line(ctx, "\tjmp %s", ok);
}

// __tandem_arr_get(a, i, line, col).
static bool sc_arr_get(X64Ctx *ctx, const IrInst *i) {
    if (sc_nargs(i) != 4) return false;
    int ns = x64_new_label(ctx);
    int no = x64_new_label(ctx);
    int nd = x64_new_label(ctx);
    char slow[128], ok[128], done[128];
    sc_label(ctx, ns, slow, sizeof slow);
    sc_label(ctx, no, ok, sizeof ok);
    sc_label(ctx, nd, done, sizeof done);
    int nb = x64_new_label(ctx);
    x64_new_label(ctx);
    x64_new_label(ctx);

    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_load_slot(ctx, i->u.call.args[1], "%r9");
    sc_array_index_guard(ctx, nb, slow, ok);

    x64_line(ctx, "%s:", ok);
    x64_line(ctx, "\tmovq %d(%%rdx), %%rsi", SC_OFF_ARR_DATA);
    x64_line(ctx, "\tmovq (%%rsi,%%rcx,8), %%rax");
    sc_store_i64(ctx, i, "%rax");
    x64_line(ctx, "\tjmp %s", done);

    x64_line(ctx, "%s:", slow);
    x64_load_slot(ctx, i->u.call.args[0], "%rdi");
    x64_load_slot(ctx, i->u.call.args[1], "%rsi");
    x64_load_slot(ctx, i->u.call.args[2], "%rdx");
    x64_line(ctx, "\tmovl %%edx, %%edx");
    x64_load_slot(ctx, i->u.call.args[3], "%rcx");
    x64_line(ctx, "\tmovl %%ecx, %%ecx");
    x64_line(ctx, "\tcall tandem_index_get");
    sc_store_i64(ctx, i, "%rax");

    x64_line(ctx, "%s:", done);
    return true;
}

// __tandem_arr_set(a, i, v, line, col).
static bool sc_arr_set(X64Ctx *ctx, const IrInst *i) {
    if (sc_nargs(i) != 5) return false;
    int ns = x64_new_label(ctx);
    int no = x64_new_label(ctx);
    int nd = x64_new_label(ctx);
    char slow[128], ok[128], done[128];
    sc_label(ctx, ns, slow, sizeof slow);
    sc_label(ctx, no, ok, sizeof ok);
    sc_label(ctx, nd, done, sizeof done);
    int nb = x64_new_label(ctx);
    x64_new_label(ctx);
    x64_new_label(ctx);

    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_load_slot(ctx, i->u.call.args[1], "%r9");
    sc_array_index_guard(ctx, nb, slow, ok);

    x64_line(ctx, "%s:", ok);
    x64_line(ctx, "\tmovq %d(%%rdx), %%rsi", SC_OFF_ARR_DATA);
    x64_load_slot(ctx, i->u.call.args[2], "%rax");
    x64_line(ctx, "\tmovq %%rax, (%%rsi,%%rcx,8)");
    x64_line(ctx, "\tjmp %s", done);

    x64_line(ctx, "%s:", slow);
    x64_load_slot(ctx, i->u.call.args[0], "%rdi");
    x64_load_slot(ctx, i->u.call.args[1], "%rsi");
    x64_load_slot(ctx, i->u.call.args[2], "%rdx");
    x64_load_slot(ctx, i->u.call.args[3], "%rcx");
    x64_line(ctx, "\tmovl %%ecx, %%ecx");
    x64_load_slot(ctx, i->u.call.args[4], "%r8");
    x64_line(ctx, "\tmovl %%r8d, %%r8d");
    x64_line(ctx, "\tcall tandem_index_set");

    x64_line(ctx, "%s:", done);
    return true;
}

// __tandem_arr_push(a, v): store into the spare capacity when there is any,
// keeping the payload flags through tandem_array_note_write as
// tandem_array_push does, and call tandem_array_push when the buffer has to
// grow. Answers the new length as a double, like `push` does.
static bool sc_arr_push(X64Ctx *ctx, const IrInst *i) {
    if (sc_nargs(i) != 2) return false;
    int ng = x64_new_label(ctx);
    int nd = x64_new_label(ctx);
    char grow[128], done[128];
    sc_label(ctx, ng, grow, sizeof grow);
    sc_label(ctx, nd, done, sizeof done);

    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\tmovabsq $0x%llX, %%rdx", (unsigned long long)SC_MASK48);
    x64_line(ctx, "\tandq %%rax, %%rdx");
    x64_line(ctx, "\tmovl %d(%%rdx), %%ecx", SC_OFF_ARR_LEN);
    x64_line(ctx, "\tmovl %d(%%rdx), %%r8d", SC_OFF_ARR_CAP);
    x64_line(ctx, "\tcmpl %%r8d, %%ecx");
    x64_line(ctx, "\tjae %s", grow);

    x64_load_slot(ctx, i->u.call.args[0], "%rdi");
    x64_load_slot(ctx, i->u.call.args[1], "%rsi");
    x64_line(ctx, "\tcall tandem_array_note_write");
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\tmovabsq $0x%llX, %%rdx", (unsigned long long)SC_MASK48);
    x64_line(ctx, "\tandq %%rax, %%rdx");
    x64_line(ctx, "\tmovl %d(%%rdx), %%ecx", SC_OFF_ARR_LEN);
    x64_line(ctx, "\tmovq %d(%%rdx), %%rsi", SC_OFF_ARR_DATA);
    x64_load_slot(ctx, i->u.call.args[1], "%rax");
    x64_line(ctx, "\tmovq %%rax, (%%rsi,%%rcx,8)");
    x64_line(ctx, "\taddl $1, %%ecx");
    x64_line(ctx, "\tmovl %%ecx, %d(%%rdx)", SC_OFF_ARR_LEN);
    x64_line(ctx, "\tmovl %%ecx, %%ecx");
    x64_line(ctx, "\tcvtsi2sdq %%rcx, %%xmm0");
    sc_store_f64(ctx, i);
    x64_line(ctx, "\tjmp %s", done);

    x64_line(ctx, "%s:", grow);
    x64_load_slot(ctx, i->u.call.args[0], "%rdi");
    x64_load_slot(ctx, i->u.call.args[1], "%rsi");
    x64_line(ctx, "\tcall tandem_array_push");
    x64_load_slot(ctx, i->u.call.args[0], "%rax");
    x64_line(ctx, "\tmovabsq $0x%llX, %%rdx", (unsigned long long)SC_MASK48);
    x64_line(ctx, "\tandq %%rax, %%rdx");
    x64_line(ctx, "\tmovl %d(%%rdx), %%ecx", SC_OFF_ARR_LEN);
    x64_line(ctx, "\tcvtsi2sdq %%rcx, %%xmm0");
    sc_store_f64(ctx, i);

    x64_line(ctx, "%s:", done);
    return true;
}

// ---- Map and Set runtime calls --------------------------------------------

// Calls `fn` with the instruction's arguments in the SysV integer registers
// (up to six), storing the i64/ptr result. A missing argument is V_UNDEF so a
// zero-argument constructor still calls its one-argument entry point.
static bool sc_direct_call(X64Ctx *ctx, const IrInst *i, const char *fn,
                           uint32_t want) {
    uint32_t have = sc_nargs(i);
    if (have > want) return false;
    static const char *regs[6] = {"%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"};
    for (uint32_t k = 0; k < want; k++) {
        if (k < have) {
            x64_load_slot(ctx, i->u.call.args[k], regs[k]);
        } else {
            x64_line(ctx, "\tmovabsq $0x%llX, %s", (unsigned long long)SC_V_UNDEF,
                     regs[k]);
        }
    }
    x64_line(ctx, "\tcall %s", fn);
    sc_store_i64(ctx, i, "%rax");
    return true;
}

bool x64_strcol_emit(X64Ctx *ctx, const IrInst *i) {
    if (i->op != IR_CALL || !i->u.call.callee) return false;
    // A lowering that asks for the runtime call itself (IR_CALL_NO_FAST) keeps
    // the plain System V call: the inline fast paths are an optimisation.
    if (i->u.call.flags & IR_CALL_NO_FAST) return false;
    const char *name = i->u.call.callee;
    if (strcmp(name, X64_STRCOL_STR_LENGTH) == 0)
        return sc_str_length(ctx, i);
    if (strcmp(name, X64_STRCOL_STR_CHARCODE) == 0)
        return sc_str_charcode(ctx, i);
    if (strcmp(name, X64_STRCOL_STR_CONCAT) == 0)
        return sc_str_binary_call(ctx, i, "tandem_str_concat", false, false);
    if (strcmp(name, X64_STRCOL_STR_EQ) == 0)
        return sc_str_binary_call(ctx, i, "tandem_str_eq", true, false);
    if (strcmp(name, X64_STRCOL_STR_CMP) == 0)
        return sc_str_binary_call(ctx, i, "tandem_str_cmp", false, true);
    if (strcmp(name, X64_STRCOL_STR_APPEND) == 0)
        return sc_str_append(ctx, i);
    if (strcmp(name, X64_STRCOL_STR_FREEZE) == 0)
        return sc_str_unary_call(ctx, i, "tandem_str_freeze", true);
    if (strcmp(name, X64_STRCOL_STR_MATERIALIZE) == 0)
        return sc_str_unary_call(ctx, i, "tandem_str_materialize", false);
    if (strcmp(name, X64_STRCOL_ARR_LENGTH) == 0)
        return sc_arr_length(ctx, i);
    if (strcmp(name, X64_STRCOL_ARR_GET) == 0)
        return sc_arr_get(ctx, i);
    if (strcmp(name, X64_STRCOL_ARR_SET) == 0)
        return sc_arr_set(ctx, i);
    if (strcmp(name, X64_STRCOL_ARR_PUSH) == 0)
        return sc_arr_push(ctx, i);
    if (strcmp(name, X64_STRCOL_MAP_NEW) == 0)
        return sc_direct_call(ctx, i, "tandem_map_new", 1);
    if (strcmp(name, X64_STRCOL_MAP_GET) == 0)
        return sc_direct_call(ctx, i, "tandem_map_get", 2);
    if (strcmp(name, X64_STRCOL_MAP_SET) == 0)
        return sc_direct_call(ctx, i, "tandem_map_set", 3);
    if (strcmp(name, X64_STRCOL_MAP_HAS) == 0)
        return sc_direct_call(ctx, i, "tandem_map_has", 2);
    if (strcmp(name, X64_STRCOL_MAP_DELETE) == 0)
        return sc_direct_call(ctx, i, "tandem_map_delete", 2);
    if (strcmp(name, X64_STRCOL_MAP_SIZE) == 0)
        return sc_direct_call(ctx, i, "tandem_map_size", 1);
    if (strcmp(name, X64_STRCOL_SET_NEW) == 0)
        return sc_direct_call(ctx, i, "tandem_set_new", 1);
    if (strcmp(name, X64_STRCOL_SET_ADD) == 0)
        return sc_direct_call(ctx, i, "tandem_set_add", 2);
    if (strcmp(name, X64_STRCOL_SET_HAS) == 0)
        return sc_direct_call(ctx, i, "tandem_set_has", 2);
    if (strcmp(name, X64_STRCOL_SET_DELETE) == 0)
        return sc_direct_call(ctx, i, "tandem_set_delete", 2);
    if (strcmp(name, X64_STRCOL_SET_SIZE) == 0)
        return sc_direct_call(ctx, i, "tandem_set_size", 1);
    // Direct runtime calls the straightforward lowering emits for the same
    // operations: the inline fast paths intercept them without the lowering
    // having to know a second set of names.
    if (strcmp(name, "tandem_index_get") == 0) return sc_arr_get(ctx, i);
    if (strcmp(name, "tandem_index_set") == 0) return sc_arr_set(ctx, i);
    if (strcmp(name, "tandem_array_push") == 0) return sc_arr_push(ctx, i);
    if (strcmp(name, "tandem_str_method") == 0)
        return sc_str_method_charcode(ctx, i);
    return false;
}

#endif
