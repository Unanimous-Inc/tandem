// Exception lowering for Tandem's own backend (docs/without-llvm.md, S3).
//
// The own IR has no exception opcode. An exception is the pending-flag pair
// the runtime already uses -- @tandem_exception_flag (i32) and
// @tandem_exception_value (i64) -- and everything else is ordinary IR: the
// lowering emits loads, compares and branches against those two globals, the
// same shape compiler/irgen.c emits today. The x64 emitter needs no exception
// code of its own; x64_eh_after_call() is the hook declared in x64.h and stays
// empty for that reason.
//
// What this unit owns, on top of plain IR:
//   - throw: record the span and park the value in the two globals, then
//     branch to the innermost handler;
//   - the check after any throwing operation: load the flag and branch to the
//     handler when it is set;
//   - catch: the landing pad that takes and clears the pending exception and
//     binds it to the catch variable;
//   - finally: run the finalizer on normal exit, on return/break/continue and
//     while an exception is unwinding, then resume or rethrow;
//   - unwinding out of a function: a lazily created epilogue that returns
//     with the flag still set, so the caller's own check sees it.
//
// The std-tier lowering drives this unit through EhHost: it lowers
// expressions and every statement that is not throw/try/defer, and keeps the
// builder's current block and its terminated state. This unit creates blocks
// and moves the insertion point through the host, so both stay in step.

#ifndef TANDEM_X64_EH_H
#define TANDEM_X64_EH_H

#include "ast.h"
#include "ir.h"

// Why a block left a try region for its finally body. The numbering matches
// FnFinally in irgen.c and the tests in the finally dispatch below.
enum {
    EH_REASON_NORMAL = 0,
    EH_REASON_RETURN = 2,
    EH_REASON_BREAK = 3,
    EH_REASON_CONTINUE = 4
};

typedef struct EhHost EhHost;
typedef struct EhState EhState;

// The lowering context this unit runs on. Every callback is required except
// file_sym (the source path is optional in a library).
struct EhHost {
    void *ud;
    IrModule *mod;
    IrBuilder *b;
    IrFunc *fn;
    // Name of a module global holding the source path bytes (stored into
    // @tandem_exc_file on a throw), or NULL.
    const char *file_sym;

    // Lower an expression to a tagged i64 IR value (the host's own boxing).
    IrVal (*expr)(void *ud, Node *expr);
    // Lower one nested statement. A statement walker routes N_THROW/N_TRY/
    // N_DEFER back into eh_stmt/eh_defer before calling this.
    void (*stmt)(void *ud, Node *st);
    // Whether the current block already ends in a terminator.
    bool (*terminated)(void *ud);
    void (*set_terminated)(void *ud, bool v);
    // Create a block in the function without moving the insertion point. The
    // hint names the block ("catch", "finally", "unwind", "nothrow", ...);
    // the host makes the label unique within the function.
    IrBlock *(*block_new)(void *ud, const char *hint);
    // Move the insertion point to `blk`, which is not terminated.
    void (*use_block)(void *ud, IrBlock *blk);
    // Bind a catch variable to the exception value.
    void (*bind_catch)(void *ud, Sym *sym, IrVal value);
    // Loop nesting at the current point: the number of active break or
    // continue targets, and the innermost one. Used to route a break or
    // continue out of a finally.
    int (*loop_depth)(void *ud, bool is_continue);
    IrBlock *(*loop_target)(void *ud, bool is_continue);
    // Pop the shadow-stack frame the function keeps, if any. Every return
    // this unit emits calls it, so an unwind or a finally keeps the chain
    // balanced.
    void (*frame_pop)(void *ud);
};

// Declares the exception and location globals once per module. The runtime
// defines none of them: a generated program does, the way irgen.c does, and
// the collector is told about @tandem_exception_value by the runtime's own
// root registration.
void eh_module_declare(IrModule *m);

// One state per function being lowered. Handlers and finally regions are
// stacks, innermost last.
EhState *eh_state_new(EhHost *host);
void eh_state_free(EhState *st);

// Lowers one statement when it is N_THROW, N_TRY or N_DEFER. Returns false
// and emits nothing for any other node, so a walker can try this first.
bool eh_stmt(EhState *st, Node *n);

// Lowers a `defer` that is a direct child of a block: the remaining statements
// of the block become the try body and the deferred statement the finalizer,
// so every exit path already runs it (reverse registration order for nested
// defers). `items` is the enclosing block's statements and `at` the defer's
// index.
bool eh_defer(EhState *st, NodeVec *items, int at);

// Emits the pending-exception check after a throwing operation (a call, an
// allocation, an index write): load the flag, branch to the innermost handler
// when it is set, and leave a fresh continuation block current.
void eh_check(EhState *st);

// True when an exit must run an active finally before it can happen.
bool eh_exit_pending(const EhState *st);
// Route a return/break/continue through the innermost finally. `value` is the
// return value for EH_REASON_RETURN (ignored otherwise).
void eh_exit(EhState *st, int reason, IrVal value);

#endif
