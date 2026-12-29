// Unit test for compiler/x64_gc.c: IR live-reference analysis at a safepoint
// and the assembly record it emits for the collector.
//
// The function under test is hand-built from the IrFunc structs so it does not
// need ir.c: one parameter stays live across an allocation call, one parameter
// is only read by the call, and the call's own result is not live inside the
// call. The expected map names exactly the live parameter's frame slot.
//
//   x64_gc_test live    live set at the call is exactly the live reference
//   x64_gc_test record  emitted section carries the predicted slot bits

#include "../compiler/x64_gc.h"
#include "../runtime/gcmap.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Minimal stand-ins for the three x64.c helpers x64_gc.c calls, so this test
// links without the whole emitter.
void x64_line(X64Ctx *ctx, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(ctx->out, fmt, ap);
    va_end(ap);
    buf_str(ctx->out, "\n");
}

int64_t x64_slot(const X64Ctx *ctx, IrVal v) {
    if (v == IR_NOVAL || v >= ctx->nslots) return 0;
    return ctx->slot[v];
}

int x64_new_label(X64Ctx *ctx) { return ctx->label_seq++; }

static int failures;

static void fail(const char *what) {
    fprintf(stderr, "FAIL: %s\n", what);
    failures++;
}

static IrInst make_inst(IrOp op, IrType t, IrVal id) {
    IrInst i;
    memset(&i, 0, sizeof i);
    i.op = op;
    i.type = t;
    i.id = id;
    return i;
}

static void link_insts(IrBlock *b, IrInst *insts, uint32_t n) {
    for (uint32_t k = 0; k < n; k++) {
        insts[k].block = b;
        insts[k].prev = k ? &insts[k - 1] : NULL;
        insts[k].next = (k + 1 < n) ? &insts[k + 1] : NULL;
    }
    b->first = &insts[0];
    b->last = &insts[n - 1];
    b->ninst = n;
}

// Builds: entry { %2 = call @tandem_alloc(i64 %1) safepoint; %3 = add i64 %2, %0; ret %3 }
static IrModule mod;
static IrFunc fn;
static IrBlock block;
static IrInst insts[4];
static IrValInfo values[4];
static IrSig sig;
static IrVal args[1];
static IrVal param_ids[2];

static void build_func(void) {
    memset(&mod, 0, sizeof mod);
    memset(&fn, 0, sizeof fn);
    memset(&block, 0, sizeof block);
    memset(values, 0, sizeof values);
    memset(insts, 0, sizeof insts);
    memset(&sig, 0, sizeof sig);

    fn.name = "probe";
    fn.mod = &mod;
    fn.sig = &sig;
    fn.blocks = (IrBlock **)malloc(sizeof(IrBlock *));
    fn.blocks[0] = &block;
    fn.nblocks = 1;
    fn.nparams = 2;
    param_ids[0] = 0;
    param_ids[1] = 1;
    fn.params = param_ids;
    fn.values = values;
    fn.nvalues = 4;
    values[0].type = IR_T_I64;
    values[1].type = IR_T_I64;
    values[2].type = IR_T_I64;
    values[3].type = IR_T_I64;

    insts[0] = make_inst(IR_CALL, IR_T_I64, 2);
    insts[0].u.call.callee = "tandem_alloc";
    insts[0].u.call.sig = &sig;
    args[0] = 1; // %1 only used by the call
    insts[0].u.call.args = args;
    insts[0].u.call.nargs = 1;
    insts[0].u.call.flags = IR_CALL_SAFEPOINT;

    insts[1] = make_inst(IR_ADD, IR_T_I64, 3);
    insts[1].u.bin.a = 2;
    insts[1].u.bin.b = 0; // %0 stays live across the call

    insts[2] = make_inst(IR_RET, IR_T_I64, IR_NOVAL);
    insts[2].u.ret.val = 3;

    block.label = "entry";
    block.id = 0;
    block.func = &fn;
    link_insts(&block, insts, 3);
    values[0].def = NULL;
    values[1].def = NULL;
    values[2].def = &insts[0];
    values[3].def = &insts[1];
    insts[0].block = &block;
    insts[1].block = &block;
    insts[2].block = &block;
}

int main(int argc, char **argv) {
    build_func();
    const char *mode = argc > 1 ? argv[1] : "live";

    if (strcmp(mode, "live") == 0) {
        IrVal live[8];
        uint32_t n = x64_gc_live_at(&fn, &insts[0], live, 8);
        if (n != 1) fail("live count");
        else if (live[0] != 0) fail("live value is not %0");
        if (!x64_gc_value_may_reference(IR_T_I64)) fail("i64 may reference");
        if (x64_gc_value_may_reference(IR_T_F64)) fail("f64 claimed a reference");
        if (!x64_gc_is_safepoint_call(&insts[0])) fail("safepoint flag lost");
    } else if (strcmp(mode, "record") == 0) {
        Buf out;
        buf_init(&out);
        X64Ctx ctx;
        memset(&ctx, 0, sizeof ctx);
        ctx.out = &out;
        ctx.mod = &mod;
        ctx.fn = &fn;
        ctx.frame_bytes = 32;
        int64_t slots[4] = {-16, -8, -8, -24};
        ctx.slot = slots;
        ctx.nslots = 4;
        x64_gc_module_begin();
        if (!x64_gc_safepoint(&ctx, &insts[0])) fail("hook returned false");
        x64_gc_module_end(&ctx);
        const char *text = out.data ? out.data : "";
        if (!strstr(text, ".section tandem_gc_maps")) fail("no map section");
        if (!strstr(text, "tandem_gc_maps_begin:")) fail("no map begin label");
        if (!strstr(text, "tandem_gc_maps_end:")) fail("no map end label");
        if (!strstr(text, ".Lgc_site_probe_0:")) fail("no site label");
        // %0 lives at -16, i.e. index 1 -> bits word 2.
        if (!strstr(text, "\t.quad 2\n")) fail("slot bit for %0 absent");
        if (!strstr(text, "\t.long 32\n")) fail("frame size absent");
        if (!strstr(text, "\t.long 1\n")) fail("version word absent");
        free(out.data);
    } else {
        fprintf(stderr, "unknown mode %s\n", mode);
        return 2;
    }
    free(fn.blocks);
    if (failures) return 1;
    printf("ok %s\n", mode);
    return 0;
}
