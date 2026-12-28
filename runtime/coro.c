// Tandem runtime: stackful coroutines, promises, timers and the scheduler.
//
// Every coroutine owns a stack. Switching between coroutines saves the six
// callee-saved registers and the stack pointer, which is all a cooperative
// switch needs on x86-64. Generators (fn*), async functions and the main
// program all run on coroutine stacks, which is what makes `yield` and
// `await` cheap to implement in generated code: they are just calls into
// tandem_yield and tandem_await.

#define _GNU_SOURCE
#include "tandem.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <poll.h>
#if !defined(__wasm__)
#include <sys/mman.h>
#endif
#include <unistd.h>

// ---- stack switching ----------------------------------------------------
//
// wasm32 has no way to swap the engine's call stack from C. Coroutines there
// are separate JSPI (WebAssembly JavaScript Promise Integration) flows: the
// wasm module asks the host to switch from one flow to another through two
// suspending imports, and the host resumes the target, either by resolving a
// flow that was suspended at an earlier switch or by starting a new coroutine
// flow through the exported tandem_wasm_coro_start. The host owns the event
// loop that timers run on.

#if defined(__wasm__)
__attribute__((import_module("tandem"), import_name("tandem_wasm_switch")))
void tandem_wasm_switch(void *from, void *to);
__attribute__((import_module("tandem"), import_name("tandem_wasm_sleep")))
void tandem_wasm_sleep(int ms);
void *tandem_get_sp(void) { return NULL; }
void tandem_coro_switch(void **save_sp, void *new_sp) {
    (void)save_sp;
    (void)new_sp;
}
#elif defined(__APPLE__) && defined(__aarch64__)
// Apple arm64 (Darwin) ABI: x19-x28, fp (x29), lr (x30) and the low halves
// of v8-v15 (d8-d15) are callee-saved. The switch saves them on the caller's
// stack, swaps the stack pointer, restores the same set from the target stack
// and returns through the restored link register.
__asm__(
    ".text\n"
    ".globl _tandem_coro_switch\n"
    ".p2align 4\n"
    "_tandem_coro_switch:\n"
    "  sub sp, sp, #160\n"
    "  stp x19, x20, [sp, #0]\n"
    "  stp x21, x22, [sp, #16]\n"
    "  stp x23, x24, [sp, #32]\n"
    "  stp x25, x26, [sp, #48]\n"
    "  stp x27, x28, [sp, #64]\n"
    "  stp x29, x30, [sp, #80]\n"
    "  stp d8, d9, [sp, #96]\n"
    "  stp d10, d11, [sp, #112]\n"
    "  stp d12, d13, [sp, #128]\n"
    "  stp d14, d15, [sp, #144]\n"
    "  mov x2, sp\n"
    "  str x2, [x0]\n"
    "  mov sp, x1\n"
    "  ldp x19, x20, [sp, #0]\n"
    "  ldp x21, x22, [sp, #16]\n"
    "  ldp x23, x24, [sp, #32]\n"
    "  ldp x25, x26, [sp, #48]\n"
    "  ldp x27, x28, [sp, #64]\n"
    "  ldp x29, x30, [sp, #80]\n"
    "  ldp d8, d9, [sp, #96]\n"
    "  ldp d10, d11, [sp, #112]\n"
    "  ldp d12, d13, [sp, #128]\n"
    "  ldp d14, d15, [sp, #144]\n"
    "  add sp, sp, #160\n"
    "  ret\n");

void *tandem_get_sp(void) {
    void *sp;
    __asm__ volatile("mov %0, sp" : "=r"(sp));
    return sp;
}
#else
// The x86-64 switch is the same instructions on both ELF and Mach-O; only the
// symbol naming and the function-type directive differ. ELF declares
// `.type ...,@function` and uses the plain name; Mach-O marks no type and
// prefixes a C symbol with an underscore.
#if defined(__APPLE__)
#define TANDEM_SWITCH_NAME "_tandem_coro_switch"
#define TANDEM_SWITCH_TYPE ""
#else
#define TANDEM_SWITCH_NAME "tandem_coro_switch"
#define TANDEM_SWITCH_TYPE ".type tandem_coro_switch,@function\n"
#endif
__asm__(
    ".text\n"
    ".globl " TANDEM_SWITCH_NAME "\n"
    TANDEM_SWITCH_TYPE
    TANDEM_SWITCH_NAME ":\n"
    "  pushq %rbp\n"
    "  pushq %rbx\n"
    "  pushq %r12\n"
    "  pushq %r13\n"
    "  pushq %r14\n"
    "  pushq %r15\n"
    "  movq %rsp, (%rdi)\n"
    "  movq %rsi, %rsp\n"
    "  popq %r15\n"
    "  popq %r14\n"
    "  popq %r13\n"
    "  popq %r12\n"
    "  popq %rbx\n"
    "  popq %rbp\n"
    "  ret\n");
#undef TANDEM_SWITCH_NAME
#undef TANDEM_SWITCH_TYPE

void *tandem_get_sp(void) {
    void *sp;
    __asm__ volatile("movq %%rsp, %0" : "=r"(sp));
    return sp;
}
#endif

Coro *tandem_current_coro = NULL;
void *tandem_scheduler_sp = NULL;
Value tandem_argv_value = 0;

// Switch from one flow to another. NULL on either side means the scheduler:
// `from` is the coroutine giving up control (or the scheduler itself) and `to`
// is the coroutine that runs next (or the scheduler). The native path saves
// the machine stack pointer; the wasm path hands the two coroutine pointers to
// the host and returns when the host resumes this flow.
static void coro_switch_raw(Coro *from, Coro *to) {
#if defined(__wasm__)
    // Record where this flow stopped so a collection can scan the frames of
    // a suspended flow: all of them lie between here and the flow's top.
    char here;
    if (from) from->wasm_sp = &here;
    tandem_wasm_switch(from, to);
#else
    tandem_coro_switch(from ? &from->sp : &tandem_scheduler_sp,
                       to ? to->sp : tandem_scheduler_sp);
#endif
}

// ---- coroutine stacks ---------------------------------------------------

typedef struct StackNode {
    struct StackNode *next;
    void *base;
    size_t size;
} StackNode;

static StackNode *stack_pool = NULL;
static size_t default_stack_size = 256u << 10;

static void *stack_alloc(size_t size) {
#if defined(__wasm__)
    // No machine stack to give: the engine keeps each coroutine's stack.
    (void)size;
    return NULL;
#else
    for (StackNode **n = &stack_pool; *n; n = &(*n)->next) {
        if ((*n)->size == size) {
            StackNode *hit = *n;
            *n = hit->next;
            void *base = hit->base;
            free(hit);
            return base;
        }
    }
#if defined(__APPLE__)
    // Darwin places new mappings next to existing ones, so an overflow would
    // run into the Tandem heap instead of faulting; a PROT_NONE page below
    // the stack makes it fault at the boundary where the guard expects it.
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) page = 4096;
    size_t guard = (size_t)page;
    char *mem = mmap(NULL, size + guard, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (mem == MAP_FAILED) {
        fprintf(stderr, "Tandem: cannot allocate a coroutine stack\n");
        exit(1);
    }
    if (mprotect(mem, guard, PROT_NONE) != 0) {
        munmap(mem, size + guard);
        fprintf(stderr, "Tandem: cannot guard a coroutine stack\n");
        exit(1);
    }
    return mem + guard;
#else
    void *mem = mmap(NULL, size, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (mem == MAP_FAILED) {
        fprintf(stderr, "Tandem: cannot allocate a coroutine stack\n");
        exit(1);
    }
    return mem;
#endif
#endif
}

static void stack_release(void *base, size_t size) {
#if defined(__wasm__)
    (void)base;
    (void)size;
#else
    StackNode *n = (StackNode *)malloc(sizeof(StackNode));
    n->base = base;
    n->size = size;
    n->next = stack_pool;
    stack_pool = n;
#endif
}

// ---- promises -----------------------------------------------------------

enum { CONT_AWAIT = 0, CONT_CALLBACK = 1, CONT_ALL = 2, CONT_RACE = 3 };

typedef struct Cont {
    int kind;
    Coro *coro;
    Value fn;
    struct Promise *next;
    struct AllState *all;
    struct RaceState *race;
    int index;
    bool is_catch;
    bool is_finally;
    struct Cont *link;
} Cont;

// The three array combinators share one state: each attached input counts
// down `remaining`, and `results` holds values (all), {status, ...} entries
// (allSettled) or rejection reasons (any).
enum { COMBINE_ALL = 0, COMBINE_ALL_SETTLED = 1, COMBINE_ANY = 2 };

typedef struct AllState {
    struct Promise *promise;
    Arr *results;
    int remaining;
    int mode;
    bool done;
} AllState;

typedef struct RaceState {
    struct Promise *promise;
    int done;
} RaceState;

struct Promise {
    Obj h;
    int state; // 0 pending, 1 fulfilled, 2 rejected
    Value value;
    Cont *conts;
    int handled;
    struct Promise *unhandled_next;
};

static Promise *unhandled = NULL;

static void cont_finally(Cont *k, int state, Value value);

static Value promise_value(Promise *p) { return ptr_value(p); }

// One element of Promise.allSettled's result: {status, value} when the input
// fulfilled, {status, reason} when it rejected.
static Value settled_entry(int state, Value value) {
    Value entry = tandem_objmap_new();
    if (state == 2) {
        tandem_objmap_set(entry, "status", tandem_str_new("rejected", 8));
        tandem_objmap_set(entry, "reason", value);
    } else {
        tandem_objmap_set(entry, "status", tandem_str_new("fulfilled", 9));
        tandem_objmap_set(entry, "value", value);
    }
    return entry;
}

// Promise.any rejects with this when every input rejected: an object shaped
// like JavaScript's AggregateError, with the reasons in `errors`.
static Value aggregate_error(Value errors) {
    Value err = tandem_objmap_new();
    tandem_objmap_set(err, "name", tandem_str_new("AggregateError", 14));
    tandem_objmap_set(err, "message",
                      tandem_str_new("All promises were rejected", 26));
    tandem_objmap_set(err, "errors", errors);
    return err;
}

static bool is_promise(Value v) {
    return is_ptr(v) && ((Obj *)to_ptr(v))->tag == T_PROMISE;
}

Value tandem_promise_new(void) {
    Promise *p = (Promise *)tandem_alloc(sizeof(Promise));
    p->h.tag = T_PROMISE;
    p->h.size = sizeof(Promise);
    p->state = 0;
    p->value = V_UNDEF;
    p->conts = NULL;
    p->handled = 0;
    p->unhandled_next = NULL;
    return promise_value(p);
}

static void runnable_push(Coro *c);

static void settle(Promise *p, int state, Value value) {
    if (p->state != 0) return;
    p->state = state;
    p->value = value;
    Cont *conts = p->conts;
    p->conts = NULL;
    if (!conts && state == 2) {
        p->unhandled_next = unhandled;
        unhandled = p;
    }
    while (conts) {
        Cont *k = conts;
        conts = k->link;
        switch (k->kind) {
            case CONT_AWAIT: {
                Coro *c = k->coro;
                c->resume_value = value;
                c->resume_error = state == 2;
                runnable_push(c);
                break;
            }
            case CONT_CALLBACK: {
                if (k->is_finally) {
                    cont_finally(k, state, value);
                    break;
                }
                // An adoption installs a pass-through continuation: when the
                // inner promise settles, the outer one settles the same way and
                // there is no callback to call. The absent function used to
                // reach tandem_call, which answered `undefined is not a
                // function` for a promise that was still pending.
                if (k->fn == V_UNDEF) {
                    if (state == 2)
                        tandem_promise_reject(promise_value(k->next), value);
                    else
                        tandem_promise_resolve(promise_value(k->next), value);
                    break;
                }
                if (state == 2 && !k->is_catch) {
                    tandem_promise_reject(promise_value(k->next), value);
                } else {
                    Value argv[1] = {value};
                    Value r = tandem_call(k->fn, 1, argv, 0, 0);
                    tandem_promise_resolve(promise_value(k->next), r);
                }
                break;
            }
            case CONT_ALL: {
                AllState *st = k->all;
                if (st->done) break;
                if (st->mode == COMBINE_ALL) {
                    if (state == 2) {
                        st->done = true;
                        tandem_promise_reject(promise_value(st->promise), value);
                    } else {
                        tandem_array_note_write(ptr_value(st->results), value);
st->results->data[k->index] = value;
                        if (--st->remaining == 0) {
                            st->done = true;
                            tandem_promise_resolve(promise_value(st->promise),
                                                   ptr_value(st->results));
                        }
                    }
                } else if (st->mode == COMBINE_ALL_SETTLED) {
                    tandem_array_note_write(ptr_value(st->results), settled_entry(state, value));
st->results->data[k->index] = settled_entry(state, value);
                    if (--st->remaining == 0) {
                        st->done = true;
                        tandem_promise_resolve(promise_value(st->promise),
                                               ptr_value(st->results));
                    }
                } else { // COMBINE_ANY
                    if (state == 1) {
                        st->done = true;
                        tandem_promise_resolve(promise_value(st->promise), value);
                    } else {
                        tandem_array_note_write(ptr_value(st->results), value);
st->results->data[k->index] = value;
                        if (--st->remaining == 0) {
                            st->done = true;
                            tandem_promise_reject(
                                promise_value(st->promise),
                                aggregate_error(ptr_value(st->results)));
                        }
                    }
                }
                break;
            }
            case CONT_RACE: {
                RaceState *rs = k->race;
                if (rs->done) break;
                rs->done = 1;
                if (state == 2)
                    tandem_promise_reject(promise_value(rs->promise), value);
                else
                    tandem_promise_resolve(promise_value(rs->promise), value);
                break;
            }
            default:
                break;
        }
    }
}

void tandem_promise_resolve(Value pv, Value v) {
    Promise *p = (Promise *)to_ptr(pv);
    if (p->state != 0) return;
    if (is_promise(v)) {
        // Adopt the inner promise: settle when it settles.
        Promise *inner = (Promise *)to_ptr(v);
        if (inner->state == 1) {
            settle(p, 1, inner->value);
            return;
        }
        if (inner->state == 2) {
            settle(p, 2, inner->value);
            return;
        }
        Cont *k = (Cont *)tandem_alloc(sizeof(Cont));
        k->kind = CONT_CALLBACK;
        k->fn = V_UNDEF;
        k->next = p;
        k->is_catch = true; // pass rejections through
        k->link = inner->conts;
        inner->conts = k;
        inner->handled = 1;
        return;
    }
    settle(p, 1, v);
}

void tandem_promise_reject(Value pv, Value v) {
    Promise *p = (Promise *)to_ptr(pv);
    settle(p, 2, v);
}

// `finally(cb)`: cb runs on either outcome with no arguments and its value is
// ignored; the original outcome continues, unless cb throws, which replaces it.
static void cont_finally(Cont *k, int state, Value value) {
    Promise *out = k->next;
    tandem_call(k->fn, 0, NULL, 0, 0);
    if (tandem_exception_flag) {
        Value ex = tandem_exception_take();
        tandem_promise_reject(promise_value(out), ex);
        return;
    }
    if (state == 2) tandem_promise_reject(promise_value(out), value);
    else tandem_promise_resolve(promise_value(out), value);
}

Value tandem_promise_finally(Value pv, Value fn) {
    Promise *p = (Promise *)to_ptr(pv);
    Value out = tandem_promise_new();
    Cont *k = (Cont *)tandem_alloc(sizeof(Cont));
    k->kind = CONT_CALLBACK;
    k->coro = NULL;
    k->fn = fn;
    k->next = (Promise *)to_ptr(out);
    k->all = NULL;
    k->race = NULL;
    k->index = 0;
    k->is_catch = false;
    k->is_finally = true;
    k->link = p->conts;
    p->conts = k;
    p->handled = 1;
    if (p->state != 0) {
        int state = p->state;
        Value value = p->value;
        p->conts = NULL;
        Cont *only = k;
        only->link = NULL;
        cont_finally(only, state, value);
    }
    return out;
}

Value tandem_promise_then(Value pv, Value fn, bool is_catch) {
    Promise *p = (Promise *)to_ptr(pv);
    Value out = tandem_promise_new();
    Cont *k = (Cont *)tandem_alloc(sizeof(Cont));
    k->kind = CONT_CALLBACK;
    k->coro = NULL;
    k->fn = fn;
    k->next = (Promise *)to_ptr(out);
    k->all = NULL;
    k->index = 0;
    k->is_catch = is_catch;
    k->is_finally = false;
    k->link = p->conts;
    p->conts = k;
    p->handled = 1;
    if (p->state != 0) {
        // Already settled: run the callback now.
        int state = p->state;
        Value value = p->value;
        p->state = 0;
        p->conts = NULL;
        p->state = state;
        p->value = value;
        Cont *only = k;
        only->link = NULL;
        if (state == 2 && !is_catch) {
            tandem_promise_reject(out, value);
        } else {
            Value argv[1] = {value};
            Value r = tandem_call(fn, 1, argv, 0, 0);
            tandem_promise_resolve(out, r);
        }
    }
    return out;
}

Value tandem_promise_resolved(Value v) {
    Value p = tandem_promise_new();
    tandem_promise_resolve(p, v);
    return p;
}

Value tandem_promise_rejected(Value v) {
    Value p = tandem_promise_new();
    tandem_promise_reject(p, v);
    return p;
}

static Arr *promise_list(Value arr, const char *name) {
    if (!is_ptr(arr) || ((Obj *)to_ptr(arr))->tag != T_ARR) {
        char msg[96];
        snprintf(msg, sizeof msg, "Type error: %s expects an array but got ",
                 name);
        tandem_panic_value(msg, arr, "", 0, 0);
    }
    return as_arr(arr);
}

static AllState *all_state(Value out, uint32_t len, int mode) {
    AllState *st = (AllState *)tandem_alloc(sizeof(AllState));
    st->promise = (Promise *)to_ptr(out);
    st->results = as_arr(tandem_array_new(len ? len : 1));
    st->results->len = len;
    st->remaining = 0;
    st->mode = mode;
    st->done = false;
    return st;
}

// Attach one combinator handler to a pending input promise. Attaching counts
// as handling it, so an input that later rejects is not reported unhandled.
static void all_attach(AllState *st, Promise *inner, uint32_t index) {
    Cont *k = (Cont *)tandem_alloc(sizeof(Cont));
    k->kind = CONT_ALL;
    k->coro = NULL;
    k->fn = V_UNDEF;
    k->next = NULL;
    k->all = st;
    k->race = NULL;
    k->index = (int)index;
    k->is_catch = false;
    k->link = inner->conts;
    inner->conts = k;
    inner->handled = 1;
    st->remaining++;
}

Value tandem_promise_all(Value arr) {
    Arr *a = promise_list(arr, "Promise.all");
    Value out = tandem_promise_new();
    AllState *st = all_state(out, a->len, COMBINE_ALL);
    for (uint32_t i = 0; i < a->len; i++) {
        Value item = a->data[i];
        tandem_array_note_write(ptr_value(st->results), V_UNDEF);
st->results->data[i] = V_UNDEF;
        if (!is_promise(item)) {
            tandem_array_note_write(ptr_value(st->results), item);
st->results->data[i] = item;
            continue;
        }
        Promise *inner = (Promise *)to_ptr(item);
        if (inner->state == 1) {
            if (!st->done) tandem_array_note_write(ptr_value(st->results), inner->value);
st->results->data[i] = inner->value;
        } else if (inner->state == 2) {
            inner->handled = 1;
            if (!st->done) {
                st->done = true;
                tandem_promise_reject(out, inner->value);
            }
        } else {
            all_attach(st, inner, i);
        }
    }
    if (!st->done && st->remaining == 0)
        tandem_promise_resolve(out, ptr_value(st->results));
    return out;
}

Value tandem_promise_all_settled(Value arr) {
    Arr *a = promise_list(arr, "Promise.allSettled");
    Value out = tandem_promise_new();
    AllState *st = all_state(out, a->len, COMBINE_ALL_SETTLED);
    for (uint32_t i = 0; i < a->len; i++) {
        Value item = a->data[i];
        tandem_array_note_write(ptr_value(st->results), V_UNDEF);
st->results->data[i] = V_UNDEF;
        if (!is_promise(item)) {
            tandem_array_note_write(ptr_value(st->results), settled_entry(1, item));
st->results->data[i] = settled_entry(1, item);
            continue;
        }
        Promise *inner = (Promise *)to_ptr(item);
        if (inner->state == 1) {
            tandem_array_note_write(ptr_value(st->results), settled_entry(1, inner->value));
st->results->data[i] = settled_entry(1, inner->value);
        } else if (inner->state == 2) {
            inner->handled = 1;
            tandem_array_note_write(ptr_value(st->results), settled_entry(2, inner->value));
st->results->data[i] = settled_entry(2, inner->value);
        } else {
            all_attach(st, inner, i);
        }
    }
    if (st->remaining == 0)
        tandem_promise_resolve(out, ptr_value(st->results));
    return out;
}

Value tandem_promise_any(Value arr) {
    Arr *a = promise_list(arr, "Promise.any");
    Value out = tandem_promise_new();
    AllState *st = all_state(out, a->len, COMBINE_ANY);
    for (uint32_t i = 0; i < a->len; i++) {
        Value item = a->data[i];
        tandem_array_note_write(ptr_value(st->results), V_UNDEF);
st->results->data[i] = V_UNDEF;
        if (!is_promise(item)) {
            if (!st->done) {
                st->done = true;
                tandem_promise_resolve(out, item);
            }
            continue;
        }
        Promise *inner = (Promise *)to_ptr(item);
        if (inner->state == 1) {
            if (!st->done) {
                st->done = true;
                tandem_promise_resolve(out, inner->value);
            }
        } else if (inner->state == 2) {
            inner->handled = 1;
            tandem_array_note_write(ptr_value(st->results), inner->value);
st->results->data[i] = inner->value;
        } else {
            all_attach(st, inner, i);
        }
    }
    if (!st->done && st->remaining == 0)
        tandem_promise_reject(out, aggregate_error(ptr_value(st->results)));
    return out;
}

static void race_attach(RaceState *rs, Value v) {
    if (!is_promise(v)) {
        if (rs->done) return;
        rs->done = 1;
        tandem_promise_resolve(promise_value(rs->promise), v);
        return;
    }
    Promise *p = (Promise *)to_ptr(v);
    p->handled = 1;
    if (p->state == 1) {
        if (!rs->done) {
            rs->done = 1;
            tandem_promise_resolve(promise_value(rs->promise), p->value);
        }
        return;
    }
    if (p->state == 2) {
        if (!rs->done) {
            rs->done = 1;
            tandem_promise_reject(promise_value(rs->promise), p->value);
        }
        return;
    }
    Cont *k = (Cont *)tandem_alloc(sizeof(Cont));
    k->kind = CONT_RACE;
    k->coro = NULL;
    k->fn = V_UNDEF;
    k->next = NULL;
    k->all = NULL;
    k->race = rs;
    k->index = 0;
    k->is_catch = false;
    k->link = p->conts;
    p->conts = k;
}

// Promise.race: the first input to settle decides the result.
Value tandem_promise_race(Value arr) {
    Arr *a = promise_list(arr, "Promise.race");
    Value out = tandem_promise_new();
    RaceState *rs = (RaceState *)tandem_alloc(sizeof(RaceState));
    rs->promise = (Promise *)to_ptr(out);
    rs->done = 0;
    for (uint32_t i = 0; i < a->len; i++) race_attach(rs, a->data[i]);
    return out;
}

// Whichever of the two settles first; used to put a timeout on a job.
Value tandem_promise_race_pair(Value a, Value b) {
    Value out = tandem_promise_new();
    RaceState *rs = (RaceState *)tandem_alloc(sizeof(RaceState));
    rs->promise = (Promise *)to_ptr(out);
    rs->done = 0;
    race_attach(rs, a);
    race_attach(rs, b);
    return out;
}

// ---- timers -------------------------------------------------------------

// A timer comes due to do one of three things. `delay` resolves a parked
// promise; `setTimeout` and `setInterval` hold a callback value to run on the
// scheduler's stack; a `tick` calls back into C, which is what a polling
// watcher needs: it re-arms itself instead of completing, and it is
// `keepalive = false` so that a watcher alone does not hold the program open
// (see tandem_run). One heap serves all three, so the loop has one clock and
// one exit test.
typedef struct {
    double deadline;
    double interval;   // 0 for a one-shot timer
    long id;           // 0 for `delay`, else the id the timer was given
    Value fn;          // V_UNDEF for a `delay` timer
    Value args;        // V_UNDEF, or an array of callback arguments
    Promise *promise;  // NULL for a callback timer
    void (*tick)(void *);
    void *data;
    bool keepalive;
} Timer;

static Timer *timers = NULL;
static size_t timer_count = 0, timer_cap = 0;
static long next_timer_id = 1;
// How many of the timers would keep the program running on their own.
static size_t timer_keepalive = 0;

static Coro *coro_alloc(Value fn, int argc, Value *argv, size_t stack_size,
                        Value self);

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static void timer_sift_down(size_t i) {
    for (;;) {
        size_t l = 2 * i + 1, r = l + 1, m = i;
        if (l < timer_count && timers[l].deadline < timers[m].deadline) m = l;
        if (r < timer_count && timers[r].deadline < timers[m].deadline) m = r;
        if (m == i) break;
        Timer t = timers[m];
        timers[m] = timers[i];
        timers[i] = t;
        i = m;
    }
}

static void timer_push(Timer t) {
    if (timer_count == timer_cap) {
        timer_cap = timer_cap ? timer_cap * 2 : 16;
        timers = (Timer *)realloc(timers, timer_cap * sizeof(Timer));
    }
    if (t.keepalive) timer_keepalive++;
    size_t i = timer_count++;
    timers[i] = t;
    while (i > 0) {
        size_t parent = (i - 1) / 2;
        if (timers[parent].deadline <= timers[i].deadline) break;
        Timer p = timers[parent];
        timers[parent] = timers[i];
        timers[i] = p;
        i = parent;
    }
}

static Timer timer_pop(void) {
    Timer top = timers[0];
    if (top.keepalive) timer_keepalive--;
    timers[0] = timers[--timer_count];
    timer_sift_down(0);
    return top;
}

// clearTimeout and clearInterval take the id back out. Ids are handed out once
// and never reused, so a stale id clears nothing.
static void timer_cancel(long id) {
    size_t j = 0, keepalive = 0;
    bool removed = false;
    for (size_t i = 0; i < timer_count; i++) {
        if (timers[i].id == id) {
            removed = true;
            continue;
        }
        if (timers[i].keepalive) keepalive++;
        timers[j++] = timers[i];
    }
    if (!removed) return;
    // The slots past j still hold copies of timers that were moved forward, so
    // counting keepalive over them counted some timers twice and missed the
    // one that was dropped: `clearTimeout` could leave the count above zero and
    // hold the program open, or decrement it past zero and hold it open for
    // ever. The kept timers are counted as they are copied instead.
    timer_count = j;
    timer_keepalive = keepalive;
    for (size_t i = timer_count / 2; i-- > 0;) timer_sift_down(i);
}

Value tandem_promise_delay(double ms) {
    Value pv = tandem_promise_new();
    Timer t;
    t.deadline = now_ms() + (ms < 0 ? 0 : ms);
    t.interval = 0;
    t.id = 0;
    t.fn = V_UNDEF;
    t.args = V_UNDEF;
    t.promise = (Promise *)to_ptr(pv);
    t.tick = NULL;
    t.data = NULL;
    t.keepalive = true;
    timer_push(t);
    return pv;
}

// Runs a timer's callback as its own coroutine, so a callback that awaits
// suspends there and resumes from the loop like any other async function. It
// gets no promise: an exception leaves through tandem_uncaught, the way an
// exception thrown from a timer callback leaves a Node process.
static void timer_invoke(Value fn, Value args) {
    Value self = fn;
    if (is_ptr(fn) && ((Obj *)to_ptr(fn))->tag == T_MBOUND) {
        self = as_mbound(fn)->recv;
        fn = as_mbound(fn)->fn;
    }
    if (!is_ptr(fn) || ((Obj *)to_ptr(fn))->tag != T_FN) {
        // A bound host method: no body to suspend, so it can run here.
        Value argv[1] = {V_UNDEF};
        tandem_invoke(self, fn, 0, argv, 0, 0);
        return;
    }
    // Every argument after the delay reaches the callback. A function that
    // declares its parameters by name reads them out of six saved registers, so
    // coro_alloc keeps the first six for it; one that takes `...rest` has the
    // argv form and receives all of them, so the whole array is handed over
    // here rather than the six a slot function can hold.
    Value one = V_UNDEF;
    int argc = 0;
    Value *argv = &one;
    if (is_ptr(args)) {
        Arr *a = as_arr(args);
        argc = (int)a->len;
        if (argc > 0) argv = a->data;
    }
    Coro *c = coro_alloc(fn, argc, argv, default_stack_size, self);
    runnable_push(c);
}

// setTimeout and setInterval: `args` is V_UNDEF or an array of the arguments
// the callback receives. An interval of zero would spin the loop, so it is
// clamped to a millisecond.
Value tandem_timer_schedule(Value fn, double ms, Value args, bool repeat) {
    if (!is_ptr(fn) ||
        (((Obj *)to_ptr(fn))->tag != T_FN && ((Obj *)to_ptr(fn))->tag != T_MBOUND &&
         ((Obj *)to_ptr(fn))->tag != T_BOUND &&
         ((Obj *)to_ptr(fn))->tag != T_PARTIAL)) {
        tandem_panic_value("Type error: ", fn, " is not a function", 0, 0);
        return V_UNDEF;
    }
    double wait = ms > 0 ? ms : 0;
    Timer t;
    t.deadline = now_ms() + wait;
    t.interval = repeat ? (wait > 0 ? wait : 1) : 0;
    t.id = next_timer_id++;
    t.fn = fn;
    t.args = args;
    t.promise = NULL;
    t.tick = NULL;
    t.data = NULL;
    t.keepalive = true;
    timer_push(t);
    return from_double((double)t.id);
}

void tandem_timer_clear(double id) {
    if (id >= 1) timer_cancel((long)id);
}

// A timer that calls `tick(data)` when it comes due and does not complete. The
// caller re-arms it from inside the tick. With `keepalive` false it keeps the
// program running long enough to fire only while something else is pending, so
// a watcher alone does not hold the process open.
void tandem_timer_tick(double ms, void (*tick)(void *), void *data, bool keepalive) {
    Timer t;
    t.deadline = now_ms() + (ms < 0 ? 0 : ms);
    t.interval = 0;
    t.id = 0;
    t.fn = V_UNDEF;
    t.args = V_UNDEF;
    t.promise = NULL;
    t.tick = tick;
    t.data = data;
    t.keepalive = keepalive;
    timer_push(t);
}

// ---- descriptor waits ---------------------------------------------------
//
// Network sockets are non-blocking: a host method that cannot make progress
// parks its coroutine here and the scheduler polls. This is what lets a
// server and a client run in the same program, and it keeps `delay` working
// while a socket waits.

typedef struct FdWaiter {
    int fd;
    short events; // poll(2) events
    double deadline; // now_ms() value, or -1 for no timeout
    bool timed_out;
    Coro *coro;
    struct FdWaiter *prev, *next; // intrusive, so unlinking is O(1)
} FdWaiter;

static FdWaiter *fd_waiters = NULL;

// An optional external wake descriptor (os signals use a self-pipe). It is
// polled with the waiters but does not keep the event loop alive by itself:
// a program with nothing left to do exits even if a handler is installed.
static int signal_source_fd = -1;
static void (*signal_source_dispatch)(void) = NULL;

void tandem_signal_source(int fd, void (*dispatch)(void)) {
    signal_source_fd = fd;
    signal_source_dispatch = dispatch;
}

static short poll_events(int events) {
    return (short)((events & TANDEM_WAIT_READ ? POLLIN : 0) |
                   (events & TANDEM_WAIT_WRITE ? POLLOUT : 0));
}

// poll(2) takes an int of milliseconds; a double can be much larger.
static int poll_timeout(double wait) {
    if (wait <= 0) return 0;
    if (wait > 2147483647.0) return 2147483647;
    return (int)(wait + 0.999);
}

bool tandem_wait_fd_ms(int fd, int events, double timeout_ms) {
    short want = poll_events(events);
    if (want == 0) return true;

    // Already ready: no need to leave the coroutine.
    struct pollfd ready = {fd, want, 0};
    if (poll(&ready, 1, 0) > 0) return true;

    Coro *c = tandem_current_coro;
    if (!c) {
        // Outside the coroutine scheduler (a host embedding the runtime):
        // block the old way.
        int wait = timeout_ms < 0 ? -1 : poll_timeout(timeout_ms);
        int rc;
        while ((rc = poll(&ready, 1, wait)) < 0 && errno == EINTR) {
        }
        return rc > 0;
    }

    FdWaiter *w = (FdWaiter *)malloc(sizeof *w);
    if (!w) tandem_panic("out of memory", 0, 0);
    w->fd = fd;
    w->events = want;
    w->deadline = timeout_ms < 0 ? -1 : now_ms() + timeout_ms;
    w->timed_out = false;
    w->coro = c;
    w->prev = NULL;
    w->next = fd_waiters;
    if (fd_waiters) fd_waiters->prev = w;
    fd_waiters = w;
    c->resumer = NULL;
    coro_switch_raw(c, NULL);
    bool ok = !w->timed_out;
    free(w);
    return ok;
}

bool tandem_wait_fd(int fd, int events) {
    return tandem_wait_fd_ms(fd, events, -1);
}

// ---- coroutines ---------------------------------------------------------

static Coro *runnable_head = NULL, *runnable_tail = NULL;

static void coro_gc_roots(void);

static void runnable_push(Coro *c) {
    c->next = NULL;
    if (runnable_tail) runnable_tail->next = c;
    else runnable_head = c;
    runnable_tail = c;
}

static Coro *runnable_pop(void) {
    Coro *c = runnable_head;
    if (!c) return NULL;
    runnable_head = c->next;
    if (!runnable_head) runnable_tail = NULL;
    c->next = NULL;
    return c;
}

static void coro_entry(void);

static Coro *coro_alloc(Value fn, int argc, Value *argv, size_t stack_size,
                        Value self) {
    Coro *c = (Coro *)tandem_alloc_coro(sizeof(Coro));
    c->h.tag = T_CORO;
    c->h.size = sizeof(Coro);
    // The collector may scan this block before the rest is set: no stack yet.
    c->stack = NULL;
    c->stack_size = 0;
    c->sp = NULL;
#if defined(__wasm__)
    c->wasm_top = NULL;
    c->wasm_sp = NULL;
#endif
    c->state = 0;
    c->fn = fn;
    c->self = self;
    c->argc = argc;
    c->argv = NULL;
    c->sent = V_UNDEF;
    c->resume_value = V_UNDEF;
    c->resume_error = 0;
    c->result = V_UNDEF;
    c->promise = NULL;
    c->next_promise = NULL;
    c->resumer = NULL;
    c->next = NULL;

    Fn *f = as_fn(fn);
    if (f->flags & FN_MEM) {
        if (argc > 0) {
            c->argv = (Value *)tandem_alloc((size_t)argc * sizeof(Value));
            memcpy(c->argv, argv, (size_t)argc * sizeof(Value));
        }
    } else {
        for (int i = 0; i < 6; i++) c->args[i] = i < argc ? argv[i] : V_UNDEF;
    }

#if defined(__wasm__)
    c->stack = NULL;
    c->stack_size = 0;
    c->sp = NULL;
    c->frame_top = NULL;
#else
    c->stack = stack_alloc(stack_size);
    c->stack_size = stack_size;
    c->frame_top = NULL;

#if defined(__APPLE__) && defined(__aarch64__)
    // Initial frame: x19-x28, fp, lr and d8-d15, with the restored lr
    // landing in coro_entry. sp is 16-byte aligned as the ABI requires.
    uintptr_t top = ((uintptr_t)c->stack + stack_size) & ~(uintptr_t)15;
    uint64_t *frame = (uint64_t *)(top - 160);
    for (int i = 0; i < 20; i++) frame[i] = 0;
    frame[11] = (uint64_t)(uintptr_t)&coro_entry; // x30 (lr), [sp, #88]
    c->sp = (void *)frame;
#else
    // Initial frame: six saved registers and a return address that lands in
    // coro_entry. The top is placed at 8 mod 16 so the entry sees the same
    // alignment a normal call would give it.
    uintptr_t top = ((uintptr_t)c->stack + stack_size) & ~(uintptr_t)15;
    top -= 8;
    uint64_t *frame = (uint64_t *)(top - 56);
    for (int i = 0; i < 6; i++) frame[i] = 0;
    *(uint64_t *)(top - 8) = (uint64_t)(uintptr_t)&coro_entry;
    c->sp = (void *)frame;
#endif
#endif
    return c;
}

static void coro_free(Coro *c) {
    if (c->stack) {
        stack_release(c->stack, c->stack_size);
        c->stack = NULL;
    }
}

static void coro_entry(void) {
    Coro *c = tandem_current_coro;
    Fn *f = as_fn(c->fn);
    Value r;
    if (f->flags & FN_MEM) {
        r = ((TandemFnMem)f->code)(c->self, c->argc, c->argv);
    } else {
        r = ((TandemFn)f->code)(c->self, c->argc, c->args[0], c->args[1],
                                c->args[2], c->args[3], c->args[4], c->args[5]);
    }
    c->result = r;
    c->state = 2;
    if (tandem_exception_flag) {
        // The function left through an exception. An async function rejects
        // its promise; a plain generator hands it to whoever resumed it.
        Value ex = tandem_exception_take();
        if (c->next_promise) {
            tandem_promise_reject(ptr_value(c->next_promise), ex);
            c->next_promise = NULL;
        } else if (c->promise) {
            tandem_promise_reject(ptr_value(c->promise), ex);
        } else {
            // The exception keeps the span it was raised with: nothing new was
            // raised here.
            tandem_rethrow(ex);
        }
    } else if (c->next_promise) {
        tandem_promise_resolve(ptr_value(c->next_promise),
                               tandem_make_result(r, true));
        c->next_promise = NULL;
    } else if (c->promise) {
        tandem_promise_resolve(ptr_value(c->promise), r);
    }
    coro_switch_raw(c, c->resumer);
}

#if defined(__wasm__)
// The host calls this export to start a coroutine flow that has never run.
// It does the bookkeeping the native path does on the way into a stack switch
// and then enters the coroutine body; the body ends at its first switch, which
// suspends this flow until the host resumes it.
__attribute__((export_name("tandem_wasm_coro_start")))
void tandem_wasm_coro_start(void *ptr) {
    Coro *c = (Coro *)ptr;
    char top;
    c->wasm_top = &top;
    c->wasm_sp = &top;
    Coro *prev = tandem_current_coro;
    Frame *prev_frames = tandem_frame_top;
    if (prev) prev->frame_top = prev_frames;
    tandem_frame_top = c->frame_top;
    tandem_current_coro = c;
    if (c->state == 0) c->state = 1;
    coro_entry();
}
#endif

Value tandem_coro_newv_self(Value self, Value fn, int argc, Value *argv) {
    return ptr_value(coro_alloc(fn, argc, argv, default_stack_size, self));
}

Value tandem_coro_newv(Value fn, int argc, Value *argv) {
    return tandem_coro_newv_self(fn, fn, argc, argv);
}

Value tandem_coro_new(Value fn, int argc, Value a0, Value a1, Value a2,
                      Value a3, Value a4, Value a5) {
    Value argv[6] = {a0, a1, a2, a3, a4, a5};
    int n = argc < 6 ? argc : 6;
    return tandem_coro_newv_self(fn, fn, n, argv);
}

Value tandem_coro_newm(Value self, Value fn, int argc, Value a0, Value a1,
                       Value a2, Value a3, Value a4, Value a5) {
    Value argv[6] = {a0, a1, a2, a3, a4, a5};
    int n = argc < 6 ? argc : 6;
    return tandem_coro_newv_self(self, fn, n, argv);
}

bool tandem_coro_resume_raw(Value coro, Value sent, Value *out) {
    Coro *c = (Coro *)to_ptr(coro);
    if (c->state == 2) {
        *out = V_UNDEF;
        return true;
    }
    Coro *prev = tandem_current_coro;
    c->sent = sent;
    c->resumer = prev;
    Frame *prev_frames = tandem_frame_top;
    if (prev) prev->frame_top = prev_frames;
    tandem_frame_top = c->frame_top;
    tandem_current_coro = c;
    if (c->state == 0) c->state = 1;
    coro_switch_raw(prev, c);
    tandem_current_coro = prev;
    if (prev) c->frame_top = tandem_frame_top;
    tandem_frame_top = prev_frames;
    if (c->state == 2) {
        Value result = c->result;
        coro_free(c);
        *out = result;
        return true;
    }
    *out = c->resume_value;
    return false;
}

static Value coro_resume(Coro *c, Value sent) {
    Value v;
    bool done = tandem_coro_resume_raw(ptr_value(c), sent, &v);
    return tandem_make_result(v, done);
}

static bool coro_is_async_gen(Coro *c) {
    Fn *f = as_fn(c->fn);
    return (f->flags & FN_GEN) && (f->flags & FN_ASYNC);
}

// An async generator's next() hands back a promise for the next result and
// schedules the body; the body runs when the caller suspends on it (`await`).
Value tandem_coro_next(Value coro, Value v) {
    Coro *c = (Coro *)to_ptr(coro);
    if (coro_is_async_gen(c)) {
        if (c->state == 2)
            return tandem_promise_resolved(tandem_make_result(V_UNDEF, true));
        if (c->next_promise)
            return tandem_promise_rejected(tandem_str_new(
                "Type error: async generator is already running", 48));
        Value pv = tandem_promise_new();
        c->next_promise = (Promise *)to_ptr(pv);
        c->sent = v;
        runnable_push(c);
        return pv;
    }
    return coro_resume(c, v);
}

Value tandem_coro_return(Value coro, Value v) {
    Coro *c = (Coro *)to_ptr(coro);
    if (coro_is_async_gen(c)) {
        if (c->next_promise)
            return tandem_promise_rejected(tandem_str_new(
                "Type error: cannot return an async generator while it is running",
                59));
        c->state = 2;
        c->result = v;
        coro_free(c);
        return tandem_promise_resolved(tandem_make_result(v, true));
    }
    c->state = 2;
    c->result = v;
    coro_free(c);
    return tandem_make_result(v, true);
}

bool tandem_coro_done(Value coro) {
    return ((Coro *)to_ptr(coro))->state == 2;
}

Value tandem_coro_method(uint32_t id, Value self, int argc, Value a0, Value a1,
                         Value a2, Value a3, Value a4, Value a5) {
    switch (id) {
        case M_CORO_NEXT:
        case M_CORO_SEND:
            return tandem_coro_next(self, argc >= 1 ? a0 : V_UNDEF);
        case M_CORO_RETURN:
            return tandem_coro_return(self, argc >= 1 ? a0 : V_UNDEF);
        default:
            tandem_panic("Type error: unknown coroutine method", 0, 0);
            return V_UNDEF;
    }
}

Value tandem_yield(Value v) {
    Coro *c = tandem_current_coro;
    if (!c) tandem_panic("'yield' outside a coroutine", 0, 0);
    if (c->next_promise) {
        // An async generator yields to its awaiting caller.
        Promise *p = c->next_promise;
        c->next_promise = NULL;
        tandem_promise_resolve(ptr_value(p), tandem_make_result(v, false));
    }
    c->resume_value = v;
    coro_switch_raw(c, c->resumer);
    return c->sent;
}

Value tandem_yield_star(Value inner, int line, int col) {
    if (is_ptr(inner) && ((Obj *)to_ptr(inner))->tag == T_CORO) {
        for (;;) {
            Result *r = as_result(tandem_coro_next(inner, V_UNDEF));
            if (r->done) return r->value;
            tandem_yield(r->value);
        }
    }
    if (is_ptr(inner) && ((Obj *)to_ptr(inner))->tag == T_ARR) {
        Arr *a = as_arr(inner);
        for (uint32_t i = 0; i < a->len; i++) tandem_yield(a->data[i]);
        return V_UNDEF;
    }
    tandem_panic_value(
        "Type error: 'yield*' expects a coroutine or an array but got ", inner,
        "", line, col);
    return V_UNDEF;
}

// ---- async --------------------------------------------------------------

Value tandem_async_newv_self(Value self, Value fn, int argc, Value *argv) {
    Coro *c = coro_alloc(fn, argc, argv, default_stack_size, self);
    Promise *p = (Promise *)to_ptr(tandem_promise_new());
    c->promise = p;
    runnable_push(c);
    return ptr_value(p);
}

Value tandem_async_newv(Value fn, int argc, Value *argv) {
    return tandem_async_newv_self(fn, fn, argc, argv);
}

Value tandem_async_new(Value fn, int argc, Value a0, Value a1, Value a2,
                       Value a3, Value a4, Value a5) {
    Value argv[6] = {a0, a1, a2, a3, a4, a5};
    int n = argc < 6 ? argc : 6;
    return tandem_async_newv(fn, n, argv);
}

Value tandem_async_newm(Value self, Value fn, int argc, Value a0, Value a1,
                        Value a2, Value a3, Value a4, Value a5) {
    Value argv[6] = {a0, a1, a2, a3, a4, a5};
    int n = argc < 6 ? argc : 6;
    return tandem_async_newv_self(self, fn, n, argv);
}

Value tandem_await(Value v, int line, int col) {
    if (!is_promise(v)) return v;
    Promise *p = (Promise *)to_ptr(v);
    if (p->state == 1) return p->value;
    if (p->state == 2) {
        // Already rejected: raise it in the current coroutine exactly as a
        // rejection that arrives later would be, so try/catch can see it.
        p->handled = 1;
        tandem_throw(p->value);
        return V_UNDEF;
    }
    Coro *c = tandem_current_coro;
    if (!c) tandem_panic("'await' outside a coroutine", line, col);
    Cont *k = (Cont *)tandem_alloc(sizeof(Cont));
    k->kind = CONT_AWAIT;
    k->coro = c;
    k->fn = V_UNDEF;
    k->next = NULL;
    k->all = NULL;
    k->index = 0;
    k->is_catch = false;
    k->link = p->conts;
    p->conts = k;
    p->handled = 1;

    c->resumer = NULL;
    coro_switch_raw(c, NULL);

    if (c->resume_error) {
        // A rejected await is a catchable exception.
        tandem_throw(c->resume_value);
        return V_UNDEF;
    }
    return c->resume_value;
}

void tandem_fail_in_coro(const char *message) {
    Coro *c = tandem_current_coro;
    Value err = tandem_str_new(message, strlen(message));
    if (!c || !c->promise) {
        fprintf(stderr, "%s\n", message);
        fflush(stderr);
        exit(1);
    }
    c->state = 2;
    c->result = err;
    tandem_promise_reject(ptr_value(c->promise), err);
    coro_switch_raw(c, c->resumer);
}

// ---- async iteration ----------------------------------------------------
//
// `for await` needs a promise for every step. An async generator gives one
// directly; a synchronous iterable (array or string) wraps each item in an
// already-resolved promise, so the loop has one shape either way.

Value tandem_async_iter_begin(Value v, int line, int col) {
    if (is_coro(v) && coro_is_async_gen((Coro *)to_ptr(v))) return v;
    if (is_arr(v) || is_str(v)) return tandem_iter_begin(v, line, col);
    tandem_panic_value("Type error: ", v, " is not async-iterable", line, col);
    return V_UNDEF;
}

Value tandem_async_iter_next(Value state) {
    if (is_coro(state)) return tandem_coro_next(state, V_UNDEF);
    Value item = tandem_iter_step(state);
    bool done = tandem_iter_done(state);
    return tandem_promise_resolved(tandem_make_result(item, done));
}

// ---- scheduler ----------------------------------------------------------

static void resume_from_scheduler(Coro *c) {
    c->resumer = NULL;
    c->sent = V_UNDEF;
    Frame *sched_frames = tandem_frame_top;
    tandem_frame_top = c->frame_top;
    tandem_current_coro = c;
    if (c->state == 0) c->state = 1;
#if defined(__wasm__)
    // Where the scheduler's flow stops, for a collection inside a coroutine
    // that also has to scan the scheduler's frames above this point.
    char sched_here;
    tandem_scheduler_sp = &sched_here;
#endif
    coro_switch_raw(NULL, c);
    tandem_current_coro = NULL;
    c->frame_top = tandem_frame_top;
    tandem_frame_top = sched_frames;
    if (tandem_exception_flag) tandem_uncaught();
    if (c->state == 2) coro_free(c);
}

static void fire_timers(void) {
    double now = now_ms();
    while (timer_count > 0 && timers[0].deadline <= now) {
        Timer t = timer_pop();
        if (t.tick) {
            t.tick(t.data);
            continue;
        }
        if (t.promise) {
            tandem_promise_resolve(ptr_value(t.promise), V_UNDEF);
            continue;
        }
        // Re-arm before the callback runs, so an interval cleared from inside
        // its own callback is not re-armed behind the program's back.
        if (t.interval > 0) {
            Timer again = t;
            again.deadline = now + t.interval;
            timer_push(again);
        }
        timer_invoke(t.fn, t.args);
    }
}

// Waits for whichever comes first: a ready descriptor, the next timer, or a
// finished native job. The worker pool writes a byte to its wake pipe on
// completion, so one poll set covers all three.
static void poll_waiters(void) {
#if defined(__wasm__)
    // No descriptors to poll in the wasm runtime: wait out the next timer on
    // the host's event loop, then fire whatever came due. The sleep is a
    // suspending import, so the browser stays responsive while it waits.
    double wasm_now = now_ms();
    int wasm_wait = -1;
    if (timer_count > 0) wasm_wait = poll_timeout(timers[0].deadline - wasm_now);
    if (wasm_wait > 0) tandem_wasm_sleep(wasm_wait);
    fire_timers();
    return;
#endif
    size_t n = 0;
    for (FdWaiter *w = fd_waiters; w; w = w->next) n++;
    int wake = tandem_pool_event_fd();
    int sigfd = signal_source_fd;
    size_t total = n + (wake >= 0 ? 1 : 0) + (sigfd >= 0 ? 1 : 0);
    struct pollfd *pfds = total ? (struct pollfd *)malloc(total * sizeof *pfds) : NULL;
    FdWaiter **ws =
        n && n <= SIZE_MAX / sizeof *ws ? (FdWaiter **)malloc(n * sizeof *ws) : NULL;
    if (total && (!pfds || (n && !ws))) {
        free(pfds);
        free(ws);
        tandem_panic("out of memory", 0, 0);
    }
    size_t i = 0;
    for (FdWaiter *w = fd_waiters; w; w = w->next) {
        pfds[i].fd = w->fd;
        pfds[i].events = w->events;
        pfds[i].revents = 0;
        ws[i] = w;
        i++;
    }
    size_t wake_at = n;
    if (wake >= 0) {
        pfds[wake_at].fd = wake;
        pfds[wake_at].events = POLLIN;
        pfds[wake_at].revents = 0;
    }
    size_t sig_at = wake_at + (wake >= 0 ? 1 : 0);
    if (sigfd >= 0) {
        pfds[sig_at].fd = sigfd;
        pfds[sig_at].events = POLLIN;
        pfds[sig_at].revents = 0;
    }

    double now = now_ms();
    int timeout = -1;
    if (timer_count > 0) timeout = poll_timeout(timers[0].deadline - now);
    for (i = 0; i < n; i++) {
        FdWaiter *w = ws[i];
        if (w->deadline < 0) continue;
        int ms = poll_timeout(w->deadline - now);
        if (timeout < 0 || ms < timeout) timeout = ms;
    }
    int rc = poll(pfds, (nfds_t)total, timeout);
    now = now_ms();
    // Completions may push coroutines; run their callbacks before looking at
    // the fd waiters so a job finishing at the same moment is not delayed.
    if (wake >= 0 && (pfds[wake_at].revents & POLLIN)) tandem_pool_pump();
    if (sigfd >= 0 && (pfds[sig_at].revents & POLLIN) && signal_source_dispatch)
        signal_source_dispatch();
    for (i = 0; i < n; i++) {
        FdWaiter *w = ws[i];
        bool ready = rc > 0 && pfds[i].revents != 0;
        bool expired = w->deadline >= 0 && now >= w->deadline;
        if (!ready && !expired) continue;
        w->timed_out = !ready;
        // Unlink from the waiter list in O(1), then make the coroutine
        // runnable. The waiter itself is freed by the coroutine when it
        // resumes.
        if (w->prev) w->prev->next = w->next;
        else fd_waiters = w->next;
        if (w->next) w->next->prev = w->prev;
        w->prev = w->next = NULL;
        runnable_push(w->coro);
    }
    free(pfds);
    free(ws);
    fire_timers();
}

// Dynamic GC roots: everything in this file that may hold the only reference
// to a coroutine, promise or timer.
static void coro_gc_roots(void) {
    for (Coro *c = runnable_head; c; c = c->next) tandem_gc_mark(ptr_value(c));
    if (tandem_current_coro) tandem_gc_mark(ptr_value(tandem_current_coro));
    for (FdWaiter *w = fd_waiters; w; w = w->next)
        tandem_gc_mark(ptr_value(w->coro));
    for (size_t i = 0; i < timer_count; i++) {
        if (timers[i].promise) tandem_gc_mark(ptr_value(timers[i].promise));
        tandem_gc_mark(timers[i].fn);
        tandem_gc_mark(timers[i].args);
    }
    for (Promise *p = unhandled; p; p = p->unhandled_next)
        tandem_gc_mark(ptr_value(p));
}

void tandem_run(void) {
    tandem_scheduler_sp = tandem_get_sp();
    for (;;) {
        Coro *c = runnable_pop();
        if (c) {
            resume_from_scheduler(c);
            continue;
        }
        // Timers that only poll something else do not keep the program alive:
        // with nothing left to wait for, the loop ends and they are dropped.
        if (timer_keepalive > 0 || fd_waiters || tandem_pool_pending()) {
            poll_waiters();
            continue;
        }
        break;
    }
}

void tandem_coro_init(void) {
    const char *env = getenv("TANDEM_CORO_STACK");
    if (env) {
        long kb = strtol(env, NULL, 10);
        if (kb >= 16) default_stack_size = (size_t)kb * 1024u;
    }
    srand((unsigned)time(NULL));
    tandem_gc_add_root_fn(coro_gc_roots);
}

int main(int argc, char **argv) {
    tandem_install_stack_guard();
#ifndef TANDEM_ALLOC_TIER
    tandem_os_set_argv(argc, argv);
#endif
    tandem_init();
    // The arguments after the program name, for the `argv` global. `tandem_init`
    // has already registered this slot as a root, so the array built here is
    // reachable; start-up runs once, and registering the same roots twice would
    // only make every collection scan them twice.
    tandem_argv_value = tandem_array_new(argc > 1 ? (size_t)(argc - 1) : 4);
    for (int i = 1; i < argc; i++)
        tandem_array_push(tandem_argv_value,
                          tandem_str_new(argv[i], strlen(argv[i])));

    Value entry = tandem_closure_new((void *)tandem_entry, 0, 0, 0, 0, 0);
    Value argv0[1] = {V_UNDEF};
    Coro *main_coro = coro_alloc(entry, 0, argv0, 8u << 20, entry);
    runnable_push(main_coro);
    // Everything main still holds is reachable through the coroutine; the
    // address of a local marks the top of the stack the collector scans.
    char stack_top;
    tandem_gc_start(&stack_top);
    tandem_run();
#ifndef TANDEM_ALLOC_TIER
    tandem_os_run_exit_handlers();
#endif
    tandem_pool_shutdown();

    for (Promise *p = unhandled; p; p = p->unhandled_next) {
        if (!p->handled) {
            Value msg = tandem_str_from_value(p->value);
            fprintf(stderr, "Unhandled rejection: %s\n", str_view(msg)->data);
            fflush(stdout);
            return 1;
        }
    }
    fflush(stdout);
    tandem_heap_report();
#ifdef TANDEM_ALLOC_TIER
    return 0;
#else
    return tandem_os_exit_status();
#endif
}
