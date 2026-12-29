// The x86-64 System V calling convention and stack frame layout. See the header
// for the model and the frame diagram.

#include "x64_abi.h"

const char *const x64_gp_arg_regs[X64_GP_ARG_COUNT] = {
    "%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"
};
const char *const x64_xmm_arg_regs[X64_XMM_ARG_COUNT] = {
    "%xmm0", "%xmm1", "%xmm2", "%xmm3", "%xmm4", "%xmm5", "%xmm6", "%xmm7"
};
const char *const x64_gp_ret_regs[2] = {"%rax", "%rdx"};
const char *const x64_xmm_ret_regs[2] = {"%xmm0", "%xmm1"};
const char *const x64_callee_saved_regs[5] = {
    "%rbx", "%r12", "%r13", "%r14", "%r15"
};

X64ArgType x64_arg_void(void) {
    X64ArgType t;
    memset(&t, 0, sizeof t);
    t.n_eightbytes = 0;
    return t;
}

X64ArgType x64_arg_int(int bytes) {
    X64ArgType t;
    memset(&t, 0, sizeof t);
    t.n_eightbytes = 1;
    t.cls[0] = X64_CLASS_INTEGER;
    t.size = bytes;
    return t;
}

X64ArgType x64_arg_sse(void) {
    X64ArgType t;
    memset(&t, 0, sizeof t);
    t.n_eightbytes = 1;
    t.cls[0] = X64_CLASS_SSE;
    t.size = 8;
    return t;
}

X64ArgType x64_arg_struct2(X64Class lo, X64Class hi, int bytes) {
    X64ArgType t;
    memset(&t, 0, sizeof t);
    t.n_eightbytes = 2;
    t.cls[0] = lo;
    t.cls[1] = hi;
    t.size = bytes;
    return t;
}

X64ArgType x64_arg_memory(int bytes) {
    X64ArgType t;
    memset(&t, 0, sizeof t);
    t.n_eightbytes = 0;
    t.cls[0] = X64_CLASS_MEMORY;
    t.size = bytes;
    return t;
}

static int round_up8(int n) { return (n + 7) & ~7; }
static int round_up16(int n) { return (n + 15) & ~15; }

static bool arg_needs_memory(const X64ArgType *t) {
    if (t->n_eightbytes == 0) return true;     // an empty aggregate is passed in memory
    if (t->n_eightbytes > 2) return true;
    if (t->size > 16) return true;
    for (int k = 0; k < t->n_eightbytes; k++) {
        if (t->cls[k] == X64_CLASS_MEMORY || t->cls[k] == X64_CLASS_NONE) return true;
    }
    return false;
}

X64RetLoc x64_abi_layout_ret(X64ArgType ret) {
    X64RetLoc r;
    memset(&r, 0, sizeof r);
    if (ret.n_eightbytes == 0 && ret.size == 0 && ret.cls[0] == X64_CLASS_NONE) return r;
    if (arg_needs_memory(&ret)) {
        r.memory = true;
        return r;
    }
    r.n = ret.n_eightbytes;
    for (int k = 0; k < r.n; k++) r.cls[k] = ret.cls[k];
    return r;
}

int x64_abi_layout_call(X64ArgType ret, const X64ArgType *args, int nargs,
                        X64ArgLoc *locs, X64CallLayout *out) {
    memset(out, 0, sizeof *out);
    out->args = locs;
    out->nargs = nargs;
    X64RetLoc rl = x64_abi_layout_ret(ret);
    out->sret = rl.memory;
    int gp = rl.memory ? 1 : 0; // rdi carries the hidden return buffer
    int xmm = 0;
    int sp = 0;
    for (int i = 0; i < nargs; i++) {
        const X64ArgType *t = &args[i];
        X64ArgLoc *l = &locs[i];
        memset(l, 0, sizeof *l);
        l->gp[0] = l->gp[1] = X64_REG_NONE;
        l->xmm[0] = l->xmm[1] = X64_REG_NONE;
        l->stack_off = -1;
        bool memory = arg_needs_memory(t);
        int need_gp = 0, need_xmm = 0;
        if (!memory) {
            for (int k = 0; k < t->n_eightbytes; k++) {
                if (t->cls[k] == X64_CLASS_INTEGER) need_gp++;
                else if (t->cls[k] == X64_CLASS_SSE) need_xmm++;
                else memory = true;
            }
        }
        if (!memory && (gp + need_gp > X64_GP_ARG_COUNT ||
                        xmm + need_xmm > X64_XMM_ARG_COUNT))
            memory = true;
        if (memory) {
            int sz = t->size > 0 ? round_up8(t->size)
                                 : (t->n_eightbytes > 0 ? t->n_eightbytes * 8 : 8);
            l->on_stack = true;
            l->stack_off = sp;
            l->stack_size = sz;
            sp += sz;
        } else {
            for (int k = 0; k < t->n_eightbytes; k++) {
                if (t->cls[k] == X64_CLASS_INTEGER) l->gp[k] = (uint8_t)gp++;
                else l->xmm[k] = (uint8_t)xmm++;
            }
        }
    }
    out->gp_used = gp;
    out->xmm_used = xmm;
    out->stack_bytes = sp;
    out->uses_sse = xmm > 0;
    return sp;
}

int x64_abi_layout_params(X64ArgType ret, const X64ArgType *params, int nparams,
                          X64ParamLoc *locs, X64ParamLayout *out) {
    memset(out, 0, sizeof *out);
    out->params = locs;
    out->nparams = nparams;
    X64RetLoc rl = x64_abi_layout_ret(ret);
    out->sret = rl.memory;
    int gp = rl.memory ? 1 : 0;
    int xmm = 0;
    int sp = 16; // first stack argument sits above the return address and saved rbp
    for (int i = 0; i < nparams; i++) {
        const X64ArgType *t = &params[i];
        X64ParamLoc *l = &locs[i];
        memset(l, 0, sizeof *l);
        l->gp[0] = l->gp[1] = X64_REG_NONE;
        l->xmm[0] = l->xmm[1] = X64_REG_NONE;
        l->stack_off = -1;
        bool memory = arg_needs_memory(t);
        int need_gp = 0, need_xmm = 0;
        if (!memory) {
            for (int k = 0; k < t->n_eightbytes; k++) {
                if (t->cls[k] == X64_CLASS_INTEGER) need_gp++;
                else if (t->cls[k] == X64_CLASS_SSE) need_xmm++;
                else memory = true;
            }
        }
        if (!memory && (gp + need_gp > X64_GP_ARG_COUNT ||
                        xmm + need_xmm > X64_XMM_ARG_COUNT))
            memory = true;
        if (memory) {
            int sz = t->size > 0 ? round_up8(t->size)
                                 : (t->n_eightbytes > 0 ? t->n_eightbytes * 8 : 8);
            l->on_stack = true;
            l->stack_off = sp;
            l->stack_size = sz;
            sp += sz;
        } else {
            for (int k = 0; k < t->n_eightbytes; k++) {
                if (t->cls[k] == X64_CLASS_INTEGER) l->gp[k] = (uint8_t)gp++;
                else l->xmm[k] = (uint8_t)xmm++;
            }
        }
    }
    out->gp_used = gp;
    out->xmm_used = xmm;
    out->stack_bytes = sp - 16;
    return out->stack_bytes;
}

void x64_abi_frame_layout(const X64FrameSpec *spec, X64Frame *out) {
    memset(out, 0, sizeof *out);
    out->slots = spec->slots < 0 ? 0 : spec->slots;
    out->variadic = spec->variadic;
    static const uint8_t order[5] = {X64_SAVE_RBX, X64_SAVE_R12, X64_SAVE_R13,
                                     X64_SAVE_R14, X64_SAVE_R15};
    for (int k = 0; k < 5; k++) {
        if (spec->saved_gp & (1u << k)) out->saved[out->saved_count++] = (uint8_t)k;
    }
    (void)order;
    int saved_bytes = 8 * out->saved_count;
    out->slot_base = saved_bytes + 8;
    int cursor = saved_bytes + 8 * out->slots;
    if (spec->variadic) {
        int base = round_up16(cursor + X64_VARARGS_SAVE_BYTES);
        out->regsave_off = -base; // rbp is 16-aligned, so -base is too
        cursor = base;
    }
    out->frame_size = round_up16(cursor + (spec->call_stack > 0 ? spec->call_stack : 0));
}

int x64_abi_slot_offset(const X64Frame *f, int slot) {
    return -(f->slot_base + 8 * slot);
}

int x64_abi_save_offset(const X64Frame *f, int k) {
    (void)f;
    return -8 * (k + 1);
}

static void emit_varargs_saves(Buf *out, int area_off) {
    for (int i = 0; i < 6; i++) {
        buf_printf(out, "    movq %s, %d(%%rbp)\n", x64_gp_arg_regs[i],
                   area_off + 8 * i);
    }
    for (int i = 0; i < 8; i++) {
        buf_printf(out, "    movaps %s, %d(%%rbp)\n", x64_xmm_arg_regs[i],
                   area_off + X64_VARARGS_GP_BYTES + 16 * i);
    }
}

void x64_abi_emit_prologue(Buf *out, const char *label, const X64Frame *f) {
    buf_printf(out, "%s:\n", label);
    buf_str(out, "    pushq %rbp\n");
    buf_str(out, "    movq %rsp, %rbp\n");
    if (f->frame_size > 0) buf_printf(out, "    subq $%d, %%rsp\n", f->frame_size);
    for (int k = 0; k < f->saved_count; k++) {
        buf_printf(out, "    movq %s, %d(%%rbp)\n",
                   x64_callee_saved_regs[f->saved[k]], x64_abi_save_offset(f, k));
    }
    if (f->variadic && f->regsave_off != 0) emit_varargs_saves(out, f->regsave_off);
}

void x64_abi_emit_epilogue(Buf *out, const X64Frame *f) {
    for (int k = 0; k < f->saved_count; k++) {
        buf_printf(out, "    movq %d(%%rbp), %s\n", x64_abi_save_offset(f, k),
                   x64_callee_saved_regs[f->saved[k]]);
    }
    buf_str(out, "    movq %rbp, %rsp\n");
    buf_str(out, "    popq %rbp\n");
    buf_str(out, "    ret\n");
}

static int mask_count(uint32_t mask) {
    int n = 0;
    for (int k = 0; k < 5; k++) if (mask & (1u << k)) n++;
    return n;
}

void x64_abi_prologue(Buf *out, const char *fn, uint32_t frame_bytes,
                      uint32_t saved_gp_mask, bool variadic) {
    (void)fn;
    buf_str(out, "    pushq %rbp\n");
    buf_str(out, "    movq %rsp, %rbp\n");
    if (frame_bytes > 0) buf_printf(out, "    subq $%u, %%rsp\n", frame_bytes);
    int k = 0;
    for (int i = 0; i < 5; i++) {
        if (!(saved_gp_mask & (1u << i))) continue;
        buf_printf(out, "    movq %s, %d(%%rbp)\n", x64_callee_saved_regs[i],
                   -8 * (++k));
    }
    if (variadic) emit_varargs_saves(out, -(int)frame_bytes);
}

void x64_abi_epilogue(Buf *out, uint32_t frame_bytes, uint32_t saved_gp_mask) {
    (void)frame_bytes;
    (void)mask_count(saved_gp_mask);
    int k = 0;
    for (int i = 0; i < 5; i++) {
        if (!(saved_gp_mask & (1u << i))) continue;
        buf_printf(out, "    movq %d(%%rbp), %s\n", -8 * (++k),
                   x64_callee_saved_regs[i]);
    }
    buf_str(out, "    movq %rbp, %rsp\n");
    buf_str(out, "    popq %rbp\n");
    buf_str(out, "    ret\n");
}

void x64_abi_emit_call(Buf *out, const char *callee, const X64CallLayout *layout,
                       bool variadic) {
    if (variadic) buf_printf(out, "    movl $%d, %%eax\n", layout->xmm_used);
    if (strchr(callee, '@')) buf_printf(out, "    call %s\n", callee);
    else buf_printf(out, "    call %s@PLT\n", callee);
}
