// Unit test for compiler/x64_eh.c: the exception lowering of the own backend.
//
// Builds small functions in the own IR through the host interface and checks
// the emitted IR text and its structure: a throw parks the value and branches
// to the handler, a catch landing pad takes and clears it, a finally runs on
// normal exit and on unwind, an exit inside a try runs the finally first, and
// an uncaught throw leaves through a returning unwind block.
//
//   cc -std=c11 -Icompiler tests/eh_unit.c compiler/x64_eh.c compiler/ir.c

#include "../compiler/ast.h"
#include "../compiler/ir.h"
#include "../compiler/x64_eh.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            fails++;                                                         \
        }                                                                    \
    } while (0)

static bool has(const char *text, const char *needle) {
    return text && strstr(text, needle) != NULL;
}

// Whatever we emit must read back through the canonical text parser and print
// the same bytes: the text form is the contract the verifier tests against.
static void round_trips(const IrModule *m) {
    char *text = ir_module_text(m);
    IrParseError err;
    memset(&err, 0, sizeof err);
    IrModule *back = ir_parse_module(text, &err);
    if (!back) {
        fprintf(stderr, "FAIL parse: line %d: %s\n", err.line, err.msg);
        fails++;
        free(text);
        return;
    }
    char *again = ir_module_text(back);
    if (!again || strcmp(text, again) != 0) {
        fprintf(stderr, "FAIL round trip differs\n");
        fails++;
    }
    free(again);
    free(text);
    ir_module_free(back);
}

typedef struct TestHost {
    IrModule *mod;
    IrBuilder b;
    IrFunc *fn;
    EhState *eh;
    bool terminated;
    int bound;       // how many catch variables were bound
    int exprs;       // how many expressions were lowered
    IrBlock *loop;   // the innermost loop target, when a test sets one
    int loop_depth;  // how many loops enclose the current point
} TestHost;

static IrVal host_expr(void *ud, Node *n) {
    TestHost *t = (TestHost *)ud;
    t->exprs++;
    (void)n;
    IrInst *c = ir_const_int(&t->b, IR_T_I64, 0x7FF9000000000003LL);
    return c ? c->id : IR_NOVAL;
}

static void host_stmt(void *ud, Node *n);

static void host_stmts(TestHost *t, NodeVec *items) {
    for (int i = 0; i < items->len; i++) {
        if (t->terminated) return;
        Node *st = items->data[i];
        if (st->kind == N_DEFER) {
            eh_defer(t->eh, items, i);
            return;
        }
        host_stmt(t, st);
    }
}

static void host_stmt(void *ud, Node *n) {
    TestHost *t = (TestHost *)ud;
    if (!n || t->terminated) return;
    if (eh_stmt(t->eh, n)) return;
    switch (n->kind) {
        case N_BLOCK:
            host_stmts(t, &n->as.block.items);
            break;
        case N_EXPR_STMT:
            host_expr(ud, n);
            break;
        case N_RETURN:
            if (eh_exit_pending(t->eh)) {
                IrVal v = host_expr(ud, n->as.ret.arg);
                eh_exit(t->eh, EH_REASON_RETURN, v);
            } else {
                IrVal v = host_expr(ud, n->as.ret.arg);
                ir_ret(&t->b, v);
                t->terminated = true;
            }
            break;
        default:
            break;
    }
}

static bool host_terminated(void *ud) { return ((TestHost *)ud)->terminated; }
static void host_set_terminated(void *ud, bool v) {
    ((TestHost *)ud)->terminated = v;
}
static IrBlock *host_block_new(void *ud, const char *hint) {
    TestHost *t = (TestHost *)ud;
    // Labels must be unique in a function; suffix a repeated hint.
    static int seq;
    char label[64];
    snprintf(label, sizeof label, "%s_%d", hint ? hint : "bb", seq++);
    return ir_block_new(t->fn, label);
}
static void host_use_block(void *ud, IrBlock *blk) {
    TestHost *t = (TestHost *)ud;
    ir_builder_at(&t->b, blk);
    t->terminated = false;
}
static void host_bind_catch(void *ud, Sym *sym, IrVal value) {
    TestHost *t = (TestHost *)ud;
    (void)sym;
    (void)value;
    t->bound++;
}
static int host_loop_depth(void *ud, bool is_continue) {
    (void)is_continue;
    return ((TestHost *)ud)->loop_depth;
}
static IrBlock *host_loop_target(void *ud, bool is_continue) {
    (void)is_continue;
    return ((TestHost *)ud)->loop;
}

static EhHost make_host(TestHost *t) {
    EhHost h;
    memset(&h, 0, sizeof h);
    h.ud = t;
    h.mod = t->mod;
    h.b = &t->b;
    h.fn = t->fn;
    h.expr = host_expr;
    h.stmt = host_stmt;
    h.terminated = host_terminated;
    h.set_terminated = host_set_terminated;
    h.block_new = host_block_new;
    h.use_block = host_use_block;
    h.bind_catch = host_bind_catch;
    h.loop_depth = host_loop_depth;
    h.loop_target = host_loop_target;
    return h;
}

static Node *node(NodeKind kind, int line) {
    Node *n = (Node *)calloc(1, sizeof *n);
    n->kind = kind;
    n->line = line;
    n->col = 1;
    return n;
}

static Node *num_node(double v) {
    Node *n = node(N_NUM, 1);
    n->as.num.value = v;
    return n;
}

static Node *block_node(Node *inner) {
    Node *b = node(N_BLOCK, 1);
    if (inner) vec_push(b->as.block.items, inner);
    return b;
}

static Node *expr_stmt(Node *e) {
    Node *n = node(N_EXPR_STMT, 1);
    n->as.exprStmt.expr = e;
    return n;
}

static Node *throw_node(Node *arg) {
    Node *n = node(N_THROW, 3);
    n->as.throwStmt.arg = arg;
    return n;
}

static Node *try_node(Node *body, Node *handler, Node *finalizer, Sym *sym) {
    Node *n = node(N_TRY, 2);
    n->as.tryStmt.body = body;
    n->as.tryStmt.handler = handler;
    n->as.tryStmt.finalizer = finalizer;
    n->as.tryStmt.sym = sym;
    return n;
}

// Every block must end in a terminator, with nothing after it.
static bool blocks_well_formed(const IrFunc *f) {
    for (uint32_t i = 0; i < f->nblocks; i++) {
        const IrBlock *b = f->blocks[i];
        if (!b->last) {
            fprintf(stderr, "  block %s has no terminator\n", b->label);
            return false;
        }
        if (!ir_op_is_terminator(b->last->op)) {
            fprintf(stderr, "  block %s ends in %s\n", b->label,
                    ir_op_name(b->last->op));
            return false;
        }
        for (const IrInst *ins = b->last->next; ins; ins = ins->next) {
            (void)ins;
            fprintf(stderr, "  block %s has instructions after its terminator\n",
                    b->label);
            return false;
        }
    }
    return true;
}

static TestHost *start_fn(IrModule *m, const char *name, IrType ret,
                          IrFunc **out, EhHost *h) {
    (void)m;
    TestHost *t = (TestHost *)calloc(1, sizeof *t);
    t->mod = m;
    t->fn = ir_module_func(m, name, ir_sig0(m, ret), false);
    ir_block_new(t->fn, NULL); // entry block
    ir_builder_init(&t->b, m, t->fn);
    *h = make_host(t);
    t->eh = eh_state_new(h);
    *out = t->fn;
    return t;
}

static void test_module_globals(void) {
    IrModule *m = ir_module_new();
    eh_module_declare(m);
    const char *text = ir_module_text(m);
    CHECK(has(text, "global @tandem_exception_flag align 4 size 4"));
    CHECK(has(text, "global @tandem_exception_value align 8 size 8"));
    CHECK(has(text, "global @tandem_here_line align 4 size 4"));
    CHECK(has(text, "global @tandem_exc_line align 4 size 4"));
    CHECK(has(text, "global @tandem_exc_col align 4 size 4"));
    CHECK(has(text, "global @tandem_exc_file align 8 size 8"));
    free((void *)text);
    ir_module_free(m);
}

static void test_throw_catch_finally(void) {
    IrModule *m = ir_module_new();
    eh_module_declare(m);
    IrFunc *fn = NULL;
    EhHost h;
    TestHost *t = start_fn(m, "demo", IR_T_I64, &fn, &h);
    (void)fn;

    Sym sym;
    memset(&sym, 0, sizeof sym);
    sym.name = "e";

    Node *body = block_node(throw_node(num_node(7)));
    Node *handler = block_node(expr_stmt(num_node(8)));
    Node *finalizer = block_node(expr_stmt(num_node(9)));
    Node *tr = try_node(body, handler, finalizer, &sym);

    CHECK(eh_stmt(t->eh, tr));
    CHECK(!t->terminated);
    // Normal continuation after the try.
    IrInst *c = ir_const_int(&t->b, IR_T_I64, 0x7FF9000000000003LL);
    ir_ret(&t->b, c->id);
    t->terminated = true;

    CHECK(t->bound == 1);
    const char *text = ir_module_text(m);
    CHECK(has(text, "const i32 3"));
    CHECK(has(text, "catch_"));
    CHECK(has(text, "finally_"));
    CHECK(has(text, "aftertry_"));
    CHECK(has(text, "icmp ne "));
    CHECK(has(text, "icmp eq "));
    CHECK(has(text, "finnorm_"));
    CHECK(blocks_well_formed(fn));
    round_trips(m);

    eh_state_free(t->eh);
    free((void *)text);
    ir_module_free(m);
    free(t);
}

static void test_unwind_only(void) {
    IrModule *m = ir_module_new();
    eh_module_declare(m);
    IrFunc *fn = NULL;
    EhHost h;
    TestHost *t = start_fn(m, "escapes", IR_T_I64, &fn, &h);

    Node *th = throw_node(num_node(1));
    CHECK(eh_stmt(t->eh, th));
    CHECK(t->terminated);

    const char *text = ir_module_text(m);
    CHECK(has(text, "unwind_"));
    // The unwind block returns the undefined sentinel with the flag set.
    CHECK(has(text, "ret i64"));
    CHECK(blocks_well_formed(fn));
    round_trips(m);

    eh_state_free(t->eh);
    free((void *)text);
    ir_module_free(m);
    free(t);
}

static void test_check_after_call(void) {
    IrModule *m = ir_module_new();
    eh_module_declare(m);
    IrFunc *fn = NULL;
    EhHost h;
    TestHost *t = start_fn(m, "checked", IR_T_I64, &fn, &h);

    // A try/catch so a check inside the body branches to the catch pad.
    Node *body = block_node(expr_stmt(num_node(1)));
    Node *handler = block_node(expr_stmt(num_node(2)));
    Node *tr = try_node(body, handler, NULL, NULL);
    // Lower only the try body's check by hand, the way a call site would.
    // First enter a protected region by lowering a try whose body we drive:
    CHECK(eh_stmt(t->eh, tr));
    CHECK(!t->terminated);
    eh_check(t->eh);
    CHECK(!t->terminated);
    IrInst *c = ir_const_int(&t->b, IR_T_I64, 0x7FF9000000000003LL);
    ir_ret(&t->b, c->id);
    t->terminated = true;

    const char *text = ir_module_text(m);
    CHECK(has(text, "nothrow_"));
    CHECK(has(text, "catch_"));
    CHECK(blocks_well_formed(fn));
    round_trips(m);

    eh_state_free(t->eh);
    free((void *)text);
    ir_module_free(m);
    free(t);
}

static void test_return_through_finally(void) {
    IrModule *m = ir_module_new();
    eh_module_declare(m);
    IrFunc *fn = NULL;
    EhHost h;
    TestHost *t = start_fn(m, "retfin", IR_T_I64, &fn, &h);

    // try { return 5; } finally { marker }
    Node *ret = node(N_RETURN, 4);
    ret->as.ret.arg = num_node(5);
    Node *body = block_node(ret);
    Node *finalizer = block_node(expr_stmt(num_node(1)));
    Node *tr = try_node(body, NULL, finalizer, NULL);

    CHECK(eh_stmt(t->eh, tr));
    CHECK(!t->terminated);
    IrInst *c = ir_const_int(&t->b, IR_T_I64, 0x7FF9000000000003LL);
    ir_ret(&t->b, c->id);
    t->terminated = true;

    const char *text = ir_module_text(m);
    CHECK(has(text, "finret_"));
    CHECK(has(text, "finally_"));
    CHECK(has(text, "icmp eq "));
    CHECK(blocks_well_formed(fn));
    round_trips(m);

    eh_state_free(t->eh);
    free((void *)text);
    ir_module_free(m);
    free(t);
}

static void test_break_through_finally(void) {
    IrModule *m = ir_module_new();
    eh_module_declare(m);
    IrFunc *fn = NULL;
    EhHost h;
    TestHost *t = start_fn(m, "brkfin", IR_T_I64, &fn, &h);

    t->loop = host_block_new(t, "loop");
    // Give the placeholder loop head a terminator of its own so the
    // well-formedness check below is about the try, not the stub.
    {
        IrBlock *here = t->b.block;
        IrInst *before = t->b.before;
        ir_builder_at(&t->b, t->loop);
        IrInst *one = ir_const_int(&t->b, IR_T_I64, 1);
        ir_ret(&t->b, one->id);
        t->b.block = here;
        t->b.before = before;
    }
    t->loop_depth = 1;

    Node *brk = node(N_BREAK, 5);
    Node *body = block_node(brk);
    Node *finalizer = block_node(expr_stmt(num_node(1)));
    Node *tr = try_node(body, NULL, finalizer, NULL);
    CHECK(eh_stmt(t->eh, tr));
    CHECK(!t->terminated);
    IrInst *c = ir_const_int(&t->b, IR_T_I64, 0x7FF9000000000003LL);
    ir_ret(&t->b, c->id);
    t->terminated = true;

    // The break must run the finally and then jump to the loop head, not out.
    const char *text = ir_module_text(m);
    CHECK(has(text, "finbrk_"));
    CHECK(has(text, "const i32 3"));
    CHECK(has(text, "br loop"));
    CHECK(blocks_well_formed(fn));

    eh_state_free(t->eh);
    free((void *)text);
    ir_module_free(m);
    free(t);
}

static void test_nested_defers(void) {
    IrModule *m = ir_module_new();
    eh_module_declare(m);
    IrFunc *fn = NULL;
    EhHost h;
    TestHost *t = start_fn(m, "twodefer", IR_T_I64, &fn, &h);

    Node *d1 = node(N_DEFER, 1);
    d1->as.deferStmt.body = block_node(expr_stmt(num_node(1)));
    Node *d2 = node(N_DEFER, 2);
    d2->as.deferStmt.body = block_node(expr_stmt(num_node(2)));
    Node *blk = node(N_BLOCK, 1);
    vec_push(blk->as.block.items, d1);
    vec_push(blk->as.block.items, d2);
    vec_push(blk->as.block.items, expr_stmt(num_node(3)));

    host_stmt(t, blk);
    CHECK(!t->terminated);
    IrInst *c = ir_const_int(&t->b, IR_T_I64, 0x7FF9000000000003LL);
    ir_ret(&t->b, c->id);
    t->terminated = true;

    // Two nested finally blocks, one for each defer, in reverse registration.
    const char *text = ir_module_text(m);
    const char *first = strstr(text, "finally_");
    CHECK(first != NULL);
    CHECK(first && strstr(first + 1, "finally_") != NULL);
    CHECK(blocks_well_formed(fn));
    round_trips(m);

    eh_state_free(t->eh);
    free((void *)text);
    ir_module_free(m);
    free(t);
}

static void test_return_in_finally_overrides_throw(void) {
    IrModule *m = ir_module_new();
    eh_module_declare(m);
    IrFunc *fn = NULL;
    EhHost h;
    TestHost *t = start_fn(m, "finwins", IR_T_I64, &fn, &h);

    // try { throw 1; } finally { return 2; }
    Node *body = block_node(throw_node(num_node(1)));
    Node *ret = node(N_RETURN, 6);
    ret->as.ret.arg = num_node(2);
    Node *finalizer = block_node(ret);
    Node *tr = try_node(body, NULL, finalizer, NULL);
    CHECK(eh_stmt(t->eh, tr));
    // The finalizer returned, so the finally block is terminated: no dispatch
    // is emitted after it and the function continues after the try.
    CHECK(!t->terminated);
    IrInst *c = ir_const_int(&t->b, IR_T_I64, 0x7FF9000000000003LL);
    ir_ret(&t->b, c->id);
    t->terminated = true;

    const char *text = ir_module_text(m);
    CHECK(has(text, "finally_"));
    CHECK(!has(text, "finchk_"));
    CHECK(blocks_well_formed(fn));
    round_trips(m);

    eh_state_free(t->eh);
    free((void *)text);
    ir_module_free(m);
    free(t);
}

static void test_throw_in_finally_overrides_return(void) {
    IrModule *m = ir_module_new();
    eh_module_declare(m);
    IrFunc *fn = NULL;
    EhHost h;
    TestHost *t = start_fn(m, "throwwins", IR_T_I64, &fn, &h);

    // try { return 1; } finally { throw 2; }
    Node *ret = node(N_RETURN, 6);
    ret->as.ret.arg = num_node(1);
    Node *body = block_node(ret);
    Node *finalizer = block_node(throw_node(num_node(2)));
    Node *tr = try_node(body, NULL, finalizer, NULL);
    CHECK(eh_stmt(t->eh, tr));
    CHECK(!t->terminated);
    IrInst *c = ir_const_int(&t->b, IR_T_I64, 0x7FF9000000000003LL);
    ir_ret(&t->b, c->id);
    t->terminated = true;

    const char *text = ir_module_text(m);
    // The throw in the finalizer left through the unwind block: no dispatch.
    CHECK(has(text, "unwind_"));
    CHECK(!has(text, "finchk_"));
    CHECK(blocks_well_formed(fn));
    round_trips(m);

    eh_state_free(t->eh);
    free((void *)text);
    ir_module_free(m);
    free(t);
}

static void test_rethrow_from_catch(void) {
    IrModule *m = ir_module_new();
    eh_module_declare(m);
    IrFunc *fn = NULL;
    EhHost h;
    TestHost *t = start_fn(m, "rethrow", IR_T_I64, &fn, &h);

    // try { try { throw 1; } catch (e) { throw e; } } catch (e2) { 2 }
    Sym e1, e2;
    memset(&e1, 0, sizeof e1);
    memset(&e2, 0, sizeof e2);
    Node *inner = try_node(block_node(throw_node(num_node(1))),
                           block_node(throw_node(num_node(3))), NULL, &e1);
    Node *outer = try_node(block_node(inner),
                           block_node(expr_stmt(num_node(2))), NULL, &e2);
    CHECK(eh_stmt(t->eh, outer));
    CHECK(!t->terminated);
    IrInst *c = ir_const_int(&t->b, IR_T_I64, 0x7FF9000000000003LL);
    ir_ret(&t->b, c->id);
    t->terminated = true;

    CHECK(t->bound == 2);
    const char *text = ir_module_text(m);
    const char *c1 = strstr(text, "catch_");
    CHECK(c1 != NULL);
    CHECK(c1 && strstr(c1 + 1, "catch_") != NULL);
    CHECK(blocks_well_formed(fn));
    round_trips(m);

    eh_state_free(t->eh);
    free((void *)text);
    ir_module_free(m);
    free(t);
}

static void test_defer_wraps_rest_of_block(void) {
    IrModule *m = ir_module_new();
    eh_module_declare(m);
    IrFunc *fn = NULL;
    EhHost h;
    TestHost *t = start_fn(m, "deferred", IR_T_I64, &fn, &h);

    Node *defer = node(N_DEFER, 2);
    defer->as.deferStmt.body = block_node(expr_stmt(num_node(9)));
    Node *after = expr_stmt(num_node(10));
    Node *blk = node(N_BLOCK, 1);
    vec_push(blk->as.block.items, defer);
    vec_push(blk->as.block.items, after);

    host_stmt(t, blk);
    CHECK(!t->terminated);
    IrInst *c = ir_const_int(&t->b, IR_T_I64, 0x7FF9000000000003LL);
    ir_ret(&t->b, c->id);
    t->terminated = true;

    const char *text = ir_module_text(m);
    CHECK(has(text, "finally_"));
    CHECK(has(text, "aftertry_"));
    CHECK(blocks_well_formed(fn));
    round_trips(m);

    eh_state_free(t->eh);
    free((void *)text);
    ir_module_free(m);
    free(t);
}

int main(void) {
    test_module_globals();
    test_throw_catch_finally();
    test_unwind_only();
    test_check_after_call();
    test_return_through_finally();
    test_break_through_finally();
    test_nested_defers();
    test_return_in_finally_overrides_throw();
    test_throw_in_finally_overrides_return();
    test_rethrow_from_catch();
    test_defer_wraps_rest_of_block();
    if (fails) {
        fprintf(stderr, "%d check(s) failed\n", fails);
        return 1;
    }
    printf("x64_eh unit: all checks passed\n");
    return 0;
}
