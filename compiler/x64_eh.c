// Exception lowering for Tandem's own backend. See x64_eh.h for the model:
// no IR opcode and no x64 emitter code, only ordinary loads, stores, compares
// and branches on the runtime's pending-flag globals.
//
// The control flow below mirrors compiler/irgen.c's emit_try / emit_defer /
// emit_exception_check decision for decision, so a program that runs under
// the LLVM backend and one that runs under the own backend disagree nowhere
// an error case can see.

#include "x64_eh.h"

#include <stdlib.h>
#include <string.h>

// The runtime's boxed `undefined`, the same encoding irgen.c returns from an
// unwind epilogue and stores into @tandem_exception_value.
#define EH_V_UNDEF 0x7FF9000000000003ULL

// x64.h declares this hook for compiler/x64_eh.c and x64.c calls it after
// every call. The checks live in the IR (eh_check), so there is nothing to
// emit here; the symbol exists so the weak pointer in x64.c resolves.
typedef struct X64Ctx X64Ctx;
bool x64_eh_after_call(X64Ctx *ctx, const IrInst *i) {
    (void)ctx;
    (void)i;
    return false;
}

typedef struct EhFinally {
    IrBlock *label;
    IrVal reason; // alloca i32
    IrVal saved;  // alloca i64: the exception parked while the finalizer runs
    IrVal had;    // alloca i32: whether an exception was parked
    int break_depth, continue_depth;
    IrBlock *break_target, *continue_target;
} EhFinally;

struct EhState {
    EhHost *host;
    IrModule *mod;
    IrBuilder *b;
    IrFunc *fn;
    IrBlock **catch; // innermost handler last
    uint32_t ncatch, capcatch;
    EhFinally *fin; // innermost finally last
    uint32_t nfin, capfin;
    IrBlock *unwind; // lazily created: an exception leaves the function
    IrVal retval;    // lazily created alloca for the return value in flight
    bool has_retval;
};

// ---- small emission helpers ----------------------------------------------

static IrVal c_i32(EhState *st, int64_t v) {
    IrInst *i = ir_const_int(st->b, IR_T_I32, v);
    return i ? i->id : IR_NOVAL;
}

static IrVal global_addr(EhState *st, const char *name) {
    IrInst *i = ir_global_addr(st->b, name);
    return i ? i->id : IR_NOVAL;
}

static IrVal load32(EhState *st, const char *name) {
    IrInst *i = ir_load(st->b, global_addr(st, name), IR_T_I32, 4);
    return i ? i->id : IR_NOVAL;
}

static IrVal load64(EhState *st, const char *name) {
    IrInst *i = ir_load(st->b, global_addr(st, name), IR_T_I64, 8);
    return i ? i->id : IR_NOVAL;
}

static void store32(EhState *st, const char *name, IrVal v) {
    ir_store(st->b, global_addr(st, name), v, 4);
}

static void store64(EhState *st, const char *name, IrVal v) {
    ir_store(st->b, global_addr(st, name), v, 8);
}

static void store_ptr(EhState *st, const char *name, IrVal ptr) {
    ir_store(st->b, global_addr(st, name), ptr, 8);
}

static void store_alloca32(EhState *st, IrVal slot, int64_t v) {
    ir_store(st->b, slot, c_i32(st, v), 4);
}

static void done_block(EhState *st) { st->host->set_terminated(st->host->ud, true); }

static void br_to(EhState *st, IrBlock *dest) {
    ir_br(st->b, dest);
    done_block(st);
}

static void use_block(EhState *st, IrBlock *blk) {
    st->host->use_block(st->host->ud, blk);
    st->host->set_terminated(st->host->ud, false);
}

// Allocas belong to the entry block; the builder may be anywhere when a
// handler is first needed.
static IrVal entry_alloca(EhState *st, IrType ty) {
    IrBuilder *b = st->b;
    IrBlock *entry = ir_func_entry(st->fn);
    if (!entry) return IR_NOVAL;
    IrBlock *saved_block = b->block;
    IrInst *saved_before = b->before;
    if (entry->first) ir_builder_before(b, entry->first);
    else ir_builder_at(b, entry);
    IrInst *a = ir_alloca(b, (uint32_t)ir_type_bytes(ty),
                          (uint32_t)ir_type_align(ty));
    b->block = saved_block;
    b->before = saved_before;
    return a ? a->id : IR_NOVAL;
}

static IrType fn_ret_type(const EhState *st) {
    return st->fn->sig ? st->fn->sig->ret : IR_T_I64;
}

static void emit_unwind_ret(EhState *st) {
    EhHost *h = st->host;
    if (h->frame_pop) h->frame_pop(h->ud);
    IrType rt = fn_ret_type(st);
    if (rt == IR_T_VOID) {
        ir_ret_void(st->b);
        return;
    }
    IrVal v;
    if (rt == IR_T_F64) {
        v = ir_const_f64(st->b, 0.0)->id;
    } else if (rt == IR_T_PTR) {
        v = ir_const_null(st->b)->id;
    } else {
        v = ir_const_int(st->b, rt, (int64_t)EH_V_UNDEF)->id;
    }
    ir_ret(st->b, v);
}

// ---- handler stacks -------------------------------------------------------

static void push_catch(EhState *st, IrBlock *target) {
    if (st->ncatch == st->capcatch) {
        st->capcatch = st->capcatch ? st->capcatch * 2 : 8;
        st->catch = (IrBlock **)realloc(st->catch, st->capcatch * sizeof *st->catch);
    }
    st->catch[st->ncatch++] = target;
}

static void pop_catch(EhState *st) {
    if (st->ncatch) st->ncatch--;
}

static void push_fin(EhState *st, EhFinally f) {
    if (st->nfin == st->capfin) {
        st->capfin = st->capfin ? st->capfin * 2 : 4;
        st->fin = (EhFinally *)realloc(st->fin, st->capfin * sizeof *st->fin);
    }
    st->fin[st->nfin++] = f;
}

static void pop_fin(EhState *st) {
    if (st->nfin) st->nfin--;
}

// Where a pending exception goes: the innermost catch or finally in this
// function, or the function's unwind epilogue (a plain return that leaves the
// flag set for the caller's own check).
static IrBlock *exception_target(EhState *st) {
    if (st->ncatch) return st->catch[st->ncatch - 1];
    if (!st->unwind) {
        EhHost *h = st->host;
        st->unwind = h->block_new(h->ud, "unwind");
        IrBuilder *b = st->b;
        IrBlock *saved_block = b->block;
        IrInst *saved_before = b->before;
        bool saved_term = h->terminated(h->ud);
        ir_builder_at(b, st->unwind);
        emit_unwind_ret(st);
        b->block = saved_block;
        b->before = saved_before;
        h->set_terminated(h->ud, saved_term);
    }
    return st->unwind;
}

// If the exception target is the enclosing finally, make sure it dispatches
// as a plain exception once its finalizer has run.
static void reset_finally_reason(EhState *st, IrBlock *target) {
    if (st->nfin && st->fin[st->nfin - 1].label == target)
        store_alloca32(st, st->fin[st->nfin - 1].reason, EH_REASON_NORMAL);
}

// ---- public state ---------------------------------------------------------

void eh_module_declare(IrModule *m) {
    // Program state, as irgen.c defines it: the pending flag and value carry
    // the exception, the here_* pair is the live statement and exc_* the span
    // captured where the throw happened (statements that run while unwinding
    // overwrite here_*). The value starts zero: it is read only after the flag
    // says a throw parked it, and a catch or tandem_exception_take() resets it
    // to the boxed undefined sentinel.
    ir_module_global(m, "tandem_exception_flag", 4, 4, false, false, NULL, 0);
    ir_module_global(m, "tandem_exception_value", 8, 8, false, false, NULL, 0);
    ir_module_global(m, "tandem_here_line", 4, 4, false, false, NULL, 0);
    ir_module_global(m, "tandem_here_col", 4, 4, false, false, NULL, 0);
    ir_module_global(m, "tandem_here_file", 8, 8, false, false, NULL, 0);
    ir_module_global(m, "tandem_exc_line", 4, 4, false, false, NULL, 0);
    ir_module_global(m, "tandem_exc_col", 4, 4, false, false, NULL, 0);
    ir_module_global(m, "tandem_exc_file", 8, 8, false, false, NULL, 0);
}

EhState *eh_state_new(EhHost *host) {
    EhState *st = (EhState *)calloc(1, sizeof *st);
    if (!st) return NULL;
    st->host = host;
    st->mod = host->mod;
    st->b = host->b;
    st->fn = host->fn;
    return st;
}

void eh_state_free(EhState *st) {
    if (!st) return;
    free(st->catch);
    free(st->fin);
    free(st);
}

// ---- checks and exits -----------------------------------------------------

void eh_check(EhState *st) {
    EhHost *h = st->host;
    IrVal flag = load32(st, "tandem_exception_flag");
    IrVal pending = ir_icmp(st->b, IR_ICMP_NE, flag, c_i32(st, 0))->id;
    IrBlock *target = exception_target(st);
    IrBlock *cont = h->block_new(h->ud, "nothrow");
    ir_condbr(st->b, pending, target, cont);
    done_block(st);
    use_block(st, cont);
}

bool eh_exit_pending(const EhState *st) { return st->nfin > 0; }

static IrVal ensure_retval(EhState *st) {
    if (!st->has_retval) {
        st->retval = entry_alloca(st, fn_ret_type(st));
        st->has_retval = true;
    }
    return st->retval;
}

void eh_exit(EhState *st, int reason, IrVal value) {
    if (!st->nfin) return;
    EhFinally *f = &st->fin[st->nfin - 1];
    if (reason == EH_REASON_RETURN) {
        IrType rt = fn_ret_type(st);
        if (rt != IR_T_VOID) {
            IrVal slot = ensure_retval(st);
            ir_store(st->b, slot, value, (uint32_t)ir_type_align(rt));
        }
    }
    store_alloca32(st, f->reason, reason);
    br_to(st, f->label);
}

// ---- throw ----------------------------------------------------------------

static void lower_throw(EhState *st, Node *n) {
    EhHost *h = st->host;
    IrVal v = h->expr(h->ud, n->as.throwStmt.arg);
    if (n->line > 0) {
        store32(st, "tandem_exc_line", c_i32(st, n->line));
        store32(st, "tandem_exc_col", c_i32(st, n->col));
    }
    if (h->file_sym) {
        IrInst *fa = ir_global_addr(st->b, h->file_sym);
        store_ptr(st, "tandem_exc_file", fa ? fa->id : IR_NOVAL);
    }
    store64(st, "tandem_exception_value", v);
    store32(st, "tandem_exception_flag", c_i32(st, 1));
    br_to(st, exception_target(st));
}

// ---- try / catch / finally -----------------------------------------------

// Lowers one protected region. `finalizer_body` is the finally block; for a
// `defer` the host passes the deferred statement here and `body` is the rest
// of the enclosing block (see eh_defer).
static void lower_try_parts(EhState *st, Node *body, Node *handler, Sym *sym,
                            Node *finalizer_body) {
    EhHost *h = st->host;
    bool has_fin = finalizer_body != NULL;
    IrBlock *after = NULL;
    EhFinally ctx;
    memset(&ctx, 0, sizeof ctx);

    if (has_fin) {
        ctx.label = h->block_new(h->ud, "finally");
        ctx.reason = entry_alloca(st, IR_T_I32);
        store_alloca32(st, ctx.reason, EH_REASON_NORMAL);
        ctx.saved = entry_alloca(st, IR_T_I64);
        ctx.had = entry_alloca(st, IR_T_I32);
        ctx.break_depth = h->loop_depth(h->ud, false);
        ctx.continue_depth = h->loop_depth(h->ud, true);
        ctx.break_target = ctx.break_depth ? h->loop_target(h->ud, false) : NULL;
        ctx.continue_target = ctx.continue_depth ? h->loop_target(h->ud, true) : NULL;
        push_fin(st, ctx);
        push_catch(st, ctx.label);
    }

    bool body_live = false;
    if (handler) {
        IrBlock *catch_label = h->block_new(h->ud, "catch");
        push_catch(st, catch_label);
        h->stmt(h->ud, body);
        pop_catch(st);
        body_live = !h->terminated(h->ud);
        if (body_live) {
            if (has_fin) {
                store_alloca32(st, ctx.reason, EH_REASON_NORMAL);
                br_to(st, ctx.label);
            } else {
                if (!after) after = h->block_new(h->ud, "aftertry");
                br_to(st, after);
            }
        }
        use_block(st, catch_label);
        IrVal ex = load64(st, "tandem_exception_value");
        store32(st, "tandem_exception_flag", c_i32(st, 0));
        store64(st, "tandem_exception_value", ir_const_int(st->b, IR_T_I64,
                                                           (int64_t)EH_V_UNDEF)->id);
        if (sym) h->bind_catch(h->ud, sym, ex);
        h->stmt(h->ud, handler);
    } else {
        h->stmt(h->ud, body);
        body_live = !h->terminated(h->ud);
    }

    if (!has_fin) {
        bool live = !h->terminated(h->ud);
        if (live || body_live) {
            if (!after) after = h->block_new(h->ud, "aftertry");
            if (live) br_to(st, after);
            use_block(st, after);
        }
        return;
    }

    pop_catch(st);
    pop_fin(st);

    if (!h->terminated(h->ud)) {
        store_alloca32(st, ctx.reason, EH_REASON_NORMAL);
        br_to(st, ctx.label);
    }

    // Park any exception in flight while the finalizer runs, so that a try
    // inside the finalizer cannot mistake it for its own.
    use_block(st, ctx.label);
    IrVal flag = load32(st, "tandem_exception_flag");
    IrVal pending = ir_icmp(st->b, IR_ICMP_NE, flag, c_i32(st, 0))->id;
    store32(st, "tandem_exception_flag", c_i32(st, 0));
    IrVal saved = load64(st, "tandem_exception_value");
    store64(st, "tandem_exception_value",
            ir_const_int(st->b, IR_T_I64, (int64_t)EH_V_UNDEF)->id);
    ir_store(st->b, ctx.saved, saved, 8);
    IrInst *had = ir_conv(st->b, IR_ZEXT, pending, IR_T_I32);
    ir_store(st->b, ctx.had, had ? had->id : IR_NOVAL, 4);

    h->stmt(h->ud, finalizer_body);

    if (!h->terminated(h->ud)) {
        IrVal nf = load32(st, "tandem_exception_flag");
        IrVal np = ir_icmp(st->b, IR_ICMP_NE, nf, c_i32(st, 0))->id;
        IrBlock *prop = h->block_new(h->ud, "finprop");
        IrBlock *check_saved = h->block_new(h->ud, "finchk");
        ir_condbr(st->b, np, prop, check_saved);
        done_block(st);

        // A new exception from the finalizer wins.
        use_block(st, prop);
        {
            IrBlock *target = exception_target(st);
            reset_finally_reason(st, target);
            br_to(st, target);
        }

        use_block(st, check_saved);
        IrVal hv = ir_load(st->b, ctx.had, IR_T_I32, 4)->id;
        IrVal hb = ir_icmp(st->b, IR_ICMP_NE, hv, c_i32(st, 0))->id;
        IrBlock *rethrow = h->block_new(h->ud, "finrethrow");
        IrBlock *dispatch = h->block_new(h->ud, "findisp");
        ir_condbr(st->b, hb, rethrow, dispatch);
        done_block(st);

        // The exception the finally was entered with continues outward.
        use_block(st, rethrow);
        {
            IrVal sv = ir_load(st->b, ctx.saved, IR_T_I64, 8)->id;
            store64(st, "tandem_exception_value", sv);
            store32(st, "tandem_exception_flag", c_i32(st, 1));
            IrBlock *target = exception_target(st);
            reset_finally_reason(st, target);
            br_to(st, target);
        }

        // Otherwise resume whatever exit entered the finally.
        use_block(st, dispatch);
        IrVal r = ir_load(st->b, ctx.reason, IR_T_I32, 4)->id;
        IrVal is_ret = ir_icmp(st->b, IR_ICMP_EQ, r, c_i32(st, EH_REASON_RETURN))->id;
        IrBlock *ret_blk = h->block_new(h->ud, "finret");
        IrBlock *not_ret = h->block_new(h->ud, "finnret");
        ir_condbr(st->b, is_ret, ret_blk, not_ret);
        done_block(st);

        use_block(st, ret_blk);
        if (st->nfin > 0) {
            EhFinally *outer = &st->fin[st->nfin - 1];
            store_alloca32(st, outer->reason, EH_REASON_RETURN);
            br_to(st, outer->label);
        } else {
            EhHost *h = st->host;
            if (h->frame_pop) h->frame_pop(h->ud);
            IrType rt = fn_ret_type(st);
            if (rt == IR_T_VOID) {
                ir_ret_void(st->b);
            } else {
                IrVal slot = ensure_retval(st);
                IrVal rv = ir_load(st->b, slot, rt,
                                   (uint32_t)ir_type_align(rt))->id;
                ir_ret(st->b, rv);
            }
            done_block(st);
        }

        use_block(st, not_ret);
        IrVal is_brk = ir_icmp(st->b, IR_ICMP_EQ, r,
                               c_i32(st, EH_REASON_BREAK))->id;
        IrBlock *brk_blk = h->block_new(h->ud, "finbrk");
        IrBlock *not_brk = h->block_new(h->ud, "finnbrk");
        ir_condbr(st->b, is_brk, brk_blk, not_brk);
        done_block(st);

        use_block(st, brk_blk);
        if (st->nfin > 0 &&
            ctx.break_depth - 1 < st->fin[st->nfin - 1].break_depth) {
            EhFinally *outer = &st->fin[st->nfin - 1];
            store_alloca32(st, outer->reason, EH_REASON_BREAK);
            br_to(st, outer->label);
        } else {
            if (!ctx.break_target && !after) after = h->block_new(h->ud, "aftertry");
            br_to(st, ctx.break_target ? ctx.break_target : after);
        }

        use_block(st, not_brk);
        IrVal is_cnt = ir_icmp(st->b, IR_ICMP_EQ, r,
                               c_i32(st, EH_REASON_CONTINUE))->id;
        IrBlock *cnt_blk = h->block_new(h->ud, "fincnt");
        IrBlock *norm_blk = h->block_new(h->ud, "finnorm");
        ir_condbr(st->b, is_cnt, cnt_blk, norm_blk);
        done_block(st);

        use_block(st, cnt_blk);
        if (st->nfin > 0 &&
            ctx.continue_depth - 1 < st->fin[st->nfin - 1].continue_depth) {
            EhFinally *outer = &st->fin[st->nfin - 1];
            store_alloca32(st, outer->reason, EH_REASON_CONTINUE);
            br_to(st, outer->label);
        } else {
            if (!ctx.continue_target && !after) after = h->block_new(h->ud, "aftertry");
            br_to(st, ctx.continue_target ? ctx.continue_target : after);
        }

        use_block(st, norm_blk);
    }

    if (!h->terminated(h->ud)) {
        if (!after) after = h->block_new(h->ud, "aftertry");
        br_to(st, after);
    }
    if (after) use_block(st, after);
}

// A defer protects the rest of its block: the remaining statements become the
// try body and the deferred statement the finalizer. Nested defers nest,
// giving reverse registration order.
bool eh_defer(EhState *st, NodeVec *items, int at) {
    if (!items || at < 0 || at >= items->len) return false;
    Node *defer = items->data[at];
    if (!defer || defer->kind != N_DEFER) return false;

    Node rest;
    memset(&rest, 0, sizeof rest);
    rest.kind = N_BLOCK;
    rest.line = defer->line;
    rest.col = defer->col;
    rest.mod = defer->mod;
    for (int i = at + 1; i < items->len; i++) {
        NodeKind kind = items->data[i]->kind;
        if (kind == N_FN_DECL || kind == N_CLASS_DECL || kind == N_IFACE_DECL)
            continue;
        vec_push(rest.as.block.items, items->data[i]);
    }
    lower_try_parts(st, &rest, NULL, NULL, defer->as.deferStmt.body);
    return true;
}

bool eh_stmt(EhState *st, Node *n) {
    if (!n) return false;
    switch (n->kind) {
        case N_THROW:
            lower_throw(st, n);
            return true;
        case N_TRY:
            lower_try_parts(st, n->as.tryStmt.body, n->as.tryStmt.handler,
                            n->as.tryStmt.sym, n->as.tryStmt.finalizer);
            return true;
        case N_DEFER:
            // A defer that is not a direct child of a block runs its body in
            // place, the way irgen.c's emit_stmt does.
            st->host->stmt(st->host->ud, n->as.deferStmt.body);
            return true;
        default:
            return false;
    }
}
