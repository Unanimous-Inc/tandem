// Closures, function values and indirect calls for the x86-64 backend.
// See compiler/x64_closure.h for the object layout and calling convention.

#include "x64_closure.h"

#include "../runtime/layout.h"

// ---- environment layout ---------------------------------------------------

uint32_t x64_closure_object_bytes(uint32_t ncells) {
    return (uint32_t)OFF_FN_CELLS + 8u * ncells;
}

uint32_t x64_closure_cell_offset(uint32_t index) {
    return (uint32_t)OFF_FN_CELLS + 8u * index;
}

// ---- calling convention ---------------------------------------------------

bool x64_closure_is_code_sig(const IrSig *sig) {
    if (!sig || sig->variadic || sig->ret != IR_T_I64) return false;
    if (sig->nparams != X64_CLOSURE_PARAMS) return false;
    if (sig->params[0] != IR_T_I64 || sig->params[1] != IR_T_I32) return false;
    for (uint32_t k = 2; k < X64_CLOSURE_PARAMS; k++)
        if (sig->params[k] != IR_T_I64) return false;
    return true;
}

IrSig *x64_closure_code_sig(IrModule *m) {
    static const IrType params[X64_CLOSURE_PARAMS] = {
        IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64};
    return ir_sig(m, IR_T_I64, X64_CLOSURE_PARAMS, params, false);
}

// ---- the x86-64 lowering --------------------------------------------------

// Emits a closure call. The callee operand is the Fn pointer; the code pointer
// lives at OFF_FN_CODE in it. The eight machine arguments go through the System
// V integer registers (six) and two stack slots, with rsp 16-byte aligned at
// the call exactly as a C function call.
bool x64_closure_emit_call(X64Ctx *ctx, const IrInst *i) {
    if (!ctx || !i || i->op != IR_CALLI) return false;
    const IrSig *sig = i->u.call.sig;
    if (!x64_closure_is_code_sig(sig)) return false;
    if (i->u.call.nargs != X64_CLOSURE_PARAMS) return false;

    static const char *const areg[6] = {"%rdi", "%rsi", "%rdx",
                                        "%rcx", "%r8",  "%r9"};

    // The Fn pointer is loaded first and the code pointer read out of it; %r11
    // holds the target while the argument registers are loaded.
    x64_load_slot(ctx, i->u.call.callee_val, "%r11");
    x64_line(ctx, "\tmovq %u(%%r11), %%r11", (unsigned)OFF_FN_CODE);

    // a4 and a5 go on the stack. The frame-slot prologue keeps rsp 16-byte
    // aligned (frame_bytes is a multiple of 16), so two slots need no padding;
    // the arithmetic keeps the call aligned even if that ever changes.
    uint32_t stack_bytes = 16;
    if ((ctx->frame_bytes + stack_bytes) % 16 != 0) stack_bytes += 8;
    x64_line(ctx, "\tsubq $%u, %%rsp", stack_bytes);
    x64_load_slot(ctx, i->u.call.args[6], "%rax");
    x64_line(ctx, "\tmovq %%rax, 0(%%rsp)");
    x64_load_slot(ctx, i->u.call.args[7], "%rax");
    x64_line(ctx, "\tmovq %%rax, 8(%%rsp)");

    for (uint32_t k = 0; k < 6; k++)
        x64_load_slot(ctx, i->u.call.args[k], areg[k]);

    x64_line(ctx, "\tcall *%%r11");
    x64_line(ctx, "\taddq $%u, %%rsp", stack_bytes);
    if (i->type != IR_T_VOID && i->id != IR_NOVAL)
        x64_store_slot(ctx, i->id, "%rax");
    return true;
}

// ---- IR construction ------------------------------------------------------

static IrVal i64_const(IrBuilder *b, int64_t v) {
    IrInst *c = ir_const_int(b, IR_T_I64, v);
    return c ? c->id : IR_NOVAL;
}

static IrVal i32_const(IrBuilder *b, int32_t v) {
    IrInst *c = ir_const_int(b, IR_T_I32, v);
    return c ? c->id : IR_NOVAL;
}

static IrVal decl_runtime(IrModule *m, const char *name, IrType ret, const IrType *params,
                          uint32_t nparams) {
    IrSig *sig = ir_sig(m, ret, nparams, params, false);
    ir_module_declare(m, name, sig);
    return 0;
}

// A tagged value's low 48 bits as a ptr: the address of the heap object.
static IrVal object_ptr(IrBuilder *b, IrVal tagged) {
    IrVal mask = i64_const(b, (int64_t)X64_TAG_MASK);
    if (mask == IR_NOVAL) return IR_NOVAL;
    IrInst *bits = ir_bin(b, IR_AND, tagged, mask);
    if (!bits) return IR_NOVAL;
    IrInst *p = ir_inttoptr(b, bits->id);
    return p ? p->id : IR_NOVAL;
}

IrVal x64_closure_new(IrBuilder *b, const char *code_symbol, uint32_t nparams,
                      uint32_t flags, uint32_t ncells, uint32_t min_args,
                      uint32_t max_args) {
    if (!b || !b->mod || !b->func || !b->block) return IR_NOVAL;
    static const IrType params[6] = {IR_T_PTR, IR_T_I32, IR_T_I32,
                                     IR_T_I32, IR_T_I32, IR_T_I32};
    decl_runtime(b->mod, "tandem_closure_new", IR_T_I64, params, 6);
    IrSig *sig = ir_sig(b->mod, IR_T_I64, 6, params, false);
    IrInst *code = ir_global_addr(b, code_symbol);
    if (!code) return IR_NOVAL;
    IrVal args[6];
    args[0] = code->id;
    args[1] = i32_const(b, (int32_t)nparams);
    args[2] = i32_const(b, (int32_t)flags);
    args[3] = i32_const(b, (int32_t)ncells);
    args[4] = i32_const(b, (int32_t)min_args);
    args[5] = i32_const(b, (int32_t)max_args);
    for (int k = 0; k < 6; k++)
        if (args[k] == IR_NOVAL) return IR_NOVAL;
    IrInst *call = ir_call(b, "tandem_closure_new", sig, args, 6, IR_CALL_SAFEPOINT);
    return call ? call->id : IR_NOVAL;
}

IrVal x64_closure_env(IrBuilder *b, IrVal closure) {
    return object_ptr(b, closure);
}

void x64_closure_set_cell(IrBuilder *b, IrVal closure, uint32_t index, IrVal cell) {
    IrVal env = object_ptr(b, closure);
    if (env == IR_NOVAL) return;
    IrInst *slot = ir_gep_const(b, env, (int64_t)x64_closure_cell_offset(index));
    if (slot) ir_store(b, slot->id, cell, 8);
}

IrVal x64_closure_get_cell(IrBuilder *b, IrVal closure, uint32_t index) {
    IrVal env = object_ptr(b, closure);
    if (env == IR_NOVAL) return IR_NOVAL;
    IrInst *slot = ir_gep_const(b, env, (int64_t)x64_closure_cell_offset(index));
    if (!slot) return IR_NOVAL;
    IrInst *cell = ir_load(b, slot->id, IR_T_I64, 8);
    return cell ? cell->id : IR_NOVAL;
}

IrVal x64_closure_cell_new(IrBuilder *b, IrVal init) {
    if (!b || !b->mod || !b->func || !b->block) return IR_NOVAL;
    static const IrType params[1] = {IR_T_I64};
    decl_runtime(b->mod, "tandem_cell_new", IR_T_I64, params, 1);
    IrSig *sig = ir_sig(b->mod, IR_T_I64, 1, params, false);
    IrVal args[1] = {init};
    IrInst *call = ir_call(b, "tandem_cell_new", sig, args, 1, IR_CALL_SAFEPOINT);
    return call ? call->id : IR_NOVAL;
}

IrVal x64_closure_cell_get(IrBuilder *b, IrVal cell) {
    IrVal p = object_ptr(b, cell);
    if (p == IR_NOVAL) return IR_NOVAL;
    IrInst *slot = ir_gep_const(b, p, OFF_CELL_VALUE);
    if (!slot) return IR_NOVAL;
    IrInst *v = ir_load(b, slot->id, IR_T_I64, 8);
    return v ? v->id : IR_NOVAL;
}

void x64_closure_cell_set(IrBuilder *b, IrVal cell, IrVal value) {
    IrVal p = object_ptr(b, cell);
    if (p == IR_NOVAL) return;
    IrInst *slot = ir_gep_const(b, p, OFF_CELL_VALUE);
    if (slot) ir_store(b, slot->id, value, 8);
}

IrVal x64_closure_load_capture(IrBuilder *b, IrVal self, uint32_t index) {
    IrVal cell = x64_closure_get_cell(b, self, index);
    if (cell == IR_NOVAL) return IR_NOVAL;
    return x64_closure_cell_get(b, cell);
}

void x64_closure_store_capture(IrBuilder *b, IrVal self, uint32_t index, IrVal value) {
    IrVal cell = x64_closure_get_cell(b, self, index);
    if (cell == IR_NOVAL) return;
    x64_closure_cell_set(b, cell, value);
}

IrVal x64_closure_call(IrBuilder *b, IrVal closure, const IrVal *args, uint32_t nargs,
                       uint32_t flags) {
    if (!b || !b->mod || !b->func || !b->block) return IR_NOVAL;
    if (nargs > X64_CLOSURE_MAX_ARGS) return IR_NOVAL;
    IrVal env = object_ptr(b, closure);
    if (env == IR_NOVAL) return IR_NOVAL;
    IrVal argc = i32_const(b, (int32_t)nargs);
    if (argc == IR_NOVAL) return IR_NOVAL;
    IrVal v[X64_CLOSURE_PARAMS];
    v[0] = closure;
    v[1] = argc;
    for (uint32_t k = 0; k < X64_CLOSURE_MAX_ARGS; k++) {
        if (k < nargs) {
            v[2 + k] = args[k];
        } else {
            v[2 + k] = i64_const(b, (int64_t)X64_V_UNDEF);
            if (v[2 + k] == IR_NOVAL) return IR_NOVAL;
        }
    }
    IrSig *sig = x64_closure_code_sig(b->mod);
    IrInst *call = ir_calli(b, env, sig, v, X64_CLOSURE_PARAMS,
                            flags | IR_CALL_SAFEPOINT);
    return call ? call->id : IR_NOVAL;
}
