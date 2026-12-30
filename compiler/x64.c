// x86-64 code generation from our own IR (docs/without-llvm.md §2).
//
// The frame-slot backend: every IR value gets a stack slot and every
// instruction is lowered through %rax and %rcx. It is the correctness oracle
// for the linear-scan allocator that comes later.
//
// Assembly is GAS AT&T text written into a Buf.

#include "x64.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

// Optional translation units (docs/without-llvm.md §2 and Tad's split).
extern bool x64_sse_emit(X64Ctx *ctx, const IrInst *i) __attribute__((weak));
extern bool x64_rt_lower_call(X64Ctx *ctx, const IrInst *i, char *err, size_t errcap)
    __attribute__((weak));
extern bool x64_closure_emit_call(X64Ctx *ctx, const IrInst *i) __attribute__((weak));
extern bool x64_eh_after_call(X64Ctx *ctx, const IrInst *i) __attribute__((weak));
extern bool x64_gc_safepoint(X64Ctx *ctx, const IrInst *i) __attribute__((weak));
extern void x64_gc_module_begin(void) __attribute__((weak));
extern void x64_gc_module_end(X64Ctx *ctx) __attribute__((weak));
extern bool x64_coro_emit(X64Ctx *ctx, const IrInst *i) __attribute__((weak));
extern bool x64_strcol_emit(X64Ctx *ctx, const IrInst *i) __attribute__((weak));
extern bool x64_cabi_enter(X64Ctx *ctx, const IrFunc *fn) __attribute__((weak));
extern bool x64_layout_emit(X64Ctx *ctx, const IrInst *i) __attribute__((weak));

static const char *gp_arg_regs[6] = {"%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"};
static const char *fp_arg_regs[8] = {"%xmm0", "%xmm1", "%xmm2", "%xmm3",
                                     "%xmm4", "%xmm5", "%xmm6", "%xmm7"};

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

void x64_load_slot(X64Ctx *ctx, IrVal v, const char *reg) {
    x64_line(ctx, "\tmovq %lld(%%rbp), %s", (long long)x64_slot(ctx, v), reg);
}

void x64_store_slot(X64Ctx *ctx, IrVal v, const char *reg) {
    x64_line(ctx, "\tmovq %s, %lld(%%rbp)", reg, (long long)x64_slot(ctx, v));
}

int x64_new_label(X64Ctx *ctx) { return ctx->label_seq++; }

// ---- labels ---------------------------------------------------------------

static void fn_prefix(const char *name, char *buf, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; name[i] && j + 1 < cap; i++) {
        char c = name[i];
        buf[j++] = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_')
                       ? c
                       : '_';
    }
    buf[j] = 0;
}

static void block_label(const X64Ctx *ctx, const IrBlock *b, char *buf, size_t cap) {
    char pfx[128];
    fn_prefix(ctx->fn->name, pfx, sizeof pfx);
    snprintf(buf, cap, ".Lx64_%s_bb%d", pfx, b->id);
}

// ---- value frame layout ---------------------------------------------------

static uint32_t align_up(uint32_t n, uint32_t a) { return (n + a - 1) & ~(a - 1); }

static void layout_slots(X64Ctx *ctx) {
    const IrFunc *f = ctx->fn;
    ctx->nslots = f->nvalues ? f->nvalues : 1;
    ctx->slot = (int64_t *)calloc(ctx->nslots, sizeof(int64_t));
    uint32_t off = 0;
    for (uint32_t v = 0; v < f->nvalues; v++) {
        const IrInst *d = f->values[v].def;
        if (d && d->op == IR_ALLOCA) {
            uint32_t size = d->u.alloca.bytes < 8 ? 8 : align_up(d->u.alloca.bytes, 16);
            off += size;
            // The alloca's value (the region's address) is stored in its own
            // 8-byte slot; the region itself sits 8 bytes above that slot.
            off += 8;
            ctx->slot[v] = -(int64_t)off;
            continue;
        }
        off += 8;
        ctx->slot[v] = -(int64_t)off;
    }
    ctx->frame_bytes = align_up(off, 16);
}

static void free_slots(X64Ctx *ctx) {
    free(ctx->slot);
    ctx->slot = NULL;
    ctx->nslots = 0;
}

// ---- helpers --------------------------------------------------------------

static bool is_float_type(IrType t) { return t == IR_T_F64; }

static const char *cc_for_pred(IrPred p) {
    switch (p) {
        case IR_ICMP_EQ: return "e";
        case IR_ICMP_NE: return "ne";
        case IR_ICMP_SLT: return "l";
        case IR_ICMP_SLE: return "le";
        case IR_ICMP_SGT: return "g";
        case IR_ICMP_SGE: return "ge";
        case IR_ICMP_ULT: return "b";
        case IR_ICMP_ULE: return "be";
        case IR_ICMP_UGT: return "a";
        case IR_ICMP_UGE: return "ae";
        default: return "e";
    }
}

// Parallel phi copies on the edge from `from` to `to`.
static void emit_phi_copies(X64Ctx *ctx, const IrBlock *from, const IrBlock *to) {
    if (!to) return;
    uint32_t n = 0;
    for (const IrInst *i = to->first; i && i->op == IR_PHI; i = i->next) n++;
    if (n == 0) return;
    const IrInst **phis = (const IrInst **)malloc(n * sizeof(*phis));
    if (!phis) return;
    uint32_t k = 0;
    for (const IrInst *i = to->first; i && i->op == IR_PHI; i = i->next) phis[k++] = i;
    // Push every incoming value first, then pop in reverse so a swap of two
    // phis does not clobber a source.
    for (k = 0; k < n; k++) {
        const IrInst *i = phis[k];
        for (uint32_t a = 0; a < i->u.phi.narms; a++) {
            if (i->u.phi.arms[a].block == from) {
                x64_load_slot(ctx, i->u.phi.arms[a].val, "%rax");
                x64_line(ctx, "\tpushq %%rax");
                break;
            }
        }
    }
    for (k = n; k-- > 0;) {
        const IrInst *i = phis[k];
        x64_line(ctx, "\tpopq %%rax");
        x64_store_slot(ctx, i->id, "%rax");
    }
    free(phis);
}

static void emit_int_const(X64Ctx *ctx, const IrInst *i) {
    int64_t v = i->u.c.i;
    if (i->type == IR_T_PTR && i->u.c.is_null) {
        x64_line(ctx, "\txorl %%eax, %%eax");
    } else if (i->type == IR_T_I32) {
        int32_t v32;
        uint32_t raw = (uint32_t)v;
        memcpy(&v32, &raw, sizeof v32);
        x64_line(ctx, "\tmovl $%d, %%eax", v32);
    } else if (v >= -2147483648LL && v <= 2147483647LL) {
        x64_line(ctx, "\tmovq $%lld, %%rax", (long long)v);
    } else {
        x64_line(ctx, "\tmovabsq $%lld, %%rax", (long long)v);
    }
    x64_store_slot(ctx, i->id, "%rax");
}

static int mem_store_suffix(IrType t) {
    switch (t) {
        case IR_T_I1:
        case IR_T_I8: return 1;
        case IR_T_I16: return 2;
        case IR_T_I32: return 4;
        default: return 8;
    }
}

static void emit_load(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.load.ptr, "%rax");
    switch (i->type) {
        case IR_T_I1:
        case IR_T_I8: x64_line(ctx, "\tmovzbq (%%rax), %%rax"); break;
        case IR_T_I16: x64_line(ctx, "\tmovzwq (%%rax), %%rax"); break;
        case IR_T_I32: x64_line(ctx, "\tmovslq (%%rax), %%rax"); break;
        default: x64_line(ctx, "\tmovq (%%rax), %%rax"); break;
    }
    x64_store_slot(ctx, i->id, "%rax");
}

static void emit_store(X64Ctx *ctx, const IrInst *i) {
    x64_load_slot(ctx, i->u.store.val, "%rcx");
    x64_load_slot(ctx, i->u.store.ptr, "%rax");
    switch (mem_store_suffix(i->u.store.val ? ir_val_type(ctx->fn, i->u.store.val) : IR_T_I64)) {
        case 1: x64_line(ctx, "\tmovb %%cl, (%%rax)"); break;
        case 2: x64_line(ctx, "\tmovw %%cx, (%%rax)"); break;
        case 4: x64_line(ctx, "\tmovl %%ecx, (%%rax)"); break;
        default: x64_line(ctx, "\tmovq %%rcx, (%%rax)"); break;
    }
}

static void emit_binary(X64Ctx *ctx, const IrInst *i) {
    if (is_float_type(i->type)) {
        if (x64_sse_emit && x64_sse_emit(ctx, i)) return;
        x64_line(ctx, "\t# unsupported f64 op %d", (int)i->op);
        return;
    }
    IrOp op = i->op;
    if (i->type == IR_T_I32) {
        x64_line(ctx, "\tmovl %lld(%%rbp), %%eax",
                 (long long)x64_slot(ctx, i->u.bin.a));
        x64_line(ctx, "\tmovl %lld(%%rbp), %%ecx",
                 (long long)x64_slot(ctx, i->u.bin.b));
        switch (op) {
            case IR_ADD: x64_line(ctx, "\taddl %%ecx, %%eax"); break;
            case IR_SUB: x64_line(ctx, "\tsubl %%ecx, %%eax"); break;
            case IR_MUL: x64_line(ctx, "\timull %%ecx, %%eax"); break;
            case IR_AND: x64_line(ctx, "\tandl %%ecx, %%eax"); break;
            case IR_OR: x64_line(ctx, "\torl %%ecx, %%eax"); break;
            case IR_XOR: x64_line(ctx, "\txorl %%ecx, %%eax"); break;
            case IR_SHL: x64_line(ctx, "\tsall %%cl, %%eax"); break;
            case IR_LSHR: x64_line(ctx, "\tshrl %%cl, %%eax"); break;
            case IR_ASHR: x64_line(ctx, "\tsarl %%cl, %%eax"); break;
            case IR_SDIV:
            case IR_SREM:
                x64_line(ctx, "\tcltd");
                x64_line(ctx, "\tidivl %%ecx");
                if (op == IR_SREM) x64_line(ctx, "\tmovl %%edx, %%eax");
                break;
            case IR_UDIV:
            case IR_UREM:
                x64_line(ctx, "\txorl %%edx, %%edx");
                x64_line(ctx, "\tdivl %%ecx");
                if (op == IR_UREM) x64_line(ctx, "\tmovl %%edx, %%eax");
                break;
            default: break;
        }
        x64_store_slot(ctx, i->id, "%rax");
        return;
    }
    x64_load_slot(ctx, i->u.bin.a, "%rax");
    x64_load_slot(ctx, i->u.bin.b, "%rcx");
    switch (op) {
        case IR_ADD: x64_line(ctx, "\taddq %%rcx, %%rax"); break;
        case IR_SUB: x64_line(ctx, "\tsubq %%rcx, %%rax"); break;
        case IR_MUL: x64_line(ctx, "\timulq %%rcx, %%rax"); break;
        case IR_AND: x64_line(ctx, "\tandq %%rcx, %%rax"); break;
        case IR_OR: x64_line(ctx, "\torq %%rcx, %%rax"); break;
        case IR_XOR: x64_line(ctx, "\txorq %%rcx, %%rax"); break;
        case IR_SHL: x64_line(ctx, "\tsalq %%cl, %%rax"); break;
        case IR_LSHR: x64_line(ctx, "\tshrq %%cl, %%rax"); break;
        case IR_ASHR: x64_line(ctx, "\tsarq %%cl, %%rax"); break;
        case IR_SDIV:
        case IR_SREM:
            x64_line(ctx, "\tcqto");
            x64_line(ctx, "\tidivq %%rcx");
            if (op == IR_SREM) x64_line(ctx, "\tmovq %%rdx, %%rax");
            break;
        case IR_UDIV:
        case IR_UREM:
            x64_line(ctx, "\txorl %%edx, %%edx");
            x64_line(ctx, "\tdivq %%rcx");
            if (op == IR_UREM) x64_line(ctx, "\tmovq %%rdx, %%rax");
            break;
        default: break;
    }
    x64_store_slot(ctx, i->id, "%rax");
}

static void emit_icmp(X64Ctx *ctx, const IrInst *i) {
    IrType ct = ir_val_type(ctx->fn, i->u.cmp.a);
    if (ct == IR_T_I32) {
        x64_line(ctx, "\tmovl %lld(%%rbp), %%eax",
                 (long long)x64_slot(ctx, i->u.cmp.a));
        x64_line(ctx, "\tmovl %lld(%%rbp), %%ecx",
                 (long long)x64_slot(ctx, i->u.cmp.b));
        x64_line(ctx, "\tcmpl %%ecx, %%eax");
        x64_line(ctx, "\tset%s %%al", cc_for_pred(i->u.cmp.pred));
        x64_line(ctx, "\tmovzbl %%al, %%eax");
        x64_store_slot(ctx, i->id, "%rax");
        return;
    }
    x64_load_slot(ctx, i->u.cmp.a, "%rax");
    x64_load_slot(ctx, i->u.cmp.b, "%rcx");
    x64_line(ctx, "\tcmpq %%rcx, %%rax");
    x64_line(ctx, "\tset%s %%al", cc_for_pred(i->u.cmp.pred));
    x64_line(ctx, "\tmovzbq %%al, %%rax");
    x64_store_slot(ctx, i->id, "%rax");
}

static void emit_conv(X64Ctx *ctx, const IrInst *i) {
    if (i->type == IR_T_F64 || i->u.conv.v < ctx->nslots) {
        // f64 conversions belong to the SSE unit when present.
        if (x64_sse_emit && (i->type == IR_T_F64)) {
            if (x64_sse_emit(ctx, i)) return;
        }
    }
    x64_load_slot(ctx, i->u.conv.v, "%rax");
    switch (i->op) {
        case IR_TRUNC: {
            int bits = ir_type_bits(i->type);
            if (bits == 32) {
                x64_line(ctx, "\tmovl %%eax, %%eax");
            } else if (bits > 0 && bits < 64) {
                uint64_t mask = (1ULL << bits) - 1;
                x64_line(ctx, "\tmovabsq $%llu, %%rcx", (unsigned long long)mask);
                x64_line(ctx, "\tandq %%rcx, %%rax");
            }
            break;
        }
        case IR_ZEXT: {
            int bits = ir_type_bits(ir_val_type(ctx->fn, i->u.conv.v));
            if (bits == 1 || bits == 8) x64_line(ctx, "\tmovzbq %%al, %%rax");
            else if (bits == 16) x64_line(ctx, "\tmovzwq %%ax, %%rax");
            else if (bits == 32) x64_line(ctx, "\tmovl %%eax, %%eax");
            break;
        }
        case IR_SEXT: {
            int bits = ir_type_bits(ir_val_type(ctx->fn, i->u.conv.v));
            if (bits == 1) {
                x64_line(ctx, "\tandq $1, %%rax");
                x64_line(ctx, "\tnegq %%rax");
            } else if (bits == 8) x64_line(ctx, "\tmovsbq %%al, %%rax");
            else if (bits == 16) x64_line(ctx, "\tmovswq %%ax, %%rax");
            else if (bits == 32) x64_line(ctx, "\tmovslq %%eax, %%rax");
            break;
        }
        default:
            if (x64_sse_emit && x64_sse_emit(ctx, i)) return;
            break;
    }
    x64_store_slot(ctx, i->id, "%rax");
}

// ---- calls ----------------------------------------------------------------

// Generic System V call. Args are classified per SysV: integer/pointer in
// rdi..r9, f64 in xmm0..xmm7, overflow onto the stack in order, with the
// stack 16-byte aligned before the call.
static void emit_call(X64Ctx *ctx, const IrInst *i) {
    const IrSig *sig = i->u.call.sig;
    uint32_t nargs = i->u.call.nargs;

    if (i->op == IR_CALLI && x64_closure_emit_call && x64_closure_emit_call(ctx, i)) return;

    uint32_t n_gp = 0, n_fp = 0;
    uint32_t stack_count = 0;
    // First pass: which arguments go on the stack.
    bool *on_stack = nargs ? (bool *)calloc(nargs, sizeof(bool)) : NULL;
    IrType *atypes = nargs ? (IrType *)calloc(nargs, sizeof(IrType)) : NULL;
    for (uint32_t k = 0; k < nargs; k++) {
        IrType t = ir_val_type(ctx->fn, i->u.call.args[k]);
        if (sig && k < sig->nparams) t = sig->params[k];
        atypes[k] = t;
        if (t == IR_T_F64) {
            if (n_fp < 8) n_fp++;
            else { on_stack[k] = true; stack_count++; }
        } else {
            if (n_gp < 6) n_gp++;
            else { on_stack[k] = true; stack_count++; }
        }
    }
    uint32_t stack_bytes = stack_count * 8;
    uint32_t pad = (stack_bytes % 16) ? 8 : 0;
    if (stack_bytes + pad) x64_line(ctx, "\tsubq $%u, %%rsp", stack_bytes + pad);

    // Stack slots in argument order starting at 0(%rsp).
    uint32_t sp = 0;
    for (uint32_t k = 0; k < nargs; k++) {
        if (!on_stack[k]) continue;
        x64_load_slot(ctx, i->u.call.args[k], "%rax");
        x64_line(ctx, "\tmovq %%rax, %u(%%rsp)", sp * 8);
        sp++;
    }

    // Register arguments, in order, sharing each register class separately.
    uint32_t gp = 0, fp = 0;
    // For an indirect call load the callee into %r11 before argument setup.
    if (i->op == IR_CALLI) x64_load_slot(ctx, i->u.call.callee_val, "%r11");
    for (uint32_t k = 0; k < nargs; k++) {
        if (on_stack[k]) continue;
        if (atypes[k] == IR_T_F64) {
            x64_load_slot(ctx, i->u.call.args[k], "%rax");
            x64_line(ctx, "\tmovq %%rax, %s", fp_arg_regs[fp++]);
        } else {
            x64_load_slot(ctx, i->u.call.args[k], gp_arg_regs[gp++]);
        }
    }
    if (sig && sig->variadic) x64_line(ctx, "\tmovl $%u, %%eax", fp);

    if (i->op == IR_CALLI) {
        x64_line(ctx, "\tcall *%%r11");
    } else {
        x64_line(ctx, "\tcall %s", i->u.call.callee);
    }
    if (stack_bytes + pad) x64_line(ctx, "\taddq $%u, %%rsp", stack_bytes + pad);

    if (i->type == IR_T_F64) {
        if (x64_sse_emit) {
            x64_line(ctx, "\tmovq %%xmm0, %%rax");
            x64_store_slot(ctx, i->id, "%rax");
        } else {
            x64_line(ctx, "\tmovq %%xmm0, %%rax");
            x64_store_slot(ctx, i->id, "%rax");
        }
    } else if (i->type != IR_T_VOID) {
        x64_store_slot(ctx, i->id, "%rax");
    }
    free(on_stack);
    free(atypes);
}

// ---- function prologue / body ---------------------------------------------

static void emit_prologue(X64Ctx *ctx, const IrFunc *f) {
    x64_line(ctx, "\t.text");
    if (!f->is_internal) x64_line(ctx, "\t.globl %s", f->name);
    x64_line(ctx, "\t.type %s, @function", f->name);
    x64_line(ctx, "%s:", f->name);
    x64_line(ctx, "\tpushq %%rbp");
    x64_line(ctx, "\tmovq %%rsp, %%rbp");
    if (ctx->frame_bytes) x64_line(ctx, "\tsubq $%u, %%rsp", ctx->frame_bytes);
    if (x64_cabi_enter) x64_cabi_enter(ctx, f);
    uint32_t gp = 0, fp = 0, stk = 0;
    for (uint32_t k = 0; k < f->nparams; k++) {
        IrType pt = k < f->sig->nparams ? f->sig->params[k] : IR_T_I64;
        bool on_stack = (pt == IR_T_F64) ? (fp >= 8) : (gp >= 6);
        if (on_stack) {
            x64_line(ctx, "\tmovq %u(%%rbp), %%rax", 16 + stk * 8);
            x64_store_slot(ctx, k, "%rax");
            stk++;
        } else if (pt == IR_T_F64) {
            x64_line(ctx, "\tmovq %s, %lld(%%rbp)", fp_arg_regs[fp++],
                     (long long)x64_slot(ctx, k));
        } else {
            x64_line(ctx, "\tmovq %s, %lld(%%rbp)", gp_arg_regs[gp++],
                     (long long)x64_slot(ctx, k));
        }
    }
}

static void emit_epilogue_line(X64Ctx *ctx) {
    x64_line(ctx, "\tmovq %%rbp, %%rsp");
    x64_line(ctx, "\tpopq %%rbp");
    x64_line(ctx, "\tret");
}

static void emit_terminator(X64Ctx *ctx, const IrInst *i, const IrBlock *cur,
                            const char *prefix) {
    switch (i->op) {
        case IR_BR: {
            char lbl[160];
            emit_phi_copies(ctx, cur, i->u.br.dest);
            block_label(ctx, i->u.br.dest, lbl, sizeof lbl);
            x64_line(ctx, "\tjmp %s", lbl);
            break;
        }
        case IR_CONDBR: {
            char lt[160], lf[160], lfpath[160];
            x64_load_slot(ctx, i->u.condbr.cond, "%rax");
            x64_line(ctx, "\ttestq %%rax, %%rax");
            block_label(ctx, i->u.condbr.t, lt, sizeof lt);
            block_label(ctx, i->u.condbr.f, lf, sizeof lf);
            snprintf(lfpath, sizeof lfpath, ".Lx64_%s_f%d", prefix, x64_new_label(ctx));
            x64_line(ctx, "\tjz %s", lfpath);
            emit_phi_copies(ctx, cur, i->u.condbr.t);
            x64_line(ctx, "\tjmp %s", lt);
            x64_line(ctx, "%s:", lfpath);
            emit_phi_copies(ctx, cur, i->u.condbr.f);
            x64_line(ctx, "\tjmp %s", lf);
            break;
        }
        case IR_SWITCH: {
            uint32_t n = i->u.sw.ncases;
            char *labs = n ? (char *)calloc(n, 192) : NULL;
            IrType swt = ir_val_type(ctx->fn, i->u.sw.val);
            if (swt == IR_T_I32) {
                x64_line(ctx, "\tmovl %lld(%%rbp), %%eax",
                         (long long)x64_slot(ctx, i->u.sw.val));
            } else {
                x64_load_slot(ctx, i->u.sw.val, "%rax");
            }
            for (uint32_t k = 0; k < n; k++) {
                char *l = labs + k * 192;
                snprintf(l, 192, ".Lx64_%s_s%d", prefix, x64_new_label(ctx));
                if (swt == IR_T_I32) {
                    int32_t key32;
                    uint32_t raw = (uint32_t)i->u.sw.cases[k].key;
                    memcpy(&key32, &raw, sizeof key32);
                    x64_line(ctx, "\tmovl $%d, %%ecx", key32);
                    x64_line(ctx, "\tcmpl %%ecx, %%eax");
                } else {
                    x64_line(ctx, "\tmovabsq $%lld, %%rcx",
                             (long long)i->u.sw.cases[k].key);
                    x64_line(ctx, "\tcmpq %%rcx, %%rax");
                }
                x64_line(ctx, "\tje %s", l);
            }
            {
                char def[160];
                emit_phi_copies(ctx, cur, i->u.sw.def);
                block_label(ctx, i->u.sw.def, def, sizeof def);
                x64_line(ctx, "\tjmp %s", def);
            }
            for (uint32_t k = 0; k < n; k++) {
                char dest[160];
                x64_line(ctx, "%s:", labs + k * 192);
                emit_phi_copies(ctx, cur, i->u.sw.cases[k].dest);
                block_label(ctx, i->u.sw.cases[k].dest, dest, sizeof dest);
                x64_line(ctx, "\tjmp %s", dest);
            }
            free(labs);
            break;
        }
        case IR_RET: {
            if (i->u.ret.val != IR_NOVAL) {
                if (ir_val_type(ctx->fn, i->u.ret.val) == IR_T_F64) {
                    x64_load_slot(ctx, i->u.ret.val, "%rax");
                    x64_line(ctx, "\tmovq %%rax, %%xmm0");
                } else {
                    x64_load_slot(ctx, i->u.ret.val, "%rax");
                }
            }
            emit_epilogue_line(ctx);
            break;
        }
        case IR_UNREACHABLE:
            x64_line(ctx, "\tud2");
            break;
        default:
            break;
    }
}

bool x64_emit_func(X64Ctx *ctx, const IrFunc *fn) {
    ctx->fn = fn;
    layout_slots(ctx);
    emit_prologue(ctx, fn);

    char prefix[128];
    fn_prefix(fn->name, prefix, sizeof prefix);

    for (uint32_t bi = 0; bi < fn->nblocks; bi++) {
        const IrBlock *b = fn->blocks[bi];
        char lbl[160];
        block_label(ctx, b, lbl, sizeof lbl);
        x64_line(ctx, "%s:", lbl);
        for (const IrInst *i = b->first; i; i = i->next) {
            IrOp op = i->op;
            if (op == IR_PHI) continue;
            if (ir_op_is_terminator(op)) {
                emit_terminator(ctx, i, b, prefix);
                continue;
            }
            if (x64_coro_emit && x64_coro_emit(ctx, i)) continue;
            if (x64_layout_emit && x64_layout_emit(ctx, i)) continue;
            if (x64_strcol_emit && x64_strcol_emit(ctx, i)) continue;
            switch (op) {
                case IR_CONST:
                    if (i->type == IR_T_F64 && x64_sse_emit && x64_sse_emit(ctx, i))
                        break;
                    emit_int_const(ctx, i);
                    break;
                case IR_ADD: case IR_SUB: case IR_MUL:
                case IR_SDIV: case IR_UDIV: case IR_SREM: case IR_UREM:
                case IR_AND: case IR_OR: case IR_XOR:
                case IR_SHL: case IR_LSHR: case IR_ASHR:
                    emit_binary(ctx, i);
                    break;
                case IR_NEG:
                    if (i->type == IR_T_I32) {
                        x64_line(ctx, "\tmovl %lld(%%rbp), %%eax",
                                 (long long)x64_slot(ctx, i->u.bin.a));
                        x64_line(ctx, "\tnegl %%eax");
                    } else {
                        x64_load_slot(ctx, i->u.bin.a, "%rax");
                        x64_line(ctx, "\tnegq %%rax");
                    }
                    x64_store_slot(ctx, i->id, "%rax");
                    break;
                case IR_ICMP:
                    emit_icmp(ctx, i);
                    break;
                case IR_TRUNC: case IR_ZEXT: case IR_SEXT:
                case IR_SITOFP: case IR_UITOFP: case IR_FPTOSI: case IR_FPTOUI:
                case IR_INTOP: case IR_PTRTOI:
                    emit_conv(ctx, i);
                    break;
                case IR_ALLOCA:
                    x64_line(ctx, "\tleaq %lld(%%rbp), %%rax",
                             (long long)(x64_slot(ctx, i->id) + 8));
                    x64_store_slot(ctx, i->id, "%rax");
                    break;
                case IR_LOAD:
                    if (i->type == IR_T_F64 && x64_sse_emit && x64_sse_emit(ctx, i))
                        break;
                    emit_load(ctx, i);
                    break;
                case IR_STORE:
                    if (ir_val_type(ctx->fn, i->u.store.val) == IR_T_F64 && x64_sse_emit &&
                        x64_sse_emit(ctx, i))
                        break;
                    emit_store(ctx, i);
                    break;
                case IR_GEP:
                    x64_load_slot(ctx, i->u.gep.base, "%rax");
                    x64_load_slot(ctx, i->u.gep.off, "%rcx");
                    x64_line(ctx, "\taddq %%rcx, %%rax");
                    x64_store_slot(ctx, i->id, "%rax");
                    break;
                case IR_GLOBAL:
                    x64_line(ctx, "\tleaq %s(%%rip), %%rax", i->u.global.name);
                    x64_store_slot(ctx, i->id, "%rax");
                    break;
                case IR_MEMCPY:
                    x64_load_slot(ctx, i->u.memcpy.dst, "%rdi");
                    x64_load_slot(ctx, i->u.memcpy.src, "%rsi");
                    x64_load_slot(ctx, i->u.memcpy.len, "%rdx");
                    x64_line(ctx, "\tcall memcpy");
                    break;
                case IR_MEMSET:
                    x64_load_slot(ctx, i->u.memset.dst, "%rdi");
                    x64_load_slot(ctx, i->u.memset.val, "%rsi");
                    x64_load_slot(ctx, i->u.memset.len, "%rdx");
                    x64_line(ctx, "\tcall memset");
                    break;
                case IR_CALL:
                case IR_CALLI: {
                    if (x64_gc_safepoint) x64_gc_safepoint(ctx, i);
                    bool handled = false;
                    if (x64_rt_lower_call) {
                        char err[160] = {0};
                        if (x64_rt_lower_call(ctx, i, err, sizeof err)) {
                            handled = true;
                            if (i->type != IR_T_VOID && i->type != IR_T_F64)
                                x64_store_slot(ctx, i->id, "%rax");
                        }
                    }
                    if (!handled) emit_call(ctx, i);
                    if (x64_eh_after_call) x64_eh_after_call(ctx, i);
                    break;
                }
                default:
                    if (x64_sse_emit && x64_sse_emit(ctx, i)) break;
                    x64_line(ctx, "\t# x64: unhandled op %s", ir_op_name(op));
                    break;
            }
        }
    }
    x64_line(ctx, "\t.size %s, .-%s", fn->name, fn->name);
    free_slots(ctx);
    return true;
}

// ---- module ---------------------------------------------------------------

static void emit_globals(X64Ctx *ctx, const IrModule *m) {
    for (const IrGlobal *g = m->globals; g; g = g->next) {
        if (g->is_extern) continue;
        if (g->is_const) x64_line(ctx, "\t.section .rodata");
        else if (!g->init) x64_line(ctx, "\t.bss");
        else x64_line(ctx, "\t.data");
        if (!g->is_internal) x64_line(ctx, "\t.globl %s", g->name);
        if (g->align) x64_line(ctx, "\t.balign %u", g->align);
        x64_line(ctx, "\t.type %s, @object", g->name);
        x64_line(ctx, "\t.size %s, %llu", g->name, (unsigned long long)g->size);
        x64_line(ctx, "%s:", g->name);
        if (!g->init) {
            x64_line(ctx, "\t.zero %llu", (unsigned long long)g->size);
            continue;
        }
        uint32_t n = g->init_len;
        for (uint32_t k = 0; k < n; k++) {
            if (k % 16 == 0) x64_line(ctx, "\t.byte "); // no-op marker replaced below
        }
        // Emit bytes in groups of 16 on one line.
        for (uint32_t k = 0; k < n;) {
            Buf line;
            buf_init(&line);
            buf_str(&line, "\t.byte ");
            uint32_t end = k + 16 < n ? k + 16 : n;
            for (uint32_t j = k; j < end; j++) {
                if (j > k) buf_str(&line, ",");
                buf_printf(&line, "%u", (unsigned)g->init[j]);
            }
            buf_str(&line, "\n");
            if (line.data) buf_add(ctx->out, line.data, line.len);
            free(line.data);
            k = end;
        }
        if (g->size > n) x64_line(ctx, "\t.zero %llu", (unsigned long long)(g->size - n));
    }
}

bool x64_emit_module_mode(const IrModule *m, Buf *out, bool local_gc) {
    X64Ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.out = out;
    ctx.mod = m;
    ctx.local_gc = local_gc;
    x64_line(&ctx, "\t.file \"<tandem-own>\"");
    if (x64_gc_module_begin) x64_gc_module_begin();
    emit_globals(&ctx, m);
    for (const IrFunc *f = m->funcs; f; f = f->next) {
        if (f->is_decl) continue;
        if (!x64_emit_func(&ctx, f)) return false;
    }
    if (x64_gc_module_end) x64_gc_module_end(&ctx);
    x64_line(&ctx, "\t.section .note.GNU-stack,\"\",@progbits");
    return true;
}

bool x64_emit_module(const IrModule *m, Buf *out) {
    return x64_emit_module_mode(m, out, false);
}
