// Emits the assembly for the string/array/collection lowering tests.
//
// The driver builds one IR call per intrinsic in x64_strcol.h, asks the hook
// to lower it, and writes a tiny wrapper function that marshals C arguments
// into the frame slots and returns the result slot in %rax. The generated
// file is assembled and linked against tests/x64_strcol_stub.c, which supplies
// the runtime entry points the slow paths call and checks each fast path and
// fallback by calling these wrappers.

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "../compiler/x64_strcol.c"

static FILE *g_out;

void buf_init(Buf *b) { b->data = NULL; b->len = 0; b->cap = 0; }
void buf_str(Buf *b, const char *s) { (void)b; fputs(s, g_out); }
void buf_add(Buf *b, const char *s, size_t n) {
    (void)b;
    fwrite(s, 1, n, g_out);
}
void buf_char(Buf *b, char c) { (void)b; fputc(c, g_out); }
void buf_vprintf(Buf *b, const char *fmt, va_list ap) {
    (void)b;
    vfprintf(g_out, fmt, ap);
}

static const char *arg_regs[6] = {"%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"};

static bool emit_test(const char *fn_name, const char *callee, int nargs,
                      bool returns_void, bool returns_f64) {
    IrFunc fn;
    memset(&fn, 0, sizeof fn);
    fn.name = fn_name;
    IrValInfo vals[64];
    memset(vals, 0, sizeof vals);
    fn.values = vals;
    fn.nvalues = 64;

    X64Ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.fn = &fn;
    ctx.out = (Buf *)&fn;
    ctx.nslots = 64;
    int64_t slots[64];
    for (int k = 0; k < 64; k++) slots[k] = -(int64_t)(k + 1) * 8;
    ctx.slot = slots;

    IrInst inst;
    memset(&inst, 0, sizeof inst);
    inst.op = IR_CALL;
    inst.id = returns_void ? IR_NOVAL : 7; // slot -64
    inst.type = returns_f64 ? IR_T_F64 : (returns_void ? IR_T_VOID : IR_T_I64);
    inst.u.call.callee = callee;
    inst.u.call.nargs = nargs;
    IrVal args[5] = {0, 1, 2, 3, 4};
    inst.u.call.args = args;

    fprintf(g_out, "\t.text\n\t.globl %s\n\t.type %s, @function\n%s:\n", fn_name,
            fn_name, fn_name);
    fprintf(g_out, "\tpushq %%rbp\n\tmovq %%rsp, %%rbp\n\tsubq $512, %%rsp\n");
    for (int k = 0; k < nargs; k++)
        fprintf(g_out, "\tmovq %s, %lld(%%rbp)\n", arg_regs[k],
                (long long)slots[k]);
    bool ok = x64_strcol_emit(&ctx, &inst);
    if (!ok) {
        fprintf(stderr, "x64_strcol_emit refused %s\n", callee);
        return false;
    }
    if (!returns_void)
        fprintf(g_out, "\tmovq %lld(%%rbp), %%rax\n", (long long)slots[7]);
    fprintf(g_out, "\tmovq %%rbp, %%rsp\n\tpopq %%rbp\n\tret\n");
    fprintf(g_out, "\t.size %s, .-%s\n", fn_name, fn_name);
    return true;
}


// A tandem_str_method(11, self, 1, idx, ...) call, the shape the existing
// lowering emits for charCodeAt.
static bool emit_str_method_test(const char *fn_name) {
    IrFunc fn;
    memset(&fn, 0, sizeof fn);
    fn.name = fn_name;
    IrValInfo vals[64];
    memset(vals, 0, sizeof vals);
    fn.values = vals;
    fn.nvalues = 64;
    IrInst consts[7];
    memset(consts, 0, sizeof consts);
    for (int k = 0; k < 7; k++) {
        consts[k].op = IR_CONST;
        consts[k].id = (IrVal)(2 + k);
        consts[k].type = IR_T_I64;
    }
    consts[0].type = IR_T_I32;
    consts[0].u.c.i = 11;
    consts[1].type = IR_T_I32;
    consts[1].u.c.i = 1;
    consts[2].u.c.i = (int64_t)0x7FF9000000000003ULL;
    consts[3].u.c.i = (int64_t)0x7FF9000000000003ULL;
    consts[4].u.c.i = (int64_t)0x7FF9000000000003ULL;
    consts[5].u.c.i = (int64_t)0x7FF9000000000003ULL;
    consts[6].u.c.i = (int64_t)0x7FF9000000000003ULL;
    for (int k = 0; k < 7; k++) vals[2 + k].def = &consts[k];
    IrVal args[9] = {2, 0, 3, 1, 4, 5, 6, 7, 8};

    X64Ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.fn = &fn;
    ctx.out = (Buf *)&fn;
    ctx.nslots = 64;
    int64_t slots[64];
    for (int k = 0; k < 64; k++) slots[k] = -(int64_t)(k + 1) * 8;
    ctx.slot = slots;

    IrInst inst;
    memset(&inst, 0, sizeof inst);
    inst.op = IR_CALL;
    inst.id = 7;
    inst.type = IR_T_I64;
    inst.u.call.callee = "tandem_str_method";
    inst.u.call.nargs = 9;
    inst.u.call.args = args;

    fprintf(g_out, "\t.text\n\t.globl %s\n\t.type %s, @function\n%s:\n",
            fn_name, fn_name, fn_name);
    fprintf(g_out, "\tpushq %%rbp\n\tmovq %%rsp, %%rbp\n\tsubq $512, %%rsp\n");
    fprintf(g_out, "\tmovq %%rdi, %lld(%%rbp)\n", (long long)slots[0]);
    fprintf(g_out, "\tmovq %%rsi, %lld(%%rbp)\n", (long long)slots[1]);
    bool ok = x64_strcol_emit(&ctx, &inst);
    if (!ok) {
        fprintf(stderr, "x64_strcol_emit refused tandem_str_method\n");
        return false;
    }
    fprintf(g_out, "\tmovq %lld(%%rbp), %%rax\n", (long long)slots[7]);
    fprintf(g_out, "\tmovq %%rbp, %%rsp\n\tpopq %%rbp\n\tret\n");
    fprintf(g_out, "\t.size %s, .-%s\n", fn_name, fn_name);
    return true;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s <out.s>\n", argv[0]);
        return 2;
    }
    g_out = fopen(argv[1], "w");
    if (!g_out) return 2;
    struct {
        const char *fn, *callee;
        int nargs;
        bool ret_void, ret_f64;
    } tests[] = {
        {"t_str_length", X64_STRCOL_STR_LENGTH, 1, false, true},
        {"t_str_charcode", X64_STRCOL_STR_CHARCODE, 2, false, false},
        {"t_str_concat", X64_STRCOL_STR_CONCAT, 2, false, false},
        {"t_str_append", X64_STRCOL_STR_APPEND, 2, false, false},
        {"t_str_freeze", X64_STRCOL_STR_FREEZE, 1, true, false},
        {"t_str_materialize", X64_STRCOL_STR_MATERIALIZE, 1, false, false},
        {"t_str_eq", X64_STRCOL_STR_EQ, 2, false, false},
        {"t_str_cmp", X64_STRCOL_STR_CMP, 2, false, false},
        {"t_arr_length", X64_STRCOL_ARR_LENGTH, 1, false, true},
        {"t_arr_get", X64_STRCOL_ARR_GET, 4, false, false},
        {"t_arr_set", X64_STRCOL_ARR_SET, 5, true, false},
        {"t_arr_push", X64_STRCOL_ARR_PUSH, 2, false, true},
        {"t_map_new", X64_STRCOL_MAP_NEW, 1, false, false},
        {"t_map_get", X64_STRCOL_MAP_GET, 2, false, false},
        {"t_map_set", X64_STRCOL_MAP_SET, 3, false, false},
        {"t_map_has", X64_STRCOL_MAP_HAS, 2, false, false},
        {"t_map_delete", X64_STRCOL_MAP_DELETE, 2, false, false},
        {"t_map_size", X64_STRCOL_MAP_SIZE, 1, false, false},
        {"t_set_new", X64_STRCOL_SET_NEW, 1, false, false},
        {"t_set_add", X64_STRCOL_SET_ADD, 2, false, false},
        {"t_set_has", X64_STRCOL_SET_HAS, 2, false, false},
        {"t_set_delete", X64_STRCOL_SET_DELETE, 2, false, false},
        {"t_set_size", X64_STRCOL_SET_SIZE, 1, false, false},
        {"t_index_get", "tandem_index_get", 4, false, false},
        {"t_index_set", "tandem_index_set", 5, true, false},
        {"t_array_push_direct", "tandem_array_push", 2, true, false},
    };
    bool ok = true;
    for (size_t k = 0; k < sizeof tests / sizeof tests[0]; k++)
        ok &= emit_test(tests[k].fn, tests[k].callee, tests[k].nargs,
                        tests[k].ret_void, tests[k].ret_f64);
    ok &= emit_str_method_test("t_char_method_direct");
    fclose(g_out);
    return ok ? 0 : 1;
}
